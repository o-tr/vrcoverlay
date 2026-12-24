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
function showFormat() {
  spec.textContent = (config.webm ? 'WebM' : 'MP4') + '  ' + diagram.width + ' × ' + diagram.height;
}
const progress = byId('progress');
const result = byId('result');
const movie = byId('movie');
const error = byId('error');
const local = ['localhost', '127.0.0.1', '[::1]'].includes(location.hostname);
byId('local').hidden = !local;

// Static layout illustration. These are not decodable QR symbols.
function illustrate(centerClock = false) {
  const ctx = diagram.getContext('2d');
  ctx.fillStyle = 'white';
  ctx.fillRect(0, 0, diagram.width, diagram.height);
  ctx.setTransform(diagram.width / 1024, 0, 0, diagram.height / 576, 0, 0);
  ctx.fillStyle = 'black';
  let seed = 149;
  function symbol(x, y, modules) {
    ctx.save();
    ctx.translate(x, y);
    ctx.scale(8, 8);
    const end = modules - 7;
    for (let i = 0; i < modules; i++) for (let j = 0; j < modules; j++) {
      if ((i < 8 && j < 8) || (i >= end - 1 && j < 8) || (i < 8 && j >= end - 1)) continue;
      seed = (seed * 16807) % 2147483647;
      if (seed % 2) ctx.fillRect(i, j, 1, 1);
    }
    for (const [dx, dy] of [[0, 0], [end, 0], [0, end]]) {
      ctx.fillRect(dx, dy, 7, 7);
      ctx.fillStyle = 'white';
      ctx.fillRect(dx + 1, dy + 1, 5, 5);
      ctx.fillStyle = 'black';
      ctx.fillRect(dx + 2, dy + 2, 3, 3);
    }
    ctx.restore();
  }
  // Match DirectMovie's corner markers and clock. The center size varies by URL.
  for (const x of [32, 792]) for (const y of [56, 288]) symbol(x, y, 25);
  if (centerClock) symbol(344, 104, 41);
  else symbol(364, 124, 37);
  let x = 444;
  for (const digit of '00:00:00') {
    if (digit === ':') {
      ctx.fillRect(x, 544, 4, 4);
      ctx.fillRect(x, 552, 4, 4);
      x += 8;
    } else {
      ctx.fillRect(x, 536, 16, 28);
      ctx.fillStyle = 'white';
      ctx.fillRect(x + 4, 540, 8, 20);
      ctx.fillStyle = 'black';
      x += 20;
    }
  }
}

async function request(path, data) {
  const options = data ? {
    method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(data)
  } : {};
  const res = await fetch(path, { ...options, signal: AbortSignal.timeout(20000) });
  const response = await res.json();
  if (!res.ok) throw new Error(response.error || 'リクエストを処理できませんでした。', { cause: res.status });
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

function setJob(key) {
  const url = new URL(location.href);
  if (!key && !url.hash.startsWith('#job=')) return;
  url.hash = key ? 'job=' + key : '';
  history.replaceState(history.state, '', url);
}

function clear() {
  setJob(null);
  error.hidden = true;
  for (const input of [source, length]) input.removeAttribute('aria-invalid');
  if (result.hidden) return;
  preview.pause();
  preview.removeAttribute('src');
  preview.load();
  preview.hidden = result.hidden = true;
  diagram.hidden = false;
  status.textContent = '仕上がりイメージ';
  showFormat();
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
  await track({ url, seconds });
}

async function track(input, key) {
  fields.disabled = true;
  byId('create-label').textContent = '作成中…';
  status.textContent = key ? '作成状況を確認中' : '作成済みの動画を確認中';
  progress.hidden = false;
  progress.value = 0;
  try {
    let job = key ? await request('/api/jobs/' + key) : await request('/api/jobs', input);
    if (!key && job.state !== 'ready') setJob(job.key);
    if (job.seconds) length.value = clock(job.seconds);
    // A native WebM may finish before the first one-second poll.
    let interval = config.webm && job.state !== 'queued' ? 250 : 1000;
    while (['queued', 'generating', 'uploading'].includes(job.state)) {
      progress.value = job.progress;
      status.textContent = job.state === 'queued' ? '順番待ち（' + job.position + '番目）' :
        job.state === 'uploading' ? 'アップロード中' : '作成中  ' + job.progress + '%';
      await new Promise(resolve => setTimeout(resolve, interval));
      interval = Math.min(1000, interval * 2);
      job = await request('/api/jobs/' + job.key);
    }
    setJob(null);
    if (job.state !== 'ready') throw new Error('作成に失敗しました。時間を置いてもう一度お試しください。');
    ready(job);
  } catch (e) {
    if (e.cause === 404) setJob(null);
    status.textContent = '仕上がりイメージ';
    showError(location.hash.startsWith('#job=') ? '作成状況を取得できません。ページを再読み込みしてください。' :
      e.constructor === Error ? e.message : '通信できませんでした。同じ内容でもう一度作成してください。',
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
  diagram.width = config.width ?? diagram.width;
  diagram.height = config.height ?? diagram.height;
  illustrate(config.centerClock);
  showFormat();
  if (config.centerClock) {
    diagram.setAttribute('aria-label', '中央に作品URLと再生時刻、四隅に固定マーカーを表示するQR動画のイメージ');
    byId('clock-note').hidden = false;
  }
  const examples = config.patterns.map(s => s.replace('{digits}', '数字').replace('{slug}', '英数字・ハイフン・アンダースコア'));
  byId('patterns').textContent = '対象　' + examples.join('\n');
  source.placeholder = config.patterns[0].replace('{digits}', '81756595').replace('{slug}', 'abc123');
  byId('time-hint').textContent = '時:分:秒 または秒数（最長 ' + clock(config.maxSeconds) + '）';
  const key = /^#job=([a-f0-9]{64})$/.exec(location.hash)?.[1];
  if (key) await track(null, key);
  else fields.disabled = false;
} catch {
  byId('patterns').textContent = '';
  showError('設定を取得できません。サーバーの起動を確認し、ページを再読み込みしてください。');
}
