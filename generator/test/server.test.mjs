import { test } from 'node:test';
import assert from 'node:assert/strict';
import { execFileSync, spawnSync } from 'node:child_process';
import { once } from 'node:events';
import { createHash } from 'node:crypto';
import { createServer } from 'node:http';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { encode } from '../encode.mjs';
import { allowed, playbackUrl } from '../shared/format.mjs';
import { app, settings } from '../server.mjs';
import { storage } from '../storage.mjs';

const url = 'https://example.org/watch/81756595';
const input = { url, seconds: 3 };
const tracked = url + '?utm_source=fixture&utm_medium=share&fbclid=' + 'a'.repeat(128);
const options = { windowsHide: true, maxBuffer: 32 * 1024 * 1024, timeout: 20000 };
function config(t, origin = '') {
  const dir = mkdtempSync(join(tmpdir(), 'qr-service-'));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  const file = join(dir, 'rules.txt');
  writeFileSync(file, '# test\nhttps://example.org/watch/{digits}\nhttps://example.org/v?q={slug}\nhttps://media.example.org/one\n');
  return settings({ ANCHOR_BOARD: process.env.ANCHOR_BOARD, URL_PATTERNS: file, DATA_DIR: dir, PUBLIC_ORIGIN: origin });
}

test('v9 uses a dark board with four fixed frames, a changing center and a static footer', t => {
  const { board, rules } = config(t);
  for (const value of [url, 'https://example.org/v?q=' + 'a'.repeat(80)]) {
    const pixels = execFileSync(board, ['--qr-patterns', rules, '--url', value, '--gray', '11'], options);
    const size = 256 * 144;
    assert.equal(pixels.length, size * 11);
    for (let second = 0; second < 11; ++second) {
      const frame = pixels.subarray(second * size, (second + 1) * size);
      assert(frame.subarray(0, 8 * 256).every(pixel => pixel === 0));
      assert(frame.subarray(134 * 256).every(pixel => pixel === 0));
      const footer = frame.subarray(112 * 256);
      assert(footer.includes(255) && footer.equals(pixels.subarray(112 * 256, size)));
      for (let y = 122; y < 144; y++) {
        const row = frame.subarray(y * 256, (y + 1) * 256);
        assert(row.subarray(0, 66).every(pixel => !pixel) && row.subarray(190).every(pixel => !pixel));
      }
      for (const x of [8, 198]) for (const y of [14, 72]) {
        const first = y * 256 + x;
        assert(frame.subarray(first, first + 50).every(pixel => pixel === 255));
        assert(frame.subarray(first + 4 * 256 + 4, first + 4 * 256 + 46).every(pixel => !pixel));
      }
      if (!second) continue;
      assert(!frame.equals(pixels.subarray(0, size)), 'Frozen center clock');
      for (let row = 0; row < 144; ++row) {
        const start = row * 256;
        for (const x of [start, start + 196])
          assert(frame.subarray(x, x + 60).equals(pixels.subarray(x, x + 60)), 'Moving corner');
      }
    }
  }
});

async function listen(t, cfg, store, renderer, fetchMetadata) {
  const {server, stop} = app(cfg, store, renderer, fetchMetadata);
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
  t.after(stop);
  const base = 'http://127.0.0.1:' + server.address().port;
  function post(value, headers = {}, path = '/api/jobs') {
    return fetch(base + path, { method:'POST', body: JSON.stringify(value),
      headers: { 'Content-Type':'application/json', Origin:cfg.origin || base, ...headers } });
  }
  const lookup = (value, headers) => post(value, headers, '/api/lookup');
  return { base, post, lookup, get: (path, options) => fetch(base + path, options) };
}

async function waitForJob(get, key) {
  for (let i = 0; i < 200; i++) {
    const job = await (await get('/api/jobs/' + key)).json();
    if (job.state === 'ready' || job.state === 'failed') return job;
    await delay(50);
  }
  assert.fail('encoding timeout');
}

