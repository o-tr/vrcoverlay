import { createAdaptorServer } from '@hono/node-server';
import { Hono } from 'hono';
import { bodyLimit } from 'hono/body-limit';
import { resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { loadPatterns } from './encode.mjs';
import { createJobs, RequestError } from './jobs.mjs';
import { storage } from './storage.mjs';
import { movieFormat } from './movie-format.mjs';

const base = fileURLToPath(new URL('../', import.meta.url));
function number(value, fallback, max) {
  const n = Number(value ?? fallback);
  if (!Number.isSafeInteger(n) || n <= 0 || n > max) throw new Error('Invalid numeric setting');
  return n;
}

export function settings(env = process.env) {
  const board = env.ANCHOR_BOARD || resolve(base, process.platform === 'win32'
    ? 'build/Release/anchor-board.exe' : 'build/anchor-board');
  const rules = resolve(env.URL_PATTERNS || resolve(base, 'url-patterns.txt'));
  const origin = env.PUBLIC_ORIGIN || '';
  if (origin && (new URL(origin).origin !== origin || !origin.startsWith('https://'))) {
    throw new Error('PUBLIC_ORIGIN must be an HTTPS origin without a trailing slash');
  }
  return {
    board, rules, patterns: loadPatterns(board, rules), origin,
    dataDir: resolve(env.DATA_DIR || resolve(base, 'build/qr-work')),
    host: env.HOST || '127.0.0.1', port: number(env.PORT, 3000, 65535),
    maxSeconds: number(env.MAX_SECONDS, 14400, 86400),
  };
}

async function readInput(c) {
  try { return await c.req.json(); }
  catch { throw new RequestError(400, '入力を確認してください。'); }
}

function publicOrigin(c, config) {
  const host = c.req.header('host') || '';
  if (!config.origin && !/^(127\.0\.0\.1|localhost|\[::1\])(:\d{1,5})?$/i.test(host)) {
    throw new RequestError(403, 'サーバーの公開URLを設定してください。');
  }
  return config.origin || 'http://' + host;
}

// Static files are built by Vite and served by nginx. This app is only the API.
export function app(config, store, render, fetchMetadata) {
  const jobs = createJobs(config, store, render, fetchMetadata);
  const api = new Hono();

  api.use(async (c, next) => {
    await next();
    c.header('X-Content-Type-Options', 'nosniff');
    c.header('Cache-Control', 'no-store');
    c.header('Referrer-Policy', 'no-referrer');
  });
  api.get('/api/healthz', c => c.json({ ok: true }));
  api.get('/api/config', c => c.json({
    patterns: config.patterns, maxSeconds: config.maxSeconds,
    version: movieFormat.cacheNamespace, contentType: movieFormat.contentType,
    width: movieFormat.width, height: movieFormat.height,
  }));

  async function requireJson(c, next) {
    const origin = publicOrigin(c, config);
    if (c.req.header('content-type')?.split(';')[0].trim().toLowerCase() !== 'application/json') {
      throw new RequestError(415, 'JSONが必要です。');
    }
    const from = c.req.header('origin');
    const site = c.req.header('sec-fetch-site');
    if ((from && from !== origin) || (site && site !== 'same-origin')) {
      throw new RequestError(403, 'このページからは利用できません。');
    }
    await next();
  }
  const limit = bodyLimit({
    maxSize: 2048,
    onError() { throw new RequestError(413, '入力が長すぎます。'); },
  });
  api.post('/api/lookup', requireJson, limit, async c => {
    return c.json(await jobs.lookup(await readInput(c)));
  });
  api.post('/api/metadata', requireJson, limit, async c => {
    return c.json(await jobs.metadata(await readInput(c)));
  });
  api.post('/api/jobs', requireJson, limit, async c => {
    const job = await jobs.submit(await readInput(c));
    return c.json(job, job.state === 'ready' ? 200 : 202);
  });

  const statusPath = '/api/jobs/:key{[a-f0-9]{64}}';
  api.get(statusPath, c => {
    publicOrigin(c, config);
    return c.json(jobs.status(c.req.param('key')));
  });
  for (const path of ['/api/lookup', '/api/metadata', '/api/jobs', statusPath]) {
    api.all(path, () => { throw new RequestError(405, 'この操作は利用できません。'); });
  }

  api.notFound(c => c.json({ error: '見つかりません。' }, 404));
  api.onError((error, c) => {
    if (error instanceof RequestError) return c.json({ error: error.message, ...error.details }, error.status);
    console.error('Request failed:', error.code || error.name);
    return c.json({ error: 'サーバーで処理に失敗しました。' }, 500);
  });

  const server = createAdaptorServer({
    fetch: api.fetch,
    serverOptions: { requestTimeout: 15_000, headersTimeout: 10_000 },
  });
  return { server, async stop() {
    const closed = new Promise(done => server.close(done));
    await jobs.close();
    await closed;
  } };
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const config = settings();
  const { server, stop } = app(config, storage());
  server.listen(config.port, config.host, () => {
    console.log('OverlaySync QR generator', config.origin || 'http://' + config.host + ':' + config.port);
  });
  for (const signal of ['SIGTERM', 'SIGINT']) process.once(signal, () => {
    const timeout = setTimeout(() => server.closeAllConnections(), 8000).unref();
    stop().finally(() => clearTimeout(timeout));
  });
}
