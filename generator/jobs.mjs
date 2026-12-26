import { createHash } from 'node:crypto';
import { mkdirSync, readdirSync, statSync, statfsSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { encode } from './encode.mjs';
import { metadataSource, readMetadata } from './metadata.mjs';
import { movieFormat } from './movie-format.mjs';
import { clock, playbackUrl } from './shared/format.mjs';

const MB = 1024 * 1024;
const partPrefix = 'overlaysync-' + movieFormat.cacheNamespace + '-';
const minute = 60_000;

export class RequestError extends Error {
  constructor(status, message, details) {
    super(message);
    this.status = status;
    this.details = details;
  }
}

// The S3 object is the durable record. Only the validated, clean URL contributes to the key.
// Encoding revisions are separate S3 directories, not alternate playback IDs.
export function movieKey(url) {
  return createHash('sha256').update(url).digest('hex');
}

export function createJobs(settings, store, render = encode, fetchMetadata) {
  const { dataDir, board, rules, patterns, maxSeconds } = settings;
  mkdirSync(dataDir, { recursive: true });
  // The directory is private to this worker. Discard only its interrupted work.
  for (const name of readdirSync(dataDir)) {
    if (name.startsWith(partPrefix) && /^[a-f0-9]{64}\.part$/.test(name.slice(partPrefix.length))) {
      rmSync(join(dataDir, name), { force: true });
    }
  }
  const entries = new Map();
  const checks = new Map();
  const metadataCache = new Map();
  const pendingMetadata = new Map();
  const queue = [];
  const stopping = new AbortController();
  let running = null;

  // Keep progress around briefly for browsers polling a just finished job.
  // This never expires or deletes the actual S3 movie.
  function finish(key, result) {
    const previous = entries.get(key);
    if (previous?.timer) clearTimeout(previous.timer);
    const timer = setTimeout(() => entries.delete(key), 15 * minute).unref();
    entries.set(key, { ...result, timer, checkedAt: Date.now() });
  }

  function status(key) {
    const job = entries.get(key);
    if (!job) throw new RequestError(404, '作成状況が見つかりません。同じURLでもう一度お試しください。');
    const { timer, checkedAt, ...info } = job;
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
      finish(key, { state: 'ready', progress: 100, ...saved, title: job.title, contentSeconds: job.contentSeconds });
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

  function cachedMetadata(key, submitting = false) {
    const cached = metadataCache.get(key);
    if (cached?.expires > Date.now() && (!submitting || cached.checkedForSubmit)) return cached.info;
  }

  // Reuse a successful duration through submission. Retry a failed preview once
  // when the user submits, then back off even if the provider is still down.
  function metadata(key, url, submitting = false) {
    const source = metadataSource(url);
    if (!source) return null;
    const cached = cachedMetadata(key, submitting);
    if (cached) return cached;
    if (pendingMetadata.has(key)) return pendingMetadata.get(key);
    if (pendingMetadata.size >= 4) throw new RequestError(429, '本編の長さを確認中です。少し待ってからお試しください。');
    const pending = readMetadata(source, stopping.signal, fetchMetadata).then(result => {
      const info = result ?? { title: null, seconds: null };
      metadataCache.delete(key);
      if (metadataCache.size >= 1024) metadataCache.delete(metadataCache.keys().next().value);
      metadataCache.set(key, {
        info, checkedForSubmit: submitting || Boolean(info.seconds),
        expires: Date.now() + (info.seconds ? 24 * 60 * minute : minute),
      });
      return info;
    }).finally(() => pendingMetadata.delete(key));
    pendingMetadata.set(key, pending);
    return pending;
  }

  function findSaved(key) {
    if (checks.has(key)) return checks.get(key);
    if (checks.size >= 16) throw new RequestError(429, '確認中のURLが多いため、少し待ってからお試しください。');
    const signal = AbortSignal.any([stopping.signal, AbortSignal.timeout(15000)]);
    const pending = Promise.resolve().then(() => store.find(key, signal)).catch(e => {
      console.error('S3 lookup failed:', e.code || e.name);
      throw new RequestError(502, '保存済みの動画を確認できませんでした。時間を置いてお試しください。');
    }).finally(() => checks.delete(key));
    checks.set(key, pending);
    return pending;
  }

  function validateUrl(input, allowSeconds = false) {
    const url = input && typeof input === 'object' &&
      Object.keys(input).every(k => k === 'url' || (allowSeconds && k === 'seconds')) && playbackUrl(input.url, patterns);
    if (!url) throw new RequestError(400, '許可された形式の作品URLを入力してください。');
    if (stopping.signal.aborted) throw new RequestError(503, 'サーバーを停止しています。');
    return url;
  }

  async function resolveMovie(url, seconds, lookupOnly) {
    if (seconds !== undefined && (!Number.isInteger(seconds) || seconds < 1 || seconds > maxSeconds)) {
      throw new RequestError(400, '動画の長さが範囲外です。');
    }
    const key = movieKey(url);
    let info;
    if (seconds !== undefined) {
      info = await metadata(key, url, true);
      if (stopping.signal.aborted) throw new RequestError(503, 'サーバーを停止しています。');
      if (info?.seconds && seconds !== info.seconds) {
        throw new RequestError(409, '指定された長さが本編の長さ（' + clock(info.seconds) + '）と一致しません。', info);
      }
    }
    if (active(key)) return status(key);
    // Only read-only lookups can reuse a recent HEAD. A submit always rechecks
    // storage, even after a deletion or a different duration.
    const before = entries.get(key);
    if (lookupOnly && before?.state === 'ready' && !checks.has(key) && Date.now() - before.checkedAt < minute) {
      return { ...status(key), reused: true };
    }
    const concurrentJob = () => active(key) || (entries.get(key) !== before && entries.get(key)?.state === 'ready');
    const saved = await findSaved(key);
    if (stopping.signal.aborted) throw new RequestError(503, 'サーバーを停止しています。');
    if (concurrentJob()) return status(key);
    if (saved) {
      const details = info ?? cachedMetadata(key);
      finish(key, { state: 'ready', progress: 100, ...saved, reused: true,
        title: details?.title, contentSeconds: details?.seconds });
      return status(key);
    }
    // A confirmed removal supersedes the short-lived ready result immediately.
    if (before?.state === 'ready' && entries.get(key) === before) {
      clearTimeout(before.timer);
      entries.delete(key);
    }
    if (lookupOnly) {
      const details = await metadata(key, url);
      if (stopping.signal.aborted) throw new RequestError(503, 'サーバーを停止しています。');
      if (concurrentJob()) return status(key);
      return { state: 'missing', seconds: details?.seconds ?? null, title: details?.title ?? null };
    }
    if (!seconds) throw new RequestError(400, 'まだ作成されていません。本編の長さを入力してください。');
    if (queue.length >= 8) throw new RequestError(429, '生成待ちが多いため、しばらくしてからお試しください。');
    if (before?.timer) clearTimeout(before.timer);
    entries.set(key, { state: 'queued', progress: 0, seconds, title: info?.title, contentSeconds: info?.seconds });
    queue.push({ key, url, seconds });
    start();
    return status(key);
  }

  return {
    async lookup(input) {
      const url = validateUrl(input);
      const job = await resolveMovie(url, undefined, true);
      // Send the playable URL immediately. A title can be fetched separately.
      if (job.state === 'ready' && metadataSource(url)) {
        const info = cachedMetadata(job.key);
        if (info) {
          job.title = info.title;
          job.contentSeconds = info.seconds;
        } else job.fetchMetadata = true;
      }
      return job;
    },
    async metadata(input) {
      const url = validateUrl(input);
      return await metadata(movieKey(url), url) ?? { title: null, seconds: null };
    },
    async submit(input) {
      return resolveMovie(validateUrl(input, true), input.seconds, false);
    },
    status,
    async close() {
      stopping.abort();
      await running;
      for (const job of entries.values()) if (job.timer) clearTimeout(job.timer);
      store.close();
    },
  };
}