test('the client, server and C++ renderer agree on the complete URL', t => {
  const { patterns, board, rules } = config(t);
  const exact = 'https://media.example.org/one';
  const slug = 'https://example.org/v?q=aa_2-3';
  const max = url.padEnd(110, '1');
  for (const value of [url, exact, slug, max, max + '0', exact + '/', slug + '&x=1',
      url + '?ref=1', url + '#foo', url + '/', 'http://example.org/watch/2',
      'https://example.org/watch/2x', 'https://other.example.org/watch/2', 'https://example.org/watch/']) {
    const accepted = [url, exact, slug, max].includes(value);
    assert.equal(allowed(value, patterns), accepted, value);
    const check = spawnSync(board, ['--qr-patterns', rules, '--url', value, '--check-url'], options);
    assert.equal(check.status, accepted ? 0 : 2, value);
  }
  assert.throws(() => settings({ PUBLIC_ORIGIN: 'https://example.org/path' }), /PUBLIC_ORIGIN/);
});

test('bundled on-demand URLs agree across the client, native policy, and jobs API', async t => {
  const dir = mkdtempSync(join(tmpdir(), 'qr-default-policy-'));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  const cfg = settings({ ANCHOR_BOARD: process.env.ANCHOR_BOARD, DATA_DIR: dir });
  const netflix = 'https://www.netflix.com/watch/81756595';
  const nicoSm = 'https://www.nicovideo.jp/watch/sm43887707';
  const nicoSo = 'https://www.nicovideo.jp/watch/so23335421';
  const abema = 'https://abema.tv/video/episode/90-2062_s1_p730';
  const supported = [
    netflix,
    'https://www.primevideo.com/detail/0HU8NSAWO6AEW0DH1RNPMTRGLP',
    'https://www.primevideo.com/-/ja/detail/0HU8NSAWO6AEW0DH1RNPMTRGLP',
    'https://www.amazon.co.jp/gp/video/detail/B0DMVRH48Q',
    'https://www.amazon.co.jp/gp/video/detail/0EXAMPLE0123456789ABCDEF01',
    abema,
    nicoSm,
    nicoSo,
  ];
  const rejected = [
    'https://www.primevideo.com/help',
    'https://www.amazon.co.jp/gp/video/storefront',
    'https://www.amazon.co.jp/dp/B0DMVRH48Q',
    'https://abema.tv/video/title/89-118',
    'https://abema.tv/now-on-air/abema-news',
    'https://www.nicovideo.jp/watch/lv345479724',
    'https://live.nicovideo.jp/watch/lv345479724',
    'https://nico.ms/sm43887707',
    'https://www.nicovideo.jp/watch/sm43887707x',
    'https://www.primevideo.com/detail/?autoplay=1',
    'https://www.primevideo.com.example.org/detail/ab?autoplay=1',
    'https://www.amazon.co.jp/gp/video/detail/B0DMVRH48Q/next?autoplay=1',
    'https://www.amazon.co.jp/gp/video/storefront?autoplay=1',
    ...supported.flatMap(url => [url + '#fragment', url + '/', url + '?t=90#fragment']),
    'https://www.netflix.com.example.org/watch/81756595?ref=share',
    'https://www.netflix.com/watch/81756595/?ref=share',
    'https://www.netflix.com/account?ref=share',
    'https://www.nicovideo.jp/watch/lv345479724?ref=share',
    'https://www.nicovideo.jp/watch/%73m43887707?ref=share',
    'https://www.nicovideo.jp:443/watch/sm43887707?ref=share',
    'https://abema.tv/video/title/89-118?ref=share',
    'https://abema.tv/now-on-air/abema-news?ref=share',
    'https://abema.tv/video/episode/%39%30-2062_s1_p730?ref=share',
    'https://www.abema.tv/video/episode/90-2062_s1_p730?ref=share',
  ];
  const lookedUp = [];
  const store = {
    origin: 'https://media.example.org',
    find(key) {
      lookedUp.push(key);
      return { seconds: 10, bytes: 5, movieUrl: this.origin + '/v9/' + key + '.webm' };
    },
    close() {},
  };
  const { get, post } = await listen(t, cfg, store, () => assert.fail('no render in policy test'));
  const { patterns } = await (await get('/api/config')).json();
  for (const [urls, expected] of [[supported, true], [rejected, false]]) {
    for (const url of urls) {
      assert.equal(allowed(url, patterns), expected, url);
      const result = spawnSync(cfg.board, ['--qr-patterns', cfg.rules, '--url', url, '--check-url'], options);
      assert.equal(result.status, expected ? 0 : 2, url);
      const response = await post({ url });
      assert.equal(response.status, expected ? 200 : 400, url);
      const job = await response.json();
      if (expected) {
        assert.equal(job.reused, true);
        assert.equal(job.key, createHash('sha256').update(url).digest('hex'));
      }
    }
  }
  assert.equal(lookedUp.length, supported.length, 'unsupported URLs never reach storage');
  for (const url of supported) {
    for (const suffix of ['?', '?start=94&ref=share&extra=fixture', '?signature=synthetic&token=fixture',
                          '?autoplay=1', '?ref=share&autoplay=0&autoplay=1&resume=39']) {
      const input = url + suffix;
      assert.equal(playbackUrl(input, patterns), url, input);
      assert.equal(playbackUrl(input, ['https://example.org/watch/{digits}']), null);
      assert.equal(allowed(input, patterns), false, input);
      const raw = spawnSync(cfg.board, ['--qr-patterns', cfg.rules, '--url', input, '--check-url'], options);
      assert.equal(raw.status, 2, 'native matcher does not sanitize input');
      const response = await post({ url: input });
      assert.equal(response.status, 200, input);
      const job = await response.json();
      assert.equal(job.reused, true);
      assert.equal(job.key, createHash('sha256').update(url).digest('hex'));
      assert.equal(job.movieUrl, 'https://media.example.org/v9/' + job.key + '.webm');
    }
  }
});

