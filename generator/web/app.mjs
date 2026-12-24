import { playbackUrl, clock, duration } from '../shared/format.mjs';

const byId = id => document.getElementById(id);
const form = byId('form');
const source = byId('source');
const length = byId('length');
const fields = byId('fields');
const diagram = byId('diagram');
const preview = byId('preview');
const status = byId('status');
const spec = byId('spec');
const progress = byId('progress');
const result = byId('result');
const movie = byId('movie');
const error = byId('error');
const local = ['localhost', '127.0.0.1', '[::1]'].includes(location.hostname);
byId('local').hidden = !local;

// Static layout illustration. These are not decodable QR symbols.
function illustrate() {
  const ctx = diagram.getContext('2d');
  ctx.fillStyle = '#102d33';
  ctx.fillRect(0, 0, 960, 540);
  ctx.fillStyle = '#2a4950';
  for (let y = 6; y < 540; y += 24) for (let x = 12; x < 960; x += 24) ctx.fillRect(x, y, 2, 2);
  let seed = 149;
  function symbol(x, y, size) {
    ctx.save();
    ctx.translate(x, y);
    ctx.scale(size / 21, size / 21);
    ctx.fillStyle = '#102d33';
    for (let i = 0; i < 21; i++) for (let j = 0; j < 21; j++) {
      if ((i < 8 && j < 8) || (i > 12 && j < 8) || (i < 8 && j > 12)) continue;
      seed = (seed * 16807) % 2147483647;
      if (seed % 2) ctx.fillRect(i, j, 1.02, 1.02);
    }
    for (const [dx, dy] of [[0, 0], [14, 0], [0, 14]]) {
      ctx.fillStyle = '#102d33';
      ctx.fillRect(dx, dy, 7, 7);
      ctx.fillStyle = '#e2f4f1';
      ctx.fillRect(dx + 1, dy + 1, 5, 5);
      ctx.fillStyle = '#102d33';
      ctx.fillRect(dx + 2, dy + 2, 3, 3);
    }
    ctx.restore();
  }
  ctx.fillStyle = '#e2f4f1';
  ctx.fillRect(0, 0, 288, 540);
  ctx.fillRect(672, 0, 288, 540);
  ctx.fillRect(299, 89, 362, 362);
  for (const x of [36, 708]) for (const y of [36, 288]) symbol(x, y, 216);
  symbol(338, 128, 284);
  ctx.textAlign = 'center';
  ctx.fillStyle = '#f4fffc';
  ctx.font = 'bold 46px Consolas, monospace';
  ctx.fillText('00:00:00', 480, 514);
  for (let i = 0; i < 60; i++) {
    ctx.fillStyle = i === 0 ? '#80f5cf' : '#638e91';
    ctx.fillRect(331 + i * 5, 40, 3, i % 5 ? 6 : 14);
  }
}

async function request(path, data) {
  const options = data ? {
    method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(data)
  } : {};
  const res = await fetch(path, { ...options, signal: AbortSignal.timeout(20000) });
  const response = await res.json();
  if (!res.ok) throw new Error(response.error || 'リクエストを処理できませんでした。');
  return response;
}

function showError(message, control) {
  error.textContent = message;
  error.hidden = false;
  if (control) {
    control.setAttribute('aria-invalid', 'true');
    control.focus();
  }
}

function clear() {
  error.hidden = true;
  for (const input of [source, length]) input.removeAttribute('aria-invalid');
  if (result.hidden) return;
  preview.pause();
  preview.removeAttribute('src');
  preview.load();
  preview.hidden = result.hidden = true;
  diagram.hidden = false;
  status.textContent = '仕上がりイメージ';
  spec.textContent = 'MP4  960 × 540';
  movie.value = '';
  byId('copied').textContent = '';
}

function ready(job) {
  length.value = clock(job.seconds);
  movie.value = job.movieUrl;
  preview.src = job.movieUrl;
  preview.hidden = result.hidden = false;
  diagram.hidden = true;
  status.textContent = job.reused ? '作成済みの動画' : '作成完了';
  spec.textContent = clock(job.seconds) + '  /  ' + (job.bytes / 1048576).toFixed(2) + ' MiB';
  const isLocalMovie = ['localhost', '127.0.0.1', '[::1]'].includes(new URL(job.movieUrl).hostname);
  byId('instructions').textContent = isLocalMovie
    ? 'このPCのVRChatで使えます。再生中はローカルのストレージを起動しておいてください。'
    : 'このURLをVRChatの動画プレイヤーに貼り付けてください。';
  if (result.getBoundingClientRect().bottom > innerHeight) result.scrollIntoView({ block: 'nearest' });
}

form.addEventListener('input', clear);
byId('copy').addEventListener('click', async () => {
  try {
    await navigator.clipboard.writeText(movie.value);
    byId('copied').textContent = 'URLをコピーしました。';
  } catch {
    movie.focus();
    movie.select();
    byId('copied').textContent = '選択したURLをコピーしてください。';
  }
});

async function submit(event) {
  event.preventDefault();
  if (fields.disabled) return;
  clear();
  const url = playbackUrl(source.value, config.patterns);
  if (!url) return showError('許可された形式の作品URLを入力してください。', source);
  source.value = url;
  const seconds = length.value.trim() ? duration(length.value) : undefined;
  if (seconds !== undefined && (!seconds || seconds > config.maxSeconds)) {
    return showError('長さを1秒から' + clock(config.maxSeconds) + 'までで指定してください。', length);
  }
  if (seconds) length.value = clock(seconds);
  fields.disabled = true;
  byId('create-label').textContent = '作成中…';
  status.textContent = '作成済みの動画を確認中';
  progress.hidden = false;
  progress.value = 0;
  try {
    let job = await request('/api/jobs', { url, seconds });
    while (['queued', 'generating', 'uploading'].includes(job.state)) {
      progress.value = job.progress;
      status.textContent = job.state === 'queued' ? '順番待ち（' + job.position + '番目）' :
        job.state === 'uploading' ? 'アップロード中' : '作成中  ' + job.progress + '%';
      await new Promise(resolve => setTimeout(resolve, 1000));
      job = await request('/api/jobs/' + job.key);
    }
    if (job.state !== 'ready') throw new Error('作成に失敗しました。時間を置いてもう一度お試しください。');
    ready(job);
  } catch (e) {
    status.textContent = '仕上がりイメージ';
    showError(e.constructor === Error ? e.message : '通信できませんでした。同じ内容でもう一度作成してください。',
      e.message.startsWith('まだ作成') ? length : null);
  } finally {
    progress.hidden = true;
    fields.disabled = false;
    byId('create-label').textContent = 'QR動画を作成';
  }
}

form.addEventListener('submit', submit);
illustrate();
let config;
try {
  config = await request('/api/config');
  const examples = config.patterns.map(s => s.replace('{digits}', '数字').replace('{slug}', '英数字・ハイフン・アンダースコア'));
  byId('patterns').textContent = '対象　' + examples.join('\n');
  source.placeholder = config.patterns[0].replace('{digits}', '81756595').replace('{slug}', 'abc123');
  byId('time-hint').textContent = '時:分:秒 または秒数（最長 ' + clock(config.maxSeconds) + '）';
  fields.disabled = false;
} catch {
  byId('patterns').textContent = '';
  showError('設定を取得できません。サーバーの起動を確認し、ページを再読み込みしてください。');
}
