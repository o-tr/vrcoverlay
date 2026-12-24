// Each container and QR layout has its own cache. Keep old objects readable.
// The native --webm-2px path stores the renderer's 256x144 grid directly.
const cacheNamespace = process.env.QR_MOVIE_FORMAT ?? 'v6';
const formats = ['v6', 'v7', 'v7-webm', 'v7-webm-2px'];
if (!formats.includes(cacheNamespace)) throw new Error('QR_MOVIE_FORMAT must be one of ' + formats.join(', '));
const twoPixel = cacheNamespace === 'v7-webm-2px';
const webm = cacheNamespace === 'v7-webm' || twoPixel;
export const movieFormat = Object.freeze({
  cacheNamespace,
  centerClock: cacheNamespace !== 'v6',
  webm,
  twoPixel,
  extension: webm ? '.webm' : '.mp4',
  contentType: webm ? 'video/webm' : 'video/mp4',
  width: twoPixel ? 256 : 1024,
  height: twoPixel ? 144 : 576,
  frameRate: 1,
  keyframeSeconds: 30,
});
