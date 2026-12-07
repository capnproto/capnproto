import { env, exports } from 'cloudflare:workers';
import { beforeAll, describe, expect, it } from 'vitest';

const ORIGIN = 'https://capnproto.org';
const TARBALL = 'capnproto-c++-1.5.0.tar.gz';
const CONTENT = '0123456789abcdefghij';

function get(path: string, init?: RequestInit) {
  return exports.default.fetch(new Request(ORIGIN + path, { redirect: 'manual', ...init }));
}

// Response.text() warns about non-text content types.
async function text(res: Response) {
  return new TextDecoder().decode(await res.arrayBuffer());
}

beforeAll(async () => {
  await env.RELEASES.put(TARBALL, CONTENT, { httpMetadata: { contentType: 'application/x-test' } });
  await env.RELEASES.put('capnproto-c++-win32-1.5.0.zip', 'zip');
  await env.RELEASES.put('capnproto-c++-1.5.0.tar.gz.bak', 'secret');
  await env.RELEASES.put('private/capnproto-c++-1.5.0.tar.gz', 'secret');
});

describe('release files', () => {
  it('serves an object with its metadata', async () => {
    const res = await get('/' + TARBALL);
    expect(res.status).toBe(200);
    expect(await text(res)).toBe(CONTENT);
    expect(res.headers.get('Content-Type')).toBe('application/x-test');
    expect(res.headers.get('Content-Length')).toBe(String(CONTENT.length));
    expect(res.headers.get('Cache-Control')).toBe('public, max-age=31536000, immutable');
    expect(res.headers.get('Accept-Ranges')).toBe('bytes');
    expect(res.headers.get('ETag')).toMatch(/^"[0-9a-f]+"$/);
    expect(res.headers.get('Last-Modified')).toMatch(/ GMT$/);
  });

  it('falls back to a content type by extension', async () => {
    const res = await get('/capnproto-c++-win32-1.5.0.zip');
    expect(res.status).toBe(200);
    expect(res.headers.get('Content-Type')).toBe('application/zip');
    expect(await text(res)).toBe('zip');
  });

  it('decodes a percent-encoded +', async () => {
    const res = await get('/capnproto-c%2B%2B-1.5.0.tar.gz');
    expect(res.status).toBe(200);
    expect(await text(res)).toBe(CONTENT);
  });

  it('returns 404 for a missing release file', async () => {
    const res = await get('/capnproto-c++-9.9.9.tar.gz');
    expect(res.status).toBe(404);
    expect(await text(res)).toContain('Test 404 page');
  });

  it('does not serve keys that are not release files', async () => {
    for (const path of [
      '/capnproto-c++-1.5.0.tar.gz.bak',
      '/private/capnproto-c++-1.5.0.tar.gz',
      '/private%2Fcapnproto-c++-1.5.0.tar.gz',
    ]) {
      const res = await get(path);
      expect(res.status, path).toBe(404);
      expect(await text(res), path).toContain('Test 404 page');
    }
  });

  it('answers HEAD without a body', async () => {
    const res = await get('/' + TARBALL, { method: 'HEAD' });
    expect(res.status).toBe(200);
    expect(res.headers.get('Content-Length')).toBe(String(CONTENT.length));
    expect(await text(res)).toBe('');
  });

  // The cache may serve what the Worker returns to anyone, so the answer must not depend on
  // the request's headers. The cache answers Range requests itself.
  it.each([
    ['Range', 'bytes=5-9'],
    ['If-Match', '"other"'],
    ['If-None-Match', '*'],
    ['If-Modified-Since', 'Fri, 01 Jan 2100 00:00:00 GMT'],
  ])('ignores %s', async (name, value) => {
    const res = await get('/' + TARBALL, { headers: { [name]: value } });
    expect(res.status).toBe(200);
    expect(await text(res)).toBe(CONTENT);
  });

  it('serves the same file whatever the query string or encoding', async () => {
    for (const path of ['/' + TARBALL + '?x=1', '/capnproto-c%2B%2B-1.5.0.tar.gz?y']) {
      const res = await get(path);
      expect(res.status, path).toBe(200);
      expect(await text(res), path).toBe(CONTENT);
    }
  });

  // What the cached entrypoint returns decides what the cache keeps.
  it('lets the cache keep files, but not a 404', async () => {
    const found = await exports.ReleaseFiles.fetch(new Request(ORIGIN + '/' + TARBALL));
    expect(found.status).toBe(200);
    expect(found.headers.get('Cache-Control')).toBe('public, max-age=31536000, immutable');
    await found.arrayBuffer();

    const missing = await exports.ReleaseFiles.fetch(new Request(ORIGIN + '/capnproto-c++-9.9.9.tar.gz'));
    expect(missing.status).toBe(404);
    expect(missing.headers.get('Cache-Control')).toBe('no-store');
  });
});

describe('other routes', () => {
  it.each(['/go/capnp/v3?go-get=1', '/go/capnp/v3/schemas', '/go/capnp/x'])(
    'redirects %s to /go/capnp/',
    async (path) => {
      const res = await get(path);
      expect(res.status).toBe(301);
      expect(res.headers.get('Location')).toBe(ORIGIN + '/go/capnp/');
    },
  );

  it('serves the 404 page for unknown paths', async () => {
    for (const path of ['/nonexistent', '/capnproto-c++-1.5.0.tar.gz/x', '/%E0%A4%A']) {
      const res = await get(path);
      expect(res.status, path).toBe(404);
      expect(res.headers.get('Content-Type'), path).toMatch(/^text\/html/);
      expect(await text(res), path).toContain('Test 404 page');
    }
  });

  it('rejects other methods', async () => {
    for (const method of ['POST', 'PUT', 'DELETE']) {
      const res = await get('/' + TARBALL, { method });
      expect(res.status, method).toBe(405);
      expect(res.headers.get('Allow')).toBe('GET, HEAD');
    }
  });
});