test('form and HTTP API remove known tracking, but the native playback policy stays exact', async t => {
  const cfg = config(t);
  const query = 'https://example.org/v?q=aa_2-3';
  const accepted = [
    [tracked, url],
    [url + '?UTM_CAMPAIGN=fixture%20campaign&gclid=x-y_1&wbraid=a+b', url],
    [url + '?dclid=1&gbraid=2&msclkid=3&ttclid=4&fbclid=', url],
    ['https://example.org/v?utm_term=fixture&q=aa_2-3&utm_content=a', query],
    [url, url],
    [query, query],
  ];
  const rejected = [
    url + '?utm_source=fixture&token=synthetic',
    url + '?utm_source=fixture&X-Amz-Signature=synthetic',
    url + '?utm_source=fixture&start=3',
    url + '?utm_undefined=fixture',
    url + '?ref=fixture',
    url + '?utm_source=fixture#private',
    url + '?%75tm_source=fixture',
    url + '?utm_source=fixture;sig=synthetic',
    url + '?utm_source=fixture%ZZ',
    url + '?utm_source=fixture%0D',
    url + '?utm_source',
    url + '?utm_source=ok&',
    (url + '?utm_source=').padEnd(2001, 'a'),
    query + '&utm_source=fixture&other=1',
    'https://EXAMPLE.org/watch/81756595?utm_source=fixture',
    'https://synthetic@example.org/watch/81756595?utm_source=fixture',
    'https://example.org:443/watch/81756595?utm_source=fixture',
    'https://example.org/watch/%381756595?utm_source=fixture',
  ];
  const keys = [];
  const store = {
    origin: 'https://media.example.org',
    find(key) {
      keys.push(key);
      return { seconds: 10, bytes: 5, movieUrl: this.origin + '/v9/' + key + '.webm' };
    },
    close() {},
  };
  const { post } = await listen(t, cfg, store, () => assert.fail('no renderer for a cache hit'));
  assert(tracked.length > 110);
  for (const [value, clean] of accepted) {
    assert.equal(playbackUrl(value, cfg.patterns), clean, value);
    const response = await post({ url: value });
    assert.equal(response.status, 200, value);
    const job = await response.json();
    assert.equal(job.key, createHash('sha256').update(clean).digest('hex'));
    assert(!JSON.stringify(job).includes('fixture'));
  }
  assert.equal(keys.length, accepted.length);
  assert.equal(new Set(keys).size, 2);
  for (const value of rejected) {
    assert.equal(playbackUrl(value, cfg.patterns), null, value);
    assert.equal((await post({ url: value })).status, 400, value);
  }
  assert.equal((await post({ url: tracked.padEnd(4096, 'a') })).status, 413);
  assert.equal(keys.length, accepted.length, 'rejected input must not touch storage');
  const dirty = url + '?utm_source=fixture';
  assert.equal(allowed(dirty, cfg.patterns), false);
  const raw = spawnSync(cfg.board, ['--qr-patterns', cfg.rules, '--url', dirty, '--check-url'], options);
  assert.equal(raw.status, 2, 'native URLs must already be clean and allowlisted');
});

