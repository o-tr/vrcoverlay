import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtempSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { tmpdir } from 'node:os';
import { setImmediate as tick } from 'node:timers/promises';
import { createJobs, movieKey } from '../jobs.mjs';
import { movieFormat } from '../movie-format.mjs';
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
      const saved = { seconds, bytes, movieUrl: 'https://media.example.net/movies/v6/' + key + '.mp4' };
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
  const next = { url: video.url + '4', seconds: 5 };
  const second = await jobs.submit(next);
  assert.notEqual(first.key, second.key);
  assert.equal(second.position, 1);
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
  const keep = ['vrc3-' + key + '.part', 'vrc-v4-' + key + '.part', 'vrc-v5-' + key + '.part', 'vrc-v6-other.part', 'unrelated.mp4'];
  for (const name of [...keep, 'vrc-' + movieFormat.cacheNamespace + '-' + key + '.part']) {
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
