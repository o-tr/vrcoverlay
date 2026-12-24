import { S3Client, HeadObjectCommand } from '@aws-sdk/client-s3';
import { createReadStream } from 'node:fs';
import { Upload } from '@aws-sdk/lib-storage';
import { movieFormat } from './movie-format.mjs';

function baseURL(value) {
  const url = new URL(value);
  const local = ['127.0.0.1', 'localhost', '[::1]', 's3'].includes(url.hostname);
  if ((url.protocol !== 'https:' && !(local && url.protocol === 'http:')) ||
      url.username || url.password || url.search || url.hash) throw new Error('Invalid S3 URL');
  return url.href.replace(/\/+$/, '');
}

// The browser sees only the readable movie URL. No credentials or signed PUT URLs
// cross the application API. Only a missing object counts as a cache miss.
export function storage(env = process.env) {
  const accessKeyId = env.S3_NORMAL_ACCESS_KEY;
  const secretAccessKey = env.S3_NORMAL_SECRET_KEY;
  if (!accessKeyId || !secretAccessKey) throw new Error('Set S3_NORMAL_ACCESS_KEY and S3_NORMAL_SECRET_KEY');
  for (const key of ['S3_NORMAL_ENDPOINT', 'S3_NORMAL_BUCKET', 'S3_NORMAL_PUBLIC_BASE_URL']) {
    if (!env[key]?.trim()) throw new Error('Set ' + key);
  }
  const endpoint = baseURL(env.S3_NORMAL_ENDPOINT);
  const Bucket = env.S3_NORMAL_BUCKET;
  // Publishing a movie must never implicitly disclose the storage endpoint.
  const base = baseURL(env.S3_NORMAL_PUBLIC_BASE_URL);
  if (!/^[a-z0-9][a-z0-9.-]{1,61}[a-z0-9]$/.test(Bucket)) {
    throw new Error('Invalid S3 bucket');
  }
  const s3 = new S3Client({
    endpoint, region: 'auto', forcePathStyle: true, maxAttempts: 2,
    credentials: { accessKeyId, secretAccessKey },
  });
  const object = key => ({ Bucket, Key: movieFormat.cacheNamespace + '/' + key + movieFormat.extension });

  async function find(key, signal) {
    const target = object(key);
    let info;
    try {
      info = await s3.send(new HeadObjectCommand(target), { abortSignal: signal });
    } catch (e) {
      if (e.$metadata?.httpStatusCode === 404 && e.name !== 'NoSuchBucket') return null;
      throw e;
    }
    const seconds = Number(info.Metadata?.seconds);
    if (info.ContentType !== movieFormat.contentType || !info.ContentLength ||
        !Number.isInteger(seconds) || seconds < 1 || seconds > 86400) {
      throw new Error('Unexpected object at the QR movie key');
    }
    return { seconds, bytes: info.ContentLength, movieUrl: base + '/' + target.Key };
  }

  async function upload({ key, file, seconds, bytes, signal }) {
    signal.throwIfAborted();
    const body = createReadStream(file);
    const transfer = new Upload({
      client: s3, partSize: 16 * 1024 * 1024, queueSize: 2, leavePartsOnError: false,
      params: {
        ...object(key), Body: body, ContentLength: bytes, ContentType: movieFormat.contentType,
        ChecksumAlgorithm: 'SHA256', Metadata: { seconds: String(seconds) }, IfNoneMatch: '*',
      },
    });
    const cancel = () => { void transfer.abort(); };
    signal.addEventListener('abort', cancel, { once: true });
    let exists = false;
    try {
      await transfer.done();
    } catch (e) {
      if (e.$metadata?.httpStatusCode !== 412) throw e;
      // A concurrent generator finished first. Keep that object.
      exists = true;
    } finally {
      signal.removeEventListener('abort', cancel);
      body.destroy();
    }
    const saved = await find(key, signal);
    if (!saved || (!exists && (saved.seconds !== seconds || saved.bytes !== bytes))) {
      throw new Error('S3 movie verification failed');
    }
    return { ...saved, reused: exists };
  }

  return { find, upload, close: () => s3.destroy() };
}