test('only permitted patterns and valid integer lengths start a job', async t => {
  const cfg = config(t);
  let requests = 0;
  const store = { origin: 'https://media.example.org', find() { requests++; }, close() {} };
  const { get, post } = await listen(t, cfg, store, () => { requests++; });
  assert.equal((await get('/api/healthz')).status, 200);
  assert.equal((await get('/api/healthz', { method: 'HEAD' })).status, 200);
  assert.equal((await get('/api/jobs')).status, 405);
  assert.equal((await get('/')).status, 404);
  assert.deepEqual(await (await get('/api/config')).json(),
    { patterns: cfg.patterns, maxSeconds: 14400, version: 'v9', contentType: 'video/webm', width: 256, height: 144 });
  for (const body of [null, { id: 73, seconds: 4 }, { ...input, id: 73 }, { url: 'other' }, {url: url+'?q', seconds:5},
      {url: 'https://example.org/title/123', seconds:5}, ...[0, -1, 0.5, '30', 14401].map(seconds => ({url, seconds}))]) {
    assert.equal((await post(body)).status, 400, JSON.stringify(body));
  }
  assert.equal((await post(input, { 'Content-Type':'text/plain' })).status, 415);
  assert.equal((await post(input, { Origin:'https://other.example.org' })).status, 403);
  assert.equal((await post({ ...input, url: url.padEnd(4096, '1') })).status, 413);
  assert.equal((await get('/api/jobs/' + '0'.repeat(64))).status, 404);
  assert.equal((await get('/videos/' + '0'.repeat(64) + '.webm')).status, 404);
  assert.equal(requests, 0);
});

test('URL lookup validates the request and never starts a job or looks up arbitrary sites', async t => {
  const cfg = config(t, 'https://qr.example.org');
  const find = t.mock.fn(() => null);
  const render = t.mock.fn();
  const metadata = t.mock.fn();
  const { get, post, lookup } = await listen(t, cfg, { find, close() {} }, render, metadata);
  assert.equal((await get('/api/lookup')).status, 405);
  assert.equal((await get('/api/metadata')).status, 405);
  for (const body of [input, null, { url: 'https://other.example.org/123' }, { url, extra: 1 }]) {
    assert.equal((await lookup(body)).status, 400);
    assert.equal((await post(body, {}, '/api/metadata')).status, 400);
  }
  assert.equal((await lookup({ url }, { 'Content-Type': 'text/plain' })).status, 415);
  assert.equal((await lookup({ url }, { Origin: 'https://other.example.org' })).status, 403);
  assert.equal((await lookup({ url }, { 'Sec-Fetch-Site': 'cross-site' })).status, 403);
  assert.equal((await lookup({ url: url.padEnd(4096, '1') })).status, 413);
  assert.equal(find.mock.callCount(), 0);
  const result = await lookup({ url: tracked });
  assert.equal(result.headers.get('cache-control'), 'no-store');
  assert.deepEqual(await result.json(), { state: 'missing', seconds: null, title: null });
  assert.equal(find.mock.callCount(), 1);
  const key = createHash('sha256').update(url).digest('hex');
  assert.equal(find.mock.calls[0].arguments[0], key);
  assert.equal((await get('/api/jobs/' + key)).status, 404);
  assert.equal(metadata.mock.callCount(), 0);
  assert.equal(render.mock.callCount(), 0);
});

