import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtempSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { tmpdir } from 'node:os';
import { setImmediate as tick } from 'node:timers/promises';
import { createJobs, movieKey } from '../jobs.mjs';
import { clock, duration } from '../shared/format.mjs';

const video = { url: 'https://example.org/watch/123', seconds: 10 };
function fixture(t) {
  const dataDir = mkdtempSync(join(tmpdir(), 'qr-store-'));
  t.after(() => rmSync(dataDir, { recursive: true, force: true }));
  const settings = { dataDir, patterns: ['https://example.org/watch/{digits}'], maxSeconds: 14400 };
  const objects = new Map();
  const store = {
    async find(key) { return objects.get(key); },
    async upload({ key, seconds, bytes }) {
      assert.equal(objects.has(key), false);
      const saved = { seconds, bytes, movieUrl: 'https://media.example.net/movies/v9/' + key + '.webm' };
      objects.set(key, saved);
      return { ...saved, reused: false };
    },
    close() {},
  };
  return { settings, store, objects };
}

test('duration input accepts film runtimes, minutes and plain seconds', () => {
  assert.equal(clock(8679), '02:24:39');
  assert.equal(duration('2:24:39'), 8679);
  assert.equal(duration('8679'), 8679);
  assert.equal(duration('91:02'), 5462);
  for (const invalid of ['2.2', '-1', '20:60', '1:60:00', '10:2', '1:23:4', '']) {
    assert.equal(duration(invalid), 0);
  }
});

test('deduplicates by URL even with a different duration, while queued, uploading or after restart', async t => {
  const { settings, store, objects } = fixture(t);
  const complete = [];
  const jobs = createJobs(settings, store, async ({ output, progress }) => {
    progress(4);
    progress(2);
    await new Promise(resolve => complete.push(resolve));
    writeFileSync(output, 'movie');
  });
  const [first, other] = await Promise.all([jobs.submit(video), jobs.submit({ ...video, seconds: 30 })]);
  assert.equal(first.key, movieKey(video.url));
  assert.equal(first.state, 'generating');
  assert.equal(first.progress, 38);
  assert.deepEqual(first, other);
  assert.deepEqual(await jobs.submit({ url: video.url }), first);
  assert.deepEqual(await jobs.lookup({ url: video.url }), first);
  const next = { url: video.url + '4', seconds: 5 };
  const second = await jobs.submit(next);
  assert.notEqual(first.key, second.key);
  assert.equal(second.position, 1);
  assert.deepEqual(await jobs.lookup({ url: next.url }), second);
  assert.deepEqual(await jobs.submit({ ...next, seconds: 7 }), second);
  assert.equal(complete.length, 1);
  const send = store.upload;
  let release;
  store.upload = async input => {
    await new Promise(resolve => { release = resolve; });
    return send(input);
  };
  complete.shift()();
  await tick();
  assert.equal(jobs.status(first.key).state, 'uploading');
  assert.equal((await jobs.lookup({ url: video.url })).state, 'uploading');
  assert.equal((await jobs.submit(video)).state, 'uploading');
  store.upload = send;
  release();
  await tick();
  const ready = jobs.status(first.key);
  assert.equal(ready.state, 'ready');
  assert.equal(ready.progress, 100);
  assert.equal(ready.bytes, 5);
  assert.equal(ready.reused, false);
  assert(!JSON.stringify(ready).includes('example.org'));
  assert.equal(jobs.status(second.key).state, 'generating');
  complete.shift()();
  await tick();
  await jobs.close();
  assert.equal(objects.size, 2);
  assert.deepEqual(readdirSync(settings.dataDir), []);

  const restarted = createJobs(settings, store, () => assert.fail('cache miss'));
  for (const request of [{ url: video.url }, { ...video, seconds: 20 }]) {
    const reused = await restarted.submit(request);
    assert.equal(reused.movieUrl, ready.movieUrl);
    assert.equal(reused.seconds, video.seconds);
    assert.equal(reused.reused, true);
    assert.equal(restarted.status(reused.key).movieUrl, ready.movieUrl);
  }
  await restarted.close();
});

