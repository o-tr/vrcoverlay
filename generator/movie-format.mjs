// Bump the cache namespace when the encoded MP4 format changes. Old
// MP4 URLs remain usable, but viewers from before v6 cannot read v6 movies.
// The native renderer (frameW x frameH) must produce the same size.
export const movieFormat = Object.freeze({
  cacheNamespace: 'v6',
  width: 1024,
  height: 576,
  frameRate: 1,
  keyframeSeconds: 30,
});
