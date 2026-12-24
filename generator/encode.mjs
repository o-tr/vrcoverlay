import { execFile, execFileSync, spawn } from 'node:child_process';
import { availableParallelism } from 'node:os';
import { createWriteStream } from 'node:fs';
import { createInterface } from 'node:readline';
import { pipeline } from 'node:stream/promises';
import { promisify } from 'node:util';
import { movieFormat } from './movie-format.mjs';

const execute = promisify(execFile);
const options = { windowsHide: true, timeout: 15_000, maxBuffer: 256 * 1024 };
const { width, height, frameRate, keyframeSeconds } = movieFormat;
const gop = String(frameRate * keyframeSeconds);

export function loadPatterns(board, rules) {
  const list = execFileSync(board, ['--qr-patterns', rules, '--list-patterns'],
    { ...options, encoding: 'utf8' }).split(/\r?\n/).filter(Boolean);
  if (!list.length) throw new Error('The generator needs at least one playback URL pattern.');
  return list;
}

export function checkTools() {
  if (movieFormat.webm) return;
  for (const tool of ['ffmpeg', 'ffprobe']) {
    execFileSync(tool, ['-version'], { ...options, stdio: 'ignore' });
  }
}

function wait(child, name) {
  return new Promise((resolve, reject) => {
    child.once('error', reject);
    child.once('close', code => code === 0 ? resolve() : reject(new Error(name + ' exited with ' + code)));
  });
}

async function encodeWebM({ board, rules, url, seconds, output, maxBytes, signal, progress }) {
  const encoder = spawn(board, ['--qr-patterns', rules, '--url', url, '--center-clock',
    movieFormat.twoPixel ? '--webm-2px' : '--webm', String(seconds)],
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

// Only the QR renderer receives the original URL. FFmpeg reads local pixels.
// WebM buffers compressed clusters in the renderer to place cues at the front.
export async function encode(job) {
  if (movieFormat.webm) return encodeWebM(job);
  const { board, rules, url, seconds, output, maxBytes, signal, progress } = job;
  const render = spawn(board, ['--qr-patterns', rules, '--url', url,
    ...(movieFormat.centerClock ? ['--center-clock'] : []), '--gray4', String(seconds)],
    { windowsHide: true, stdio: ['ignore', 'pipe', 'ignore'] });
  const encoder = spawn('ffmpeg', [
    '-nostdin', '-v', 'error', '-nostats', '-progress', 'pipe:1', '-n',
    // Each sample represents a solid 4x4 tile. Restore the exact grid before encoding.
    '-f', 'rawvideo', '-pixel_format', 'gray', '-video_size', `${width / 4}x${height / 4}`,
    '-framerate', String(frameRate), '-i', 'pipe:0',
    '-f', 'lavfi', '-i', 'anullsrc=r=8000:cl=mono',
    '-t', String(seconds), '-filter_threads', '1', '-fps_mode', 'passthrough',
    '-vf', `scale=${width}:${height}:flags=neighbor`,
    // Fixed black/white grid: no fades, subpixel motion or need for rate-control lookahead.
    '-c:v', 'libx264', '-preset', 'veryfast', '-qp', '18', '-g', gop, '-keyint_min', gop, '-sc_threshold', '0',
    '-bf', '0', '-subq', '0', '-x264-params', 'weightp=0:no-deblock=1:me=dia',
    '-threads', String(Math.min(2, availableParallelism())), '-pix_fmt', 'yuv420p',
    '-c:a', 'aac', '-b:a', '8k',
    '-fs', String(maxBytes), '-movflags', '+faststart', '-f', 'mp4', output
  ], { windowsHide: true, stdio: ['pipe', 'pipe', 'pipe'] });

  const stop = () => { render.kill('SIGKILL'); encoder.kill('SIGKILL'); };
  const done = [wait(render, 'QR renderer'), wait(encoder, 'FFmpeg')];
  signal.addEventListener('abort', stop, { once: true });
  let error = '';
  encoder.stderr.on('data', chunk => { error = (error + chunk).slice(-600); });
  const lines = createInterface({ input: encoder.stdout });
  lines.on('line', line => {
    if (line.startsWith('frame=')) progress(Math.floor(Number(line.slice(6)) / frameRate));
  });
  try {
    await Promise.all([...done, pipeline(render.stdout, encoder.stdin, { signal })]);
  } catch (e) {
    stop();
    await Promise.allSettled(done);
    if (error) console.error('FFmpeg:', error.trim());
    throw e;
  } finally {
    lines.close();
    signal.removeEventListener('abort', stop);
  }

  // An early EOF or an output size limit can still give a successful exit.
  const { stdout } = await execute('ffprobe', [
    '-v', 'error', '-show_entries', 'stream=codec_name,width,height,pix_fmt,nb_frames,avg_frame_rate:format=duration,size',
    '-of', 'json', output
  ], { ...options, signal });
  const { streams, format } = JSON.parse(stdout);
  const [video, audio] = streams;
  if (video?.codec_name !== 'h264' || video.width !== width || video.height !== height ||
      video.pix_fmt !== 'yuv420p' || video.avg_frame_rate !== `${frameRate}/1` ||
      Number(video.nb_frames) !== seconds * frameRate || audio?.codec_name !== 'aac' ||
      Number(format.duration) !== seconds || Number(format.size) > maxBytes) {
    throw new Error('Incomplete QR movie');
  }
}