test('startup removes interrupted current encodes without touching older or unrelated files', async t => {
  const { settings, store } = fixture(t);
  const key = movieKey(video.url);
  const keep = ['vrc3-' + key + '.part', 'vrc-v4-' + key + '.part', 'vrc-v5-' + key + '.part',
    'vrc-v6-' + key + '.part', 'vrc-v7-webm-2px-' + key + '.part', 'vrc-v8-' + key + '.part', 'overlaysync-v9-other.part', 'unrelated.mp4'];
  for (const name of [...keep, 'overlaysync-v9-' + key + '.part']) {
    writeFileSync(join(settings.dataDir, name), 'untouched');
  }
  const jobs = createJobs(settings, store, () => assert.fail('no render'));
  assert.deepEqual(readdirSync(settings.dataDir).sort(), keep.sort());
  await jobs.close();
});

test('a failed S3 check never starts an encode and failed uploads never return a URL', async t => {
  const { settings, store } = fixture(t);
  const report = t.mock.method(console, 'error', () => {});
  let renders = 0;
  const jobs = createJobs(settings, store, async ({ output }) => {
    renders++;
    writeFileSync(output, 'test');
  });
  const find = store.find;
  const send = store.upload;
  store.find = async () => { throw new Error('access denied'); };
  await assert.rejects(jobs.submit(video), { status: 502 });
  assert.equal(renders, 0);
  store.find = find;
  store.upload = async () => { throw new Error('failed PUT'); };
  const { key } = await jobs.submit(video);
  await tick();
  assert.equal(jobs.status(key).state, 'failed');
  assert.equal(jobs.status(key).movieUrl, undefined);
  assert.deepEqual(readdirSync(settings.dataDir), []);
  assert.equal(report.mock.callCount(), 2);
  store.upload = send;
  assert.equal((await jobs.submit(video)).key, key);
  await tick();
  assert.equal(jobs.status(key).state, 'ready');
  await jobs.close();
});

test('only new URLs need a length, queue is bounded, aborted work never goes to S3', async t => {
  const { settings, store, objects } = fixture(t);
  const jobs = createJobs(settings, store, async ({ signal, output }) => {
    writeFileSync(output, 'pending');
    await new Promise(resolve => signal.addEventListener('abort', resolve, { once: true }));
  });
  await assert.rejects(jobs.submit({ url: video.url }), { status: 400 });
  const current = await jobs.submit(video);
  for (let i = 1; i < 9; i++) assert.equal((await jobs.submit({ ...video, url: video.url + i })).position, i);
  assert.equal((await jobs.submit(video)).key, current.key);
  await assert.rejects(jobs.submit({ ...video, url: video.url + '9' }), { status: 429 });
  await jobs.close();
  assert.deepEqual(readdirSync(settings.dataDir), []);
  assert.equal(objects.size, 0);
  await assert.rejects(jobs.submit(video), { status: 503 });
});

test('metadata is shared across lookups and direct submissions, then refreshed after expiry', async t => {
  const { settings, store } = fixture(t);
  const url = 'https://abema.tv/video/episode/123-4_s1_p1';
  settings.patterns.push('https://abema.tv/video/episode/{slug}');
  let now = Date.now();
  t.mock.method(Date, 'now', () => now);
  const find = t.mock.method(store, 'find');
  const render = t.mock.fn(async ({ output }) => writeFileSync(output, 'movie'));
  const metadata = t.mock.fn(async endpoint => {
    await tick();
    return new Response('<script type="application/ld+json">' +
      JSON.stringify({ '@type': 'VideoObject', url: endpoint, name: '作品名', duration: 'PT2M' }) + '</script>');
  });
  const jobs = createJobs(settings, store, render, metadata);
  t.after(() => jobs.close());
  const urls = [url, url + '?ref=share', url + '?t=91'];
  const results = await Promise.all(urls.map(url => jobs.lookup({ url })));
  for (const value of results) assert.deepEqual(value, { state: 'missing', seconds: 120, title: '作品名' });
  assert.equal(find.mock.callCount(), 1);
  assert.equal(metadata.mock.callCount(), 1);
  now += 23 * 60 * 60_000;
  await assert.rejects(jobs.submit({ url, seconds: 119 }), { status: 409 });
  assert.equal(metadata.mock.callCount(), 1);
  assert.equal(render.mock.callCount(), 0);
  now += 60 * 60_000;
  const [submitted, conflict] = await Promise.allSettled([
    jobs.submit({ url, seconds: 120 }), jobs.submit({ url: urls[1], seconds: 121 }),
  ]);
  assert.equal(submitted.value.title, '作品名');
  assert.equal(conflict.reason.status, 409);
  assert.equal(metadata.mock.callCount(), 2);
  assert.equal(render.mock.callCount(), 1);
  await tick();
  const ready = await jobs.lookup({ url });
  assert.equal(ready.title, '作品名');
  assert.equal(ready.state, 'ready');
  assert.equal(ready.reused, true);
  assert.equal(find.mock.callCount(), 2);
});

