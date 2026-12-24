import { test } from 'node:test';
import assert from 'node:assert/strict';
import { mkdtempSync, rmSync, writeFileSync, truncateSync } from 'node:fs';
import { join } from 'node:path';
import { tmpdir } from 'node:os';
import {
  S3Client, HeadObjectCommand, PutObjectCommand, CreateMultipartUploadCommand,
  UploadPartCommand, CompleteMultipartUploadCommand, AbortMultipartUploadCommand,
} from '@aws-sdk/client-s3';
import { storage } from '../storage.mjs';
import { movieFormat } from '../movie-format.mjs';

const MiB = 1024 * 1024;
const key = 'a'.repeat(64);
const config = {
  S3_NORMAL_ENDPOINT: 'https://storage.example.org',
  S3_NORMAL_BUCKET: 'example-movies',
  S3_NORMAL_PUBLIC_BASE_URL: 'https://media.example.org/movies',
  S3_NORMAL_ACCESS_KEY: 'test', S3_NORMAL_SECRET_KEY: 'test',
};
const expected = 'https://media.example.org/movies/' + movieFormat.cacheNamespace + '/' + key + movieFormat.extension;

test('storage requires explicit storage and playback locations', () => {
  for (const name of ['S3_NORMAL_ENDPOINT', 'S3_NORMAL_BUCKET', 'S3_NORMAL_PUBLIC_BASE_URL']) {
    for (const value of [undefined, '', ' ']) {
      assert.throws(() => storage({ ...config, [name]: value }), new RegExp(name));
    }
  }
});

function fixture(t, bytes, send) {
  t.mock.method(S3Client.prototype, 'send', async command => {
    assert.equal(command.input.Bucket, 'example-movies');
    assert.equal(command.input.Key, movieFormat.cacheNamespace + '/' + key + movieFormat.extension);
    return send(command);
  });
  const dir = mkdtempSync(join(tmpdir(), 'qr-upload-'));
  const file = join(dir, 'movie.part');
  writeFileSync(file, '');
  truncateSync(file, bytes);
  const store = storage(config);
  t.after(() => {
    store.close();
    rmSync(dir, { recursive: true, force: true });
  });
  const signal = AbortSignal.timeout(10000);
  return { sendFile: () => store.upload({ file, key, bytes, seconds: 100, signal }), find: () => store.find(key, signal) };
}

test('long uploads split into ordered parts, preserving duration and the no-overwrite condition', async t => {
  const bytes = 16 * MiB + 1024;
  const lengths = [];
  let complete = false;
  const { sendFile } = fixture(t, bytes, command => {
    const p = command.input;
    if (command instanceof CreateMultipartUploadCommand) {
      assert.equal(p.Metadata.seconds, '100');
      assert.equal(p.ContentType, movieFormat.contentType);
      return { UploadId: 'test' };
    }
    if (command instanceof UploadPartCommand) {
      lengths[p.PartNumber - 1] = p.Body.length;
      return { ETag: 'part' + p.PartNumber };
    }
    if (command instanceof CompleteMultipartUploadCommand) {
      assert.equal(p.IfNoneMatch, '*');
      assert.deepEqual(p.MultipartUpload.Parts.map(part => part.ETag), ['part1','part2']);
      complete = true;
      return {};
    }
    assert(command instanceof HeadObjectCommand && complete);
    return { ContentType: movieFormat.contentType, ContentLength: bytes, Metadata: { seconds: '100' } };
  });
  const result = await sendFile();
  assert.deepEqual(lengths, [16 * MiB, 1024]);
  assert.deepEqual(result, { movieUrl: expected, bytes, seconds: 100, reused: false });
});

test('a failed part aborts an unfinished S3 upload', async t => {
  let aborted = false;
  const { sendFile } = fixture(t, 17 * MiB, command => {
    if (command instanceof CreateMultipartUploadCommand) return { UploadId: 'unfinished' };
    if (command instanceof UploadPartCommand) throw new Error('upload failed');
    assert(command instanceof AbortMultipartUploadCommand);
    assert.equal(command.input.UploadId, 'unfinished');
    aborted = true;
    return {};
  });
  await assert.rejects(sendFile(), /upload failed/);
  assert(aborted);
});

test('a concurrent upload wins and unexpected objects are not replaced', async t => {
  let valid = true;
  const { sendFile, find } = fixture(t, 512, command => {
    if (command instanceof PutObjectCommand) {
      assert.equal(command.input.IfNoneMatch, '*');
      throw Object.assign(new Error('precondition'), { $metadata: { httpStatusCode: 412 } });
    }
    assert(command instanceof HeadObjectCommand);
    return { ContentType: movieFormat.contentType, ContentLength: 1234, Metadata: valid ? { seconds:'27' } : {} };
  });
  assert.deepEqual(await sendFile(), { movieUrl: expected, bytes: 1234, seconds: 27, reused: true });
  valid = false;
  await assert.rejects(find(), /Unexpected object/);
});
