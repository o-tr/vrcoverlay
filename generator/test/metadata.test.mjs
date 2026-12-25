import { test } from 'node:test';
import assert from 'node:assert/strict';
import { metadataSource, readMetadata } from '../metadata.mjs';
import { playbackUrl } from '../shared/format.mjs';

const nico = 'https://www.nicovideo.jp/watch/sm9';
const episode = 'https://abema.tv/video/episode/90-2062_s1_p730';
const signal = new AbortController().signal;

function lookup(url, request) {
  const source = metadataSource(url);
  return source && readMetadata(source, signal, request);
}

function thumb(length, id = 'sm9', status = 'ok') {
  return '<nicovideo_thumb_response status="' + status + '"><thumb><video_id>' + id +
    '</video_id><length>' + length + '</length></thumb></nicovideo_thumb_response>';
}

function video(duration, url = episode, type = 'VideoObject') {
  return '<script type="application/ld+json">' +
    JSON.stringify({ '@type': type, url, duration }) + '</script>';
}

test('Niconico reads total minutes and verifies the returned ID and status', async () => {
  const hint = xml => lookup(nico, async () => new Response(xml));
  const named = thumb('5:20').replace('<thumb>', '<thumb><title>動画 &amp; &lt;例&gt; &#x41;&#66;</title>');
  assert.deepEqual(await hint(named), { title: '動画 & <例> AB', seconds: 320 });
  assert.deepEqual(await hint(thumb('144:39')), { title: null, seconds: 8679 });
  for (const body of [thumb('0:00'), thumb('1:60'), thumb('00:01', 'so1'), thumb('1:01', 'sm9', 'fail'), 'not XML']) {
    assert.equal(await hint(body), null);
  }
});

test('ABEMA only uses public VideoObject data for the exact episode', async () => {
  const hint = html => lookup(episode, async () => new Response(html));
  const other = video('PT4M', episode + '1') + video('PT99S', episode, 'Clip');
  const named = video('PT1M32S').replace('{"@type"', '{"name":"  テスト  第1話  ","@type"');
  assert.deepEqual(await hint(other + named), { title: 'テスト 第1話', seconds: 92 });
  assert.deepEqual(await hint(named.replace('PT1M32S', '?')), { title: 'テスト 第1話', seconds: null });
  assert.equal((await hint(video('PT2H24M39S'))).seconds, 8679);
  assert.equal((await hint(video('PT45S'))).seconds, 45);
  assert.equal(await hint(other + video('two minutes')), null);
  assert.equal(await hint('<script>window.data = ' + JSON.stringify({ duration: 'PT2M' }) + '</script>'), null);
});

test('canonical watch URLs keep the metadata cache key consistent with the QR', () => {
  const patterns = ['https://www.nicovideo.jp/watch/sm{digits}', 'https://www.nicovideo.jp/watch/so{digits}',
    'https://abema.tv/video/episode/{slug}'];
  for (const url of [nico, 'https://www.nicovideo.jp/watch/so42', episode]) {
    const input = url + '?from=share&autoplay=1';
    const clean = playbackUrl(input, patterns);
    assert.equal(clean, url);
    assert.equal(metadataSource(input), null);
    const endpoint = url === episode ? url : 'https://ext.nicovideo.jp/api/getthumbinfo/' + url.split('/').at(-1);
    assert.equal(metadataSource(clean).url, endpoint);
  }
});

test('metadata fetches are restricted, bounded and optional', async t => {
  const request = t.mock.fn(async () => new Response(video('PT2M')));
  for (const url of [nico + '?extra=1', episode + '/other', 'https://www.netflix.com/watch/123',
      'https://example.org/video/episode/123', 'https://abema.tv.example.org/video/episode/123']) {
    assert.equal(await lookup(url, request), null);
  }
  assert.equal(request.mock.callCount(), 0);
  assert.equal((await lookup(episode, request)).seconds, 120);
  const [endpoint, options] = request.mock.calls[0].arguments;
  assert.equal(endpoint, episode);
  assert.equal(options.redirect, 'error');
  assert.equal(options.credentials, 'omit');
  assert(options.signal instanceof AbortSignal);
  for (const fetch of [
    async () => { throw new Error('offline'); },
    async () => new Response(thumb('1:20'), { status: 503 }),
    async () => new Response(thumb('1:20'), { headers: { 'content-length': '1000000' } }),
    async () => new Response(thumb('1:20') + ' '.repeat(65536)),
  ]) assert.equal(await lookup(nico, fetch), null);
});