test('lookup prefers existing movies, suggests a duration on a miss and never masks a storage failure', async t => {
  const { board, dataDir } = config(t);
  const cfg = settings({ ANCHOR_BOARD: board, DATA_DIR: dataDir });
  const url = 'https://www.nicovideo.jp/watch/so23335421';
  const input = { url: url + '?start=94&ref=share' };
  const key = createHash('sha256').update(url).digest('hex');
  const saved = { seconds: 61, bytes: 123, movieUrl: 'https://media.example.org/v9/' + key + '.webm' };
  const store = { find: t.mock.fn(() => saved), close() {} };
  const render = t.mock.fn();
  const metadata = t.mock.fn(async () => new Response(
    '<nicovideo_thumb_response status="ok"><thumb><video_id>so23335421</video_id>' +
    '<title>本編</title><length>24:16</length></thumb></nicovideo_thumb_response>'));
  const { lookup, get, post } = await listen(t, cfg, store, render, metadata);
  let now = Date.now();
  t.mock.method(Date, 'now', () => now);
  const ready = { key, ...saved, state: 'ready', progress: 100, reused: true };
  assert.deepEqual(await (await lookup(input)).json(), { ...ready, fetchMetadata: true });
  assert.deepEqual(await (await get('/api/jobs/' + key)).json(), ready);
  assert.equal(metadata.mock.callCount(), 0);
  const details = { title: '本編', seconds: 1456 };
  assert.deepEqual(await (await post(input, {}, '/api/metadata')).json(), details);
  assert.deepEqual(await (await lookup({ url })).json(), { ...ready, title: '本編', contentSeconds: 1456 });
  assert.equal(store.find.mock.callCount(), 1);
  now += 61_000;
  const report = t.mock.method(console, 'error', () => {});
  store.find = () => { throw new Error('unavailable'); };
  assert.equal((await lookup(input)).status, 502);
  assert.equal(report.mock.callCount(), 1);
  assert.equal(metadata.mock.callCount(), 1);
  store.find = () => null;
  assert.deepEqual(await (await lookup(input)).json(), { state: 'missing', ...details });
  assert.equal(metadata.mock.calls[0].arguments[0], 'https://ext.nicovideo.jp/api/getthumbinfo/so23335421');
  assert.equal((await post(input)).status, 400);
  // The generator checks the server's own duration even for direct submissions.
  const conflict = await post({ ...input, seconds: 1455 });
  assert.equal(conflict.status, 409);
  const problem = await conflict.json();
  assert.equal(problem.seconds, 1456);
  assert.equal(problem.title, '本編');
  assert.match(problem.error, /00:24:16/);
  // A movie created between lookup and a valid submit wins.
  store.find = () => saved;
  assert.deepEqual(await (await post({ ...input, seconds: 1456 })).json(), { ...ready, title: '本編', contentSeconds: 1456 });
  assert.equal(metadata.mock.callCount(), 1);
  assert.equal(render.mock.callCount(), 0);
});

test('a proxy origin controls submissions but cannot change the S3 playback URL', async t => {
  const cfg = config(t, 'https://qr.example.org');
  const s3 = storage({
    S3_NORMAL_ENDPOINT: 'https://storage.example.org', S3_NORMAL_BUCKET: 'example-movies',
    S3_NORMAL_PUBLIC_BASE_URL: 'https://media.example.org/movies',
    S3_NORMAL_ACCESS_KEY: 'testing', S3_NORMAL_SECRET_KEY: 'testing',
  });
  const expected = 'https://media.example.org/movies/v9/';
  s3.find = async key => ({ seconds: 123, bytes: 1234, movieUrl: expected + key + '.webm' });
  const { post } = await listen(t, cfg, s3);
  const first = await (await post({ url })).json();
  assert(first.reused);
  assert.equal(first.movieUrl, expected + first.key + '.webm');
  assert.equal((await post(input, { Origin:'https://other.example.org' })).status, 403);
  assert.throws(() => storage({}), /S3_NORMAL_ACCESS_KEY/);
});