test('an unavailable provider is briefly cached but checked again before accepting a manual length', async t => {
  const { settings, store } = fixture(t);
  const url = 'https://www.nicovideo.jp/watch/sm9';
  settings.patterns.push('https://www.nicovideo.jp/watch/sm{digits}');
  const metadata = t.mock.fn(async () => new Response('', { status: 503 }));
  const render = t.mock.fn();
  const jobs = createJobs(settings, store, render, metadata);
  t.after(() => jobs.close());
  let now = Date.now();
  t.mock.method(Date, 'now', () => now);
  for (let i = 0; i < 3; i++) assert.equal((await jobs.lookup({ url })).seconds, null);
  assert.equal(metadata.mock.callCount(), 1);
  now += 61_000;
  assert.equal((await jobs.lookup({ url })).seconds, null);
  assert.equal(metadata.mock.callCount(), 2);
  metadata.mock.mockImplementation(async () => new Response(
    '<nicovideo_thumb_response status="ok"><thumb><video_id>sm9</video_id>' +
    '<title>例</title><length>5:20</length></thumb></nicovideo_thumb_response>'));
  await assert.rejects(jobs.submit({ url, seconds: 321 }), { status: 409, details: { title: '例', seconds: 320 } });
  assert.equal((await jobs.lookup({ url })).seconds, 320);
  assert.equal(metadata.mock.callCount(), 3);
  assert.equal(render.mock.callCount(), 0);
});

test('a confirmed removal immediately invalidates the cached playback link', async t => {
  const { settings, store, objects } = fixture(t);
  const render = t.mock.fn();
  const jobs = createJobs(settings, store, render);
  t.after(() => jobs.close());
  const input = { url: video.url };
  const key = movieKey(input.url);
  objects.set(key, { seconds: 5, bytes: 42, movieUrl: 'https://media.example.org/v9/' + key + '.webm' });
  assert.equal((await jobs.lookup(input)).state, 'ready');
  objects.delete(key);
  await assert.rejects(jobs.submit(input), { status: 400 });
  assert.equal((await jobs.lookup(input)).state, 'missing');
  assert.throws(() => jobs.status(key), { status: 404 });
  assert.equal(render.mock.callCount(), 0);
});

test('busy metadata lookups cannot turn a conflicting submission into a manual job', async t => {
  const { settings, store } = fixture(t);
  const url = 'https://www.nicovideo.jp/watch/sm';
  settings.patterns.push(url + '{digits}');
  const gate = Promise.withResolvers();
  const render = t.mock.fn();
  const metadata = t.mock.fn(async endpoint => {
    await gate.promise;
    return new Response('<nicovideo_thumb_response status="ok"><thumb><video_id>' + endpoint.split('/').at(-1) +
      '</video_id><length>0:15</length></thumb></nicovideo_thumb_response>');
  });
  const jobs = createJobs(settings, store, render, metadata);
  t.after(() => jobs.close());
  const lookups = [1, 2, 3, 4].map(n => jobs.lookup({ url: url + n }));
  await tick();
  const same = assert.rejects(jobs.submit({ url: url + 1, seconds: 14 }), { status: 409 });
  await assert.rejects(jobs.submit({ url: url + 5, seconds: 14 }), { status: 429 });
  gate.resolve();
  await Promise.all([...lookups, same]);
  assert.equal(metadata.mock.callCount(), 4);
  assert.equal(render.mock.callCount(), 0);
});
