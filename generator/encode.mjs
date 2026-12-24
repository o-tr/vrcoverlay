import { execFile, execFileSync, spawn } from 'node:child_process';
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

// Only the QR renderer receives the original URL. FFmpeg never opens it.
// No shell, browser, network input or full-movie buffer is involved.
export async function encode({ board, rules, url, seconds, output, maxBytes, signal, progress }) {
  const render = spawn(board, ['--qr-patterns', rules, '--url', url, '--gray', String(seconds)],
    { windowsHide: true, stdio: ['ignore', 'pipe', 'ignore'] });
  const encoder = spawn('ffmpeg', [
    '-nostdin', '-v', 'error', '-nostats', '-progress', 'pipe:1', '-n',
    // The native renderer already emits one new QR image per second.
    '-f', 'rawvideo', '-pixel_format', 'gray', '-video_size', `${width}x${height}`,
    '-framerate', String(frameRate), '-i', 'pipe:0',
    '-f', 'lavfi', '-i', 'anullsrc=r=8000:cl=mono',
    '-t', String(seconds), '-filter_threads', '1', '-fps_mode', 'passthrough',
    '-c:v', 'libx264', '-preset', 'veryfast', '-crf', '15', '-g', gop, '-keyint_min', gop, '-sc_threshold', '0',
    '-threads', '2', '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-b:a', '8k',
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