test('the shortest allowed movie reports one second of progress', async t => {
  const { board, rules, dataDir } = config(t);
  const progress = [];
  await encode({ board, rules, url, seconds: 1, output: join(dataDir, 'one.webm'), maxBytes: 1024 * 1024,
    signal: AbortSignal.timeout(15000), progress: n => progress.push(n) });
  assert.equal(progress.at(-1), 1);
});

test('native VP8 preserves every luma tile and enforces the output limit', async t => {
  const { board, rules, dataDir } = config(t);
  const seconds = 33;
  const args = { board, rules, url, seconds, signal: AbortSignal.timeout(15000), progress() {} };
  await assert.rejects(encode({ ...args, output: join(dataDir, 'limited.webm'), maxBytes: 100 }),
    /WebM exceeds size limit/);
  const output = join(dataDir, 'exact.webm');
  await encode({ ...args, output, maxBytes: 1024 * 1024 });
  const title = execFileSync('ffprobe', ['-v', 'error', '-show_entries', 'format_tags=title',
    '-of', 'default=nk=1:nw=1', output], options).toString().trim();
  assert.equal(title, 'OverlaySync');
  const expected = execFileSync(board, ['--qr-patterns', rules, '--url', url, '--gray', String(seconds)], options);
  const actual = execFileSync('ffmpeg', ['-nostdin', '-v', 'error', '-i', output,
    '-vf', 'extractplanes=y', '-pix_fmt', 'gray', '-f', 'rawvideo', 'pipe:1'], options);
  assert(expected.equals(actual));
});

