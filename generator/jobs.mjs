import { createHash } from 'node:crypto';
import { mkdirSync, readdirSync, statSync, statfsSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { encode } from './encode.mjs';
import { movieFormat } from './movie-format.mjs';
import { playbackUrl } from './shared/format.mjs';

const MB = 1024 * 1024;
const partPrefix = 'vrc-' + movieFormat.cacheNamespace + '-';

export class RequestError extends Error {
  constructor(status, message) {
    super(message);
    this.status = status;
  }
}

// The S3 object is the durable record. Only the validated, clean URL contributes to the key.
// Encoding revisions are separate S3 directories, not alternate playback IDs.
export function movieKey(url) {
  return createHash('sha256').update(url).digest('hex');
}

export function createJobs(settings, store, render = encode) {
  const { dataDir, board, rules, patterns, maxSeconds } = settings;
  mkdirSync(dataDir, { recursive: true });
  // The directory is private to this worker. Discard only its interrupted work.
  for (const name of readdirSync(dataDir)) {
    if (name.startsWith(partPrefix) && /^[a-f0-9]{64}\.part$/.test(name.slice(partPrefix.length))) {
      rmSync(join(dataDir, name), { force: true });
    }
  }
  const entries = new Map();
  const queue = [];
  const stopping = new AbortController();
  let running = null;
  let checks = 0;

  // Keep progress around briefly for browsers polling a just finished job.
  // This never expires or deletes the actual S3 movie.
  function finish(key, result) {
    const previous = entries.get(key);
    if (previous?.timer) clearTimeout(previous.timer);
    const timer = setTimeout(() => entries.delete(key), 15 * 60_000).unref();
    entries.set(key, { ...result, timer });
  }

  function status(key) {
    const job = entries.get(key);
    if (!job) throw new RequestError(404, '作成状況が見つかりません。同じURLでもう一度お試しください。');
    const { timer, ...info } = job;
    if (job.state === 'queued') info.position = queue.findIndex(item => item.key === key) + 1;
    return { key, ...info };
  }

  async function work({ key, url, seconds }) {
    const job = entries.get(key);
    const output = join(dataDir, partPrefix + key + '.part');
    job.state = 'generating';
    const signal = AbortSignal.any([stopping.signal, AbortSignal.timeout(30 * 60_000)]);
    try {
      const disk = statfsSync(dataDir);
      const maxBytes = Math.min(128 * MB, disk.bavail * disk.bsize - 64 * MB);
      if (maxBytes < MB) throw new Error('Insufficient temporary storage');
      await render({
        board, rules, url, seconds, output, maxBytes, signal,
        progress(n) {
          if (Number.isFinite(n)) job.progress = Math.max(job.progress, Math.min(95, Math.floor(95 * n / seconds)));
        },
      });
      signal.throwIfAborted();
      const { size: bytes } = statSync(output);
      if (bytes <= 0 || bytes > maxBytes) throw new Error('Unexpected output size');
      job.state = 'uploading';
      job.progress = 95;
      const saved = await store.upload({ key, file: output, seconds, bytes, signal });
      finish(key, { state: 'ready', progress: 100, ...saved });
    } catch (e) {
      if (!stopping.signal.aborted) console.error('QR job failed:', job.state, e.code || e.name);
      finish(key, { state: 'failed' });
    } finally {
      try { rmSync(output, { force: true }); } catch (e) { console.warn('Partial file:', e.code); }
    }
  }

  function start() {
    if (stopping.signal.aborted || running || !queue.length) return;
    running = work(queue.shift()).finally(() => { running = null; start(); });
  }

  function active(key) {
    const state = entries.get(key)?.state;
    return state === 'queued' || state === 'generating' || state === 'uploading';
  }

  async function submit(input) {
    const url = input && typeof input === 'object' &&
      Object.keys(input).every(k => k === 'url' || k === 'seconds') && playbackUrl(input.url, patterns);
    if (!url) throw new RequestError(400, '許可された形式の作品URLを入力してください。');
    const { seconds } = input;
    if (seconds !== undefined && (!Number.isInteger(seconds) || seconds < 1 || seconds > maxSeconds)) {
      throw new RequestError(400, '動画の長さが範囲外です。');
    }
    if (stopping.signal.aborted) throw new RequestError(503, 'サーバーを停止しています。');
    const key = movieKey(url);
    if (active(key)) return status(key);
    if (checks >= 16) throw new RequestError(429, '確認中のURLが多いため、少し待ってからお試しください。');
    // Recheck S3 even after a restart, a deletion, or a different duration.
    // An authorization error or timeout must never trigger a replacement PUT.
    const before = entries.get(key);
    let saved;
    checks++;
    try {
      saved = await store.find(key, AbortSignal.any([stopping.signal, AbortSignal.timeout(15000)]));
    } catch (e) {
      console.error('S3 lookup failed:', e.code || e.name);
      throw new RequestError(502, '保存済みの動画を確認できませんでした。時間を置いてお試しください。');
    } finally {
      checks--;
    }
    if (stopping.signal.aborted) throw new RequestError(503, 'サーバーを停止しています。');
    if (active(key) || (entries.get(key) !== before && entries.get(key)?.state === 'ready')) return status(key);
    if (saved) {
      finish(key, { state: 'ready', progress: 100, ...saved, reused: true });
      return status(key);
    }
    if (!seconds) throw new RequestError(400, 'まだ作成されていません。本編の長さを入力してください。');
    if (queue.length >= 8) throw new RequestError(429, '生成待ちが多いため、しばらくしてからお試しください。');
    if (before?.timer) clearTimeout(before.timer);
    entries.set(key, { state: 'queued', progress: 0, seconds });
    queue.push({ key, url, seconds });
    start();
    return status(key);
  }

  return {
    submit, status,
    async close() {
      stopping.abort();
      await running;
      for (const job of entries.values()) if (job.timer) clearTimeout(job.timer);
      store.close();
    },
  };
}
