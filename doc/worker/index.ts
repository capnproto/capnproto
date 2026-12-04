// Serves the parts of capnproto.org that are not static assets. The asset layer
// (see wrangler.jsonc) answers every request that matches a file in dist/, and
// applies dist/_redirects; only the remaining requests reach this script.

// Release files live at the site root, e.g. /capnproto-c++-1.5.0.tar.gz. Only
// names of this shape are looked up, so other bucket keys are never exposed.
const RELEASE_FILE = /^capnproto-[A-Za-z0-9.+_-]+\.(tar\.gz|zip)$/;

const CONTENT_TYPES: Record<string, string> = { 'tar.gz': 'application/gzip', zip: 'application/zip' };

export default {
  async fetch(request, env): Promise<Response> {
    if (request.method !== 'GET' && request.method !== 'HEAD') {
      return new Response('Method Not Allowed', { status: 405, headers: { Allow: 'GET, HEAD' } });
    }

    const url = new URL(request.url);
    let path: string;
    try {
      path = decodeURIComponent(url.pathname);
    } catch {
      return notFound(request, env);
    }

    const match = RELEASE_FILE.exec(path.slice(1));
    if (match) return serveRelease(request, env, path.slice(1), CONTENT_TYPES[match[1]]);

    // Go resolves import paths like capnproto.org/go/capnp/v3 by fetching
    // them with ?go-get=1. They all share the meta tags on /go/capnp/.
    if (path.startsWith('/go/capnp/')) {
      return Response.redirect(new URL('/go/capnp/', url).href, 301);
    }

    return notFound(request, env);
  },
} satisfies ExportedHandler<Env>;

async function serveRelease(request: Request, env: Env, key: string, fallbackType: string) {
  let object: R2Object | null;
  try {
    object = await env.RELEASES.get(key, { onlyIf: request.headers, range: request.headers });
  } catch (e) {
    // R2 rejects ranges it cannot satisfy, and multiple ranges. Anything else is R2's own
    // failure: head() failing too, or a range that starts inside the object.
    const range = request.headers.get('Range');
    if (range === null) throw e;
    const head = await env.RELEASES.head(key);
    if (!head) return notFound(request, env);
    const start = /^bytes=(\d+)-\d*$/.exec(range.trim());
    if (start && Number(start[1]) < head.size) throw e;
    return new Response('Range Not Satisfiable', { status: 416, headers: { 'Content-Range': `bytes */${head.size}` } });
  }
  if (!object) return notFound(request, env);

  const headers = new Headers();
  object.writeHttpMetadata(headers);
  if (!headers.has('Content-Type')) headers.set('Content-Type', fallbackType);
  headers.set('ETag', object.httpEtag);
  headers.set('Last-Modified', object.uploaded.toUTCString());
  headers.set('Accept-Ranges', 'bytes');
  headers.set('Cache-Control', 'public, max-age=31536000, immutable');

  if (!('body' in object)) {
    // A precondition failed. R2 does not say which one.
    const status = request.headers.has('If-Match') || request.headers.has('If-Unmodified-Since') ? 412 : 304;
    return new Response(null, { status, headers });
  }

  const { body, size } = object as R2ObjectBody;
  let status = 200;
  let length = size;
  if (request.headers.has('Range') && object.range) {
    // object.range echoes the request, which may run past the end of the file.
    const r = object.range as { offset?: number; length?: number; suffix?: number };
    const offset = r.suffix !== undefined ? Math.max(size - r.suffix, 0) : (r.offset ?? 0);
    length = Math.min(r.length ?? Infinity, size - offset);
    if (length <= 0) {
      await body.cancel();
      return new Response('Range Not Satisfiable', { status: 416, headers: { 'Content-Range': `bytes */${size}` } });
    }
    status = 206;
    headers.set('Content-Range', `bytes ${offset}-${offset + length - 1}/${size}`);
  }
  headers.set('Content-Length', String(length));

  if (request.method === 'HEAD') {
    await body.cancel();
    return new Response(null, { status, headers });
  }
  return new Response(body, { status, headers });
}

async function notFound(request: Request, env: Env) {
  // dist/404.html is served at /404 (a request for /404.html would redirect).
  const page = await env.ASSETS.fetch(new URL('/404', request.url));
  return new Response(request.method === 'HEAD' ? null : page.body, {
    status: 404,
    headers: {
      'Content-Type': page.headers.get('Content-Type') ?? 'text/html; charset=utf-8',
      // Without this, the cache in front of the Worker would keep a 404 for a few minutes, and
      // go on serving it for a release file or a page that has since been published.
      'Cache-Control': 'no-store',
    },
  });
}