test('real encoder and AWS SDK store only v9 WebM and leave legacy movies untouched', { timeout: 60000 }, async t => {
  const { board, dataDir } = config(t);
  const cfg = settings({ ANCHOR_BOARD: board, DATA_DIR: dataDir });
  const url = 'https://abema.tv/video/episode/90-2062_s1_p730';
  const sharedUrl = url + '?t=94&extra=fixture&ref=share&fbclid=' + 'a'.repeat(128);
  const expectedKey = createHash('sha256').update(url).digest('hex');
  const path = '/example-movies/v9/' + expectedKey + '.webm';
  const legacy = new Map([
    ['/example-movies/v8/' + expectedKey + '.webm', 'video/webm'],
    ['/example-movies/v6/' + expectedKey + '.mp4', 'video/mp4'],
    ['/example-movies/v7-webm-2px/' + expectedKey + '.webm', 'video/webm'],
  ]);
  const seconds = 33;
  let movie;
  const requests = [];
  const endpoint = createServer(async (req, res) => {
    const { method, headers } = req;
    const pathname = req.url.split('?')[0];
    requests.push({ method, pathname });
    if (legacy.has(pathname) && method === 'HEAD') {
      return res.writeHead(200, {
        'content-type': legacy.get(pathname), 'content-length': 19432, 'x-amz-meta-seconds': '3',
      }).end();
    }
    if (pathname !== path) return res.writeHead(404).end();
    if (method === 'HEAD') {
      if (!movie) return res.writeHead(404).end();
      return res.writeHead(200, {
        'content-type': movie.type, 'content-length': movie.bytes.length, 'x-amz-meta-seconds':movie.seconds,
      }).end();
    }
    if (method !== 'PUT' || movie) return res.writeHead(412).end();
    const chunks = [];
    for await (const chunk of req) chunks.push(chunk);
    movie = {
      bytes: Buffer.concat(chunks), type: headers['content-type'], seconds: headers['x-amz-meta-seconds'],
      condition: headers['if-none-match'], digest: headers['x-amz-checksum-sha256'],
    };
    res.writeHead(200, { ETag: '"test"' }).end();
  });
  endpoint.listen(0, '127.0.0.1');
  await once(endpoint, 'listening');
  t.after(() => endpoint.close());
  const host = 'http://127.0.0.1:' + endpoint.address().port;
  const store = storage({
    S3_NORMAL_ENDPOINT: host, S3_NORMAL_BUCKET: 'example-movies', S3_NORMAL_PUBLIC_BASE_URL: host + '/example-movies',
    S3_NORMAL_ACCESS_KEY:'test', S3_NORMAL_SECRET_KEY:'test',
  });
  const { get, post } = await listen(t, cfg, store, undefined, async () => new Response('', { status: 503 }));
  assert.equal((await post({url})).status, 400);
  const first = await post({ url: sharedUrl, seconds });
  assert.equal(first.status, 202);
  const { key } = await first.json();
  assert.equal(key, expectedKey);
  const job = await waitForJob(get, key);
  assert.equal(job.state, 'ready');
  assert.equal(job.movieUrl, host + path);
  assert.equal(movie.type, 'video/webm');
  assert.equal(movie.seconds, String(seconds));
  assert.equal(movie.bytes.length, job.bytes);
  assert.equal(movie.condition, '*');
  assert.equal(movie.digest, createHash('sha256').update(movie.bytes).digest('base64'));
  for (const value of [{ url }, { url: url + '?position=900&ref=second-share', seconds: 100 }]) {
    const cached = await post(value);
    assert.equal(cached.status, 200);
    const found = await cached.json();
    assert(found.reused);
    assert.equal(found.movieUrl, job.movieUrl);
    assert.equal(found.seconds, seconds);
  }
  assert(requests.every(r => r.pathname === path));
  assert.equal(requests.filter(r => r.method === 'PUT').length, 1);
  const file = join(cfg.dataDir, 'downloaded.webm');
  writeFileSync(file, movie.bytes);
  const { streams, frames } = JSON.parse(execFileSync('ffprobe', [
    '-v', 'error', '-select_streams', 'v:0', '-show_frames', '-show_streams',
    '-show_entries', 'stream=codec_name,width,height,avg_frame_rate:frame=pts_time,key_frame', '-of', 'json', file,
  ], options));
  assert.equal(streams.length, 1);
  const [video] = streams;
  assert.equal(video.codec_name, 'vp8');
  assert.equal(video.width, 256);
  assert.equal(video.height, 144);
  assert.equal(video.avg_frame_rate, '1/1');
  assert.deepEqual(frames.map(frame => Number(frame.pts_time)), Array.from({ length: seconds }, (_, i) => i));
  assert.deepEqual(frames.flatMap((frame, i) => frame.key_frame ? [i] : []), [0, 30]);
  const raw = execFileSync('ffmpeg', ['-nostdin', '-v', 'error', '-i', 'pipe:0', '-an', '-fps_mode', 'passthrough',
    '-pix_fmt', 'gray', '-f', 'rawvideo', 'pipe:1'], { ...options, input: movie.bytes });
  const decoder = process.env.ANCHOR_TESTS || join(dirname(cfg.board), 'anchor-tests' + (process.platform === 'win32' ? '.exe' : ''));
  const result = execFileSync(decoder, ['--url-frames', url, '0', '1', String(seconds)], { ...options, input: raw });
  assert.match(String(result), /33 QR clocks and 132 markers verified, t=0\.\.32/);
  for (const second of [0, 1, 15, 29, 30, 31, 32]) {
    const frame = execFileSync('ffmpeg', ['-nostdin', '-v', 'error', '-ss', String(second), '-i', file, '-an',
      '-frames:v', '1', '-pix_fmt', 'gray', '-f', 'rawvideo', 'pipe:1'], options);
    const found = execFileSync(decoder, ['--url-frames', url, String(second), '1', '1'], { ...options, input: frame });
    assert.match(String(found), /1 QR clocks and 4 markers verified/);
  }
});
