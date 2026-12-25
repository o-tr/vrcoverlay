import { execFileSync, spawn } from 'node:child_process';
import { createWriteStream } from 'node:fs';
import { createInterface } from 'node:readline';
import { pipeline } from 'node:stream/promises';

const options = { windowsHide: true, timeout: 15_000, maxBuffer: 256 * 1024 };

export function loadPatterns(board, rules) {
  const list = execFileSync(board, ['--qr-patterns', rules, '--list-patterns'],
    { ...options, encoding: 'utf8' }).split(/\r?\n/).filter(Boolean);
  if (!list.length) throw new Error('The generator needs at least one playback URL pattern.');
  return list;
}

function wait(child, name) {
  return new Promise((resolve, reject) => {
    child.once('error', reject);
    child.once('close', code => code === 0 ? resolve() : reject(new Error(name + ' exited with ' + code)));
  });
}

// The native encoder buffers compressed clusters to put the seek table first.
export async function encode({ board, rules, url, seconds, output, maxBytes, signal, progress }) {
  const encoder = spawn(board, ['--qr-patterns', rules, '--url', url, '--webm', String(seconds)],
    { windowsHide: true, stdio: ['ignore', 'pipe', 'pipe'], signal });
  const done = wait(encoder, 'VP8 encoder');
  const lines = createInterface({ input: encoder.stderr });
  lines.on('line', line => {
    if (/^frame=\d+$/.test(line)) progress(Number(line.slice(6)));
  });
  let bytes = 0;
  const copy = pipeline(encoder.stdout, async function* (chunks) {
    for await (const chunk of chunks) {
      bytes += chunk.length;
      if (bytes > maxBytes) throw new Error('WebM exceeds size limit');
      yield chunk;
    }
  }, createWriteStream(output, { flags: 'wx' }), { signal });
  try {
    await Promise.all([done, copy]);
    if (!bytes) throw new Error('Empty WebM');
    progress(seconds);
  } catch (error) {
    encoder.kill('SIGKILL');
    await Promise.allSettled([done, copy]);
    throw error;
  } finally {
    lines.close();
  }
}
