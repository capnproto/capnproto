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
  // Ranges are not handled here. The cache in front of the Worker (see wrangler.jsonc) asks for
  // the whole file, without the Range header, and answers Range requests from its copy.
  const object = await env.RELEASES.get(key, { onlyIf: request.headers });
  if (!object) return notFound(request, env);

  const headers = new Headers();
  object.writeHttpMetadata(headers);
  if (!headers.has('Content-Type')) headers.set('Content-Type', fallbackType);
  headers.set('ETag', object.httpEtag);
  headers.set('Last-Modified', object.uploaded.toUTCString());
  headers.set('Cache-Control', 'public, max-age=31536000, immutable');

  if (!('body' in object)) {
    // A precondition failed. R2 does not say which one.
    const status = request.headers.has('If-Match') || request.headers.has('If-Unmodified-Since') ? 412 : 304;
    return new Response(null, { status, headers });
  }

  const { body, size } = object as R2ObjectBody;
  headers.set('Content-Length', String(size));
  if (request.method === 'HEAD') {
    await body.cancel();
    return new Response(null, { headers });
  }
  return new Response(body, { headers });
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
