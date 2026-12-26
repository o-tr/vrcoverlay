// Exercise the two production images with the same loopback and filesystem
// constraints as the Kubernetes pod. No host ports or external storage.
import { execFileSync } from 'node:child_process';
import { setTimeout as delay } from 'node:timers/promises';

const docker = (...args) => execFileSync('docker', args, { encoding: 'utf8' }).trim();
const containers = [];
const media = 'https://media.example.org/movies';
function start(...args) {
  const id = docker('run', '-d', '--user', '1000:1000', '--read-only', '--cap-drop=ALL',
    '--security-opt=no-new-privileges', '-e', 'S3_NORMAL_PUBLIC_BASE_URL=' + media, ...args);
  containers.unshift(id);
  return id;
}

try {
  const api = start('--network=none', '--tmpfs', '/data:uid=1000,gid=1000',
    '-e', 'S3_NORMAL_ENDPOINT=https://storage.example.org', '-e', 'S3_NORMAL_BUCKET=example-movies',
    '-e', 'S3_NORMAL_ACCESS_KEY=test', '-e', 'S3_NORMAL_SECRET_KEY=test', 'overlaysync-generator:ci');
  start('--network=container:' + api, '--tmpfs', '/tmp',
    '--tmpfs', '/etc/nginx/conf.d:uid=1000,gid=1000', 'overlaysync-generator-web:ci');
  const check = async () => {
    const base = 'http://127.0.0.1:8080';
    const page = await fetch(base + '/');
    if (!page.ok || !(await page.text()).includes('OverlaySync')) throw Error('Missing frontend');
    for (const asset of ['mark.svg', 'logo.svg']) {
      const image = await fetch(base + '/' + asset);
      if (!image.ok || !image.headers.get('content-type')?.includes('image/svg+xml') ||
          !(await image.text()).includes('<svg')) throw Error('Missing ' + asset);
    }
    if (!page.headers.get('content-security-policy')?.includes('media-src ' + process.argv[1] + '/;'))
      throw Error('Missing playback policy');
    const license = await (await import('node:fs/promises')).readFile('/app/licenses/MPL-2.0.txt', 'utf8');
    const webLicense = await fetch(base + '/MPL-2.0.txt');
    if (!license.startsWith('Mozilla Public License Version 2.0') || !webLicense.ok || await webLicense.text() !== license)
      throw Error('Missing or inconsistent MPL 2.0 license');
    const health = await fetch(base + '/api/healthz');
    if (!health.ok || !(await health.json()).ok) throw Error('API proxy failed');
    const config = await (await fetch(base + '/api/config')).json();
    if (config.version !== 'v9' || config.contentType !== 'video/webm' || config.width !== 256 || config.height !== 144)
      throw Error('Unexpected QR movie format');
  };
  for (let attempt = 0; ; attempt++) {
    try {
      docker('exec', api, 'node', '-e', '(' + check + ')()', media);
      break;
    } catch (error) {
      if (attempt >= 14) throw error;
      await delay(1000);
    }
  }
  console.log('Verified frontend, media policy and 256x144 WebM API through nginx');
} catch (error) {
  for (const id of containers) console.error(docker('logs', '--tail', '20', id));
  throw error;
} finally {
  for (const id of containers) docker('rm', '-f', id);
}
