import { playbackUrl, clock, duration } from '../shared/format.mjs';
import footer from '../shared/movie-footer.inc?raw';

const byId = id => document.getElementById(id);
const form = byId('form');
const source = byId('source');
const timing = byId('timing');
const length = byId('length');
const info = byId('info');
const note = byId('lookup-note');
const retry = byId('retry');
const fields = byId('fields');
const diagram = byId('diagram');
const preview = byId('preview');
const status = byId('status');
const spec = byId('spec');
function showFormat() {
  spec.textContent = 'WebM  ' + diagram.width + ' × ' + diagram.height;
}
const progress = byId('progress');
const result = byId('result');
const movie = byId('movie');
const error = byId('error');
const local = ['localhost', '127.0.0.1', '[::1]'].includes(location.hostname);
byId('local').hidden = !local;

// Static layout illustration. These are not decodable QR symbols.
function illustrate() {
  const ctx = diagram.getContext('2d');
  ctx.fillStyle = 'black';
  ctx.fillRect(0, 0, diagram.width, diagram.height);
  ctx.fillStyle = 'white';
  let seed = 149;
  function symbol(x, y, modules) {
    ctx.save();
    ctx.translate(x, y);
    ctx.scale(2, 2);
    const end = modules - 7;
    for (let i = 0; i < modules; i++) for (let j = 0; j < modules; j++) {
      if ((i < 8 && j < 8) || (i >= end - 1 && j < 8) || (i < 8 && j >= end - 1)) continue;
      seed = (seed * 16807) % 2147483647;
      if (seed % 2) ctx.fillRect(i, j, 1, 1);
    }
    for (const [dx, dy] of [[0, 0], [end, 0], [0, end]]) {
      ctx.fillRect(dx, dy, 7, 7);
      ctx.fillStyle = 'black';
      ctx.fillRect(dx + 1, dy + 1, 5, 5);
      ctx.fillStyle = 'white';
      ctx.fillRect(dx + 2, dy + 2, 3, 3);
    }
    ctx.restore();
  }
  // Show the actual frame geometry with dummy, non-decodable payloads.
  for (const x of [8, 198]) for (const y of [14, 72]) {
    ctx.fillStyle = 'white';
    ctx.fillRect(x, y, 50, 50);
    ctx.fillStyle = 'black';
    ctx.fillRect(x + 4, y + 4, 42, 42);
    ctx.fillStyle = 'white';
    const cell = i => 8 + i * 4 + (i >= 4 ? 2 : 0);
    for (let j = 0; j < 8; j++) for (let i = 0; i < 8; i++) {
      seed = (seed * 16807) % 2147483647;
      if (seed % 2) ctx.fillRect(x + cell(i), y + cell(j), 4, 4);
    }
  }
  symbol(98, 42, 29);
  for (const [row, line] of footer.match(/[.#]+/g).entries()) {
    const left = (diagram.width / 2 - line.length) & ~1;
    for (let x = 0; x < line.length; x++) if (line[x] === '#') ctx.fillRect(left + 2 * x, 114 + row * 2, 2, 2);
  }
}

async function request(path, data, signal) {
  const options = data ? {
    method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(data)
  } : {};
  const timeout = AbortSignal.timeout(20000);
  const res = await fetch(path, { ...options, signal: signal ? AbortSignal.any([signal, timeout]) : timeout });
  const response = await res.json();
  if (!res.ok) {
    const message = response.error || 'リクエストを処理できませんでした。';
    throw new Error(message, { cause: { status: res.status, seconds: response.seconds, title: response.title } });
  }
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

function clearErrors() {
  error.hidden = true;
  for (const input of [source, length]) input.removeAttribute('aria-invalid');
}

function resetMovie() {
  setJob(null);
  clearErrors();
  info.hidden = timing.hidden = retry.hidden = progress.hidden = true;
  length.value = note.textContent = '';
  status.textContent = '仕上がりイメージ';
  if (result.hidden) return;
  preview.pause();
  preview.removeAttribute('src');
  preview.load();
  preview.hidden = result.hidden = true;
  diagram.hidden = false;
  showFormat();
  movie.value = '';
  byId('copied').textContent = '';
}

function showInfo({ title, seconds }) {
  byId('title').textContent = title || '';
  byId('duration').textContent = seconds ? clock(seconds) : '';
  byId('runtime').hidden = !seconds;
  info.hidden = !title && !seconds;
}

function showSavedInfo(job, details) {
  showInfo(details);
  if (details.seconds && details.seconds !== job.seconds) {
    note.textContent = '保存済みのQR動画の長さ（' + clock(job.seconds) + '）は本編と異なります。';
  }
}

function ready(job) {
  setJob(null);
  timing.hidden = true;
  if (job.title || job.contentSeconds) showSavedInfo(job, { title: job.title, seconds: job.contentSeconds });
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

let selectedUrl;
let timer;
let checking;

function showDuration({ title, seconds }) {
  showInfo({ title, seconds });
  timing.hidden = false;
  byId('manual').hidden = length.readOnly = Boolean(seconds);
  length.value = seconds ? clock(seconds) : '';
  byId('create').disabled = seconds > config.maxSeconds;
  if (seconds > config.maxSeconds) {
    showError('本編の長さが作成できる上限（' + clock(config.maxSeconds) + '）を超えています。');
  }
}

function sourceChanged() {
  const url = playbackUrl(source.value, config.patterns);
  if (url && url === selectedUrl) return;
  clearTimeout(timer);
  checking?.abort();
  checking = null;
  resetMovie();
  selectedUrl = url;
  if (url) {
    note.textContent = '作成済みの動画を確認中…';
    timer = setTimeout(checkSource, 350);
  } else if (source.value) {
    timer = setTimeout(() => showError('対応する形式の作品URLを入力してください。'), 700);
  }
}

async function checkSource() {
  clearTimeout(timer);
  if (fields.disabled || checking || !timing.hidden || !result.hidden) return;
  if (!selectedUrl) return showError('対応する形式の作品URLを入力してください。', source);
  clearErrors();
  retry.hidden = true;
  note.textContent = '作成済みの動画を確認中…';
  checking = new AbortController();
  const { signal } = checking;
  try {
    const job = await request('/api/lookup', { url: selectedUrl }, signal);
    if (signal.aborted) return;
    note.textContent = '';
    if (job.state === 'ready') {
      ready(job);
      if (job.fetchMetadata) {
        // The link stays usable even if the provider is slow or unavailable.
        const details = await request('/api/metadata', { url: selectedUrl }, signal).catch(() => null);
        if (!signal.aborted && details) showSavedInfo(job, details);
      }
    } else if (job.state === 'missing') showDuration(job);
    else await track({ job, signal });
  } catch (e) {
    if (signal.aborted) return;
    note.textContent = '';
    retry.hidden = false;
    showError(e.constructor === Error ? e.message : '動画を確認できませんでした。もう一度お試しください。');
  } finally {
    if (!signal.aborted) checking = null;
  }
}

source.addEventListener('input', sourceChanged);
source.addEventListener('change', () => {
  if (selectedUrl) {
    source.value = selectedUrl;
    checkSource();
  }
});
retry.addEventListener('click', checkSource);
length.addEventListener('input', clearErrors);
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
  sourceChanged();
  if (timing.hidden) return checkSource();
  clearErrors();
  const seconds = duration(length.value);
  if (!seconds || seconds > config.maxSeconds) {
    return showError('長さを1秒から' + clock(config.maxSeconds) + 'までで指定してください。', length);
  }
  source.value = selectedUrl;
  length.value = clock(seconds);
  await track({ input: { url: selectedUrl, seconds } });
}

async function track({ input, key, job, signal }) {
  // When a lookup joins someone else's job the URL stays editable.
  fields.disabled = !signal;
  if (input) byId('create-label').textContent = '作成中…';
  status.textContent = key ? '作成状況を確認中' : '作成済みの動画を確認中';
  progress.hidden = false;
  progress.value = 0;
  try {
    job ??= key ? await request('/api/jobs/' + key) : await request('/api/jobs', input);
    if (!key && job.state !== 'ready') setJob(job.key);
    if (job.title || job.contentSeconds) showInfo({ title: job.title, seconds: job.contentSeconds });
    // A native WebM may finish before the first one-second poll.
    let interval = job.state !== 'queued' ? 250 : 1000;
    while (['queued', 'generating', 'uploading'].includes(job.state)) {
      progress.value = job.progress;
      status.textContent = job.state === 'queued' ? '順番待ち（' + job.position + '番目）' :
        job.state === 'uploading' ? 'アップロード中' : '作成中  ' + job.progress + '%';
      await new Promise(resolve => setTimeout(resolve, interval));
      interval = Math.min(1000, interval * 2);
      if (signal?.aborted) return;
      job = await request('/api/jobs/' + job.key, null, signal);
      if (signal?.aborted) return;
    }
    if (job.state !== 'ready') {
      setJob(null);
      throw new Error('作成に失敗しました。時間を置いてもう一度お試しください。');
    }
    ready(job);
  } catch (e) {
    if (signal?.aborted) return;
    if (e.cause?.status === 404) setJob(null);
    status.textContent = '仕上がりイメージ';
    retry.hidden = !signal;
    if (e.cause?.status === 409 && e.cause.seconds) {
      showDuration(e.cause);
      if (e.cause.seconds <= config.maxSeconds) showError(e.message + ' 長さを修正しました。確認してもう一度作成してください。');
      return;
    }
    showError(location.hash.startsWith('#job=') ? '作成状況を取得できません。ページを再読み込みしてください。' :
      e.constructor === Error ? e.message : '通信できませんでした。もう一度お試しください。');
  } finally {
    if (!signal?.aborted) {
      progress.hidden = true;
      fields.disabled = false;
      byId('create-label').textContent = 'QR動画を作成';
    }
  }
}

form.addEventListener('submit', submit);
let config;
try {
  config = await request('/api/config');
  diagram.width = config.width;
  diagram.height = config.height;
  illustrate();
  showFormat();
  const examples = config.patterns.map(s => s.replace('{digits}', '数字').replace('{slug}', '英数字・ハイフン・アンダースコア'));
  byId('patterns').textContent = '対象　' + examples.join('\n');
  source.placeholder = config.patterns[0].replace('{digits}', '81756595').replace('{slug}', 'abc123');
  byId('time-hint').textContent = '時:分:秒 または秒数（最長 ' + clock(config.maxSeconds) + '）';
  const key = /^#job=([a-f0-9]{64})$/.exec(location.hash)?.[1];
  if (key) await track({ key });
  else {
    fields.disabled = false;
    if (source.value) sourceChanged();
  }
} catch {
  byId('patterns').textContent = '';
  showError('設定を取得できません。サーバーの起動を確認し、ページを再読み込みしてください。');
}
