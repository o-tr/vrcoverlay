// The native encoder returns only validated rules. Keep matching literal and
// anchored, including the query, on both sides of the HTTP boundary.
export function allowed(url, patterns) {
  if (typeof url !== 'string' || !url.length || url.length > 110) return false;
  return patterns.some(pattern => {
    const digits = pattern.endsWith('{digits}');
    if (!digits && !pattern.endsWith('{slug}')) return url === pattern;
    const prefix = pattern.slice(0, digits ? -8 : -6);
    const tail = url.slice(prefix.length);
    return url.startsWith(prefix) && tail.length > 0 &&
      !(digits ? /[^0-9]/ : /[^a-zA-Z0-9_-]/).test(tail);
  });
}

// These watch-page paths fully identify the video. Other playback URLs only
// lose known campaign/click attribution parameters.
export const nicoWatch = /^https:\/\/www\.nicovideo\.jp\/watch\/((?:sm|so)[0-9]+)$/;
export const abemaEpisode = /^https:\/\/abema\.tv\/video\/episode\/([a-zA-Z0-9_-]+)$/;
const querylessWatchPaths = [
  /^https:\/\/www\.netflix\.com\/watch\/[0-9]+$/,
  /^https:\/\/www\.primevideo\.com\/(?:-\/ja\/)?detail\/[a-zA-Z0-9_-]+$/,
  /^https:\/\/www\.amazon\.co\.jp\/gp\/video\/detail\/[a-zA-Z0-9_-]+$/,
  nicoWatch, abemaEpisode,
];
const trackingKeys = new Set([
  'utm_source', 'utm_medium', 'utm_campaign', 'utm_term', 'utm_content', 'utm_id',
  'utm_source_platform', 'utm_creative_format', 'utm_marketing_tactic',
  'gclid', 'dclid', 'gbraid', 'wbraid', 'fbclid', 'msclkid', 'ttclid',
]);

export function playbackUrl(input, patterns) {
  // The JSON API caps the whole request at 2 KiB. Leave room for the other fields.
  if (typeof input !== 'string' || input.length > 2000 || /[^!-~]/.test(input) || input.includes('#')) {
    return null;
  }
  const query = input.indexOf('?');
  if (query < 0) return allowed(input, patterns) ? input : null;
  // Do not decode or reserialize the authority or path.
  const path = input.slice(0, query);
  if (querylessWatchPaths.some(pattern => pattern.test(path))) return allowed(path, patterns) ? path : null;

  const kept = input.slice(query + 1).split('&').filter(field => {
    const eq = field.indexOf('=');
    if (eq <= 0 || !trackingKeys.has(field.slice(0, eq).toLowerCase())) return true;
    // Standard query value syntax only; leave malformed or encoded control
    // characters untouched so the allowlist still rejects them.
    return !/^(?:[a-z0-9._~+-]|%(?![01][0-9a-f]|7f)[0-9a-f]{2})*$/i.test(field.slice(eq + 1));
  });
  const clean = path + (kept.length ? '?' + kept.join('&') : '');
  return allowed(clean, patterns) ? clean : null;
}

export function clock(seconds) {
  return [Math.floor(seconds / 3600), Math.floor(seconds / 60) % 60, seconds % 60]
    .map(n => String(n).padStart(2, '0')).join(':');
}

export function duration(text) {
  const value = text.trim();
  if (/^\d{1,6}$/.test(value)) return Number(value);
  if (!/^(?:\d{1,2}:)?\d{1,2}:[0-5]\d$/.test(value)) return 0;
  const fields = value.split(':').map(Number);
  if (fields.length === 3 && fields[1] > 59) return 0;
  return fields.reduce((seconds, n) => seconds * 60 + n, 0);
}
