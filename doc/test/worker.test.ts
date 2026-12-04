import { env, exports } from 'cloudflare:workers';
import { beforeAll, describe, expect, it } from 'vitest';
import worker from '../worker/index';

const ORIGIN = 'https://capnproto.org';
const TARBALL = 'capnproto-c++-1.5.0.tar.gz';
const CONTENT = '0123456789abcdefghij';

function get(path: string, init?: RequestInit) {
  return exports.default.fetch(new Request(ORIGIN + path, { redirect: 'manual', ...init }));
}

function rangeRequest(range = 'bytes=50-60') {
  return new Request<unknown, IncomingRequestCfProperties>(ORIGIN + '/' + TARBALL, { headers: { Range: range } });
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
    expect(res.headers.get('Accept-Ranges')).toBe('bytes');
    expect(res.headers.get('Cache-Control')).toBe('public, max-age=31536000, immutable');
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
    expect(res.headers.get('Cache-Control')).toBe('no-store');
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

  it.each([
    ['bytes=5-9', '56789', 'bytes 5-9/20'],
    ['bytes=15-', 'fghij', 'bytes 15-19/20'],
    ['bytes=-3', 'hij', 'bytes 17-19/20'],
    ['bytes=10-99', 'abcdefghij', 'bytes 10-19/20'],
  ])('serves Range: %s', async (range, body, contentRange) => {
    const res = await get('/' + TARBALL, { headers: { Range: range } });
    expect(res.status).toBe(206);
    expect(res.headers.get('Content-Range')).toBe(contentRange);
    expect(res.headers.get('Content-Length')).toBe(String(body.length));
    expect(await text(res)).toBe(body);
  });

  it('answers HEAD with a Range', async () => {
    const res = await get('/' + TARBALL, { method: 'HEAD', headers: { Range: 'bytes=0-3' } });
    expect(res.status).toBe(206);
    expect(res.headers.get('Content-Range')).toBe('bytes 0-3/20');
    expect(res.headers.get('Content-Length')).toBe('4');
    expect(await text(res)).toBe('');
  });

  // The local R2 simulation ignores a Range past the end of the object, so
  // these call the Worker directly with a stand-in for each way R2 might
  // answer one.
  it.each([
    ['R2 throws', () => Promise.reject(new Error('InvalidRange'))],
    [
      'R2 echoes the range',
      async () => {
        const o = (await env.RELEASES.get(TARBALL))!;
        const { size, httpEtag, uploaded, body } = o;
        return { size, httpEtag, uploaded, body, range: { offset: 50 }, writeHttpMetadata: () => {} };
      },
    ],
  ])('rejects an unsatisfiable Range when %s', async (_, r2get) => {
    const head = (key: string) => env.RELEASES.head(key);
    const stubEnv = { ...env, RELEASES: { get: r2get, head } as unknown as R2Bucket };
    const res = await worker.fetch(rangeRequest(), stubEnv);
    expect(res.status).toBe(416);
    expect(res.headers.get('Content-Range')).toBe('bytes */20');
  });

  it('does not report an R2 failure as an unsatisfiable Range', async () => {
    const down = () => Promise.reject(new Error('R2 is down'));
    const head = (key: string) => env.RELEASES.head(key);
    // The whole of R2 fails, or only the read does, for a range that the object can satisfy.
    for (const [bucket, range] of [
      [{ get: down, head: down }, 'bytes=50-60'],
      [{ get: down, head }, 'bytes=0-3'],
      [{ get: down, head }, 'bytes=19-'],
    ] as const) {
      const stubEnv = { ...env, RELEASES: bucket as unknown as R2Bucket };
      await expect(worker.fetch(rangeRequest(range), stubEnv)).rejects.toThrow('R2 is down');
    }
  });

  it('answers conditional requests', async () => {
    const first = await get('/' + TARBALL);
    await first.arrayBuffer();
    const etag = first.headers.get('ETag')!;
    const lastModified = first.headers.get('Last-Modified')!;

    const byEtag = await get('/' + TARBALL, { headers: { 'If-None-Match': etag } });
    expect(byEtag.status).toBe(304);
    expect(byEtag.headers.get('ETag')).toBe(etag);
    expect(await text(byEtag)).toBe('');

    const byDate = await get('/' + TARBALL, { headers: { 'If-Modified-Since': lastModified } });
    expect(byDate.status).toBe(304);

    const changed = await get('/' + TARBALL, { headers: { 'If-None-Match': '"other"' } });
    expect(changed.status).toBe(200);
    expect(await text(changed)).toBe(CONTENT);

    const failed = await get('/' + TARBALL, { headers: { 'If-Match': '"other"' } });
    expect(failed.status).toBe(412);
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
