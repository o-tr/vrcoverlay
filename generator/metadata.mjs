// Read only public metadata from these two providers. A custom playback rule
// must never turn the generator into a fetcher for arbitrary URLs.
async function readText(request, url, signal, limit) {
  const response = await request(url, {
    signal, redirect: 'error', credentials: 'omit',
  });
  if (!response.ok || !response.body || Number(response.headers.get('content-length')) > limit) {
    await response.body?.cancel();
    return '';
  }
  const chunks = [];
  let size = 0;
  // Also bound chunked and decompressed bodies.
  for await (const chunk of response.body) {
    size += chunk.length;
    if (size > limit) return '';
    chunks.push(chunk);
  }
  return Buffer.concat(chunks).toString('utf8');
}

function xmlTitle(xml) {
  const text = /<title>([^<]*)<\/title>/.exec(xml)?.[1];
  const entities = { amp: '&', lt: '<', gt: '>', quot: '"', apos: "'" };
  return text?.replace(/&(amp|lt|gt|quot|apos|#\d{1,7}|#x[\da-fA-F]{1,6});/g, (original, entity) => {
    if (entity[0] !== '#') return entities[entity];
    const n = entity[1] === 'x' ? parseInt(entity.slice(2), 16) : Number(entity.slice(1));
    return n <= 0x10ffff ? String.fromCodePoint(n) : original;
  });
}

function nicoInfo(xml, id) {
  if (!/<nicovideo_thumb_response\s+status="ok">/.test(xml) ||
      !xml.includes('<video_id>' + id + '</video_id>')) return null;
  // getthumbinfo uses total minutes, including for films longer than 99 minutes.
  const match = /<length>(\d{1,4}):([0-5]\d)<\/length>/.exec(xml);
  const seconds = match ? Number(match[1]) * 60 + Number(match[2]) : null;
  return { title: xmlTitle(xml), seconds };
}

function abemaInfo(html, url) {
  const blocks = /<script\b[^>]*\stype=["']application\/ld\+json["'][^>]*>([\s\S]*?)<\/script>/gi;
  for (const [, json] of html.matchAll(blocks)) {
    let data;
    try { data = JSON.parse(json); } catch { continue; }
    if (data?.['@type'] !== 'VideoObject' || data.url !== url) continue;
    const match = typeof data.duration === 'string' &&
      /^PT(?:(\d{1,2})H)?(?:(\d{1,4})M)?(?:(\d{1,5})S)?$/.exec(data.duration);
    const seconds = match ? Number(match[1] || 0) * 3600 + Number(match[2] || 0) * 60 + Number(match[3] || 0) : null;
    return { title: data.name, seconds };
  }
  return null;
}

export function metadataSource(url) {
  const nico = /^https:\/\/www\.nicovideo\.jp\/watch\/((?:sm|so)\d+)$/.exec(url);
  const abema = /^https:\/\/abema\.tv\/video\/episode\/([a-zA-Z0-9_-]+)$/.exec(url);
  if (nico) {
    return {
      url: 'https://ext.nicovideo.jp/api/getthumbinfo/' + nico[1],
      limit: 64 * 1024, parse: xml => nicoInfo(xml, nico[1]),
    };
  }
  if (abema) {
    const page = 'https://abema.tv/video/episode/' + abema[1];
    return { url: page, limit: 512 * 1024, parse: html => abemaInfo(html, page) };
  }
  return null;
}

export async function readMetadata(source, signal, request = fetch) {
  const deadline = AbortSignal.any([signal, AbortSignal.timeout(3000)]);
  try {
    const info = source.parse(await readText(request, source.url, deadline, source.limit));
    if (!info) return null;
    const title = typeof info.title === 'string' ? info.title.replace(/\s+/g, ' ').trim().slice(0, 512) : '';
    const seconds = Number.isInteger(info.seconds) && info.seconds > 0 ? info.seconds : null;
    return title || seconds ? { title: title || null, seconds } : null;
  } catch {
    // A provider outage, redirect or timeout leaves manual entry available.
    return null;
  }
}
