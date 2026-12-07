// Serves the parts of capnproto.org that are not static assets. The asset layer
// (see wrangler.jsonc) answers every request that matches a file in dist/, and
// applies dist/_redirects; only the remaining requests reach this script.

import { WorkerEntrypoint } from 'cloudflare:workers';

// Release files live at the site root, e.g. /capnproto-c++-1.5.0.tar.gz. Only
// names of this shape are looked up, so other bucket keys are never exposed.
const RELEASE_FILE = /^capnproto-[A-Za-z0-9.+_-]+\.(tar\.gz|zip)$/;

const CONTENT_TYPES: Record<string, string> = { 'tar.gz': 'application/gzip', zip: 'application/zip' };

// The name of the release file that a URL asks for, if it asks for one.
function releaseFile(url: URL): string | null {
  let name: string;
  try {
    name = decodeURIComponent(url.pathname).slice(1);
  } catch {
    return null;
  }
  return RELEASE_FILE.test(name) ? name : null;
}

// Reads release files from R2. wrangler.jsonc turns on Cloudflare's cache for this entrypoint
// only, so a file is read from R2 once and then served from cache. It is a separate entrypoint
// because the cache makes every request to a cached entrypoint billable, including requests
// for static assets, which are otherwise free and gain nothing from it.
//
// Whatever this returns may be cached and served to anyone, so it must not depend on the
// request's headers: it ignores preconditions, and always returns the whole file. The cache
// answers Range requests from its copy, as long as the response has Accept-Ranges: bytes.
export class ReleaseFiles extends WorkerEntrypoint<Env> {
  async fetch(request: Request): Promise<Response> {
    const name = releaseFile(new URL(request.url));
    const bucket = this.env.RELEASES;
    const object = name === null ? null : await (request.method === 'HEAD' ? bucket.head(name) : bucket.get(name));
    if (!name || !object) {
      // Not cached, so that a file requested just before it is published does not stay missing.
      return new Response(null, { status: 404, headers: { 'Cache-Control': 'no-store' } });
    }

    const headers = new Headers();
    object.writeHttpMetadata(headers);
    if (!headers.has('Content-Type')) headers.set('Content-Type', CONTENT_TYPES[RELEASE_FILE.exec(name)![1]]);
    headers.set('ETag', object.httpEtag);
    headers.set('Last-Modified', object.uploaded.toUTCString());
    headers.set('Cache-Control', 'public, max-age=31536000, immutable');
    headers.set('Content-Length', String(object.size));
    // The cache only answers Range requests for responses that advertise byte ranges.
    headers.set('Accept-Ranges', 'bytes');

    return new Response('body' in object ? (object as R2ObjectBody).body : null, { headers });
  }
}

export default {
  async fetch(request, env, ctx): Promise<Response> {
    if (request.method !== 'GET' && request.method !== 'HEAD') {
      return new Response('Method Not Allowed', { status: 405, headers: { Allow: 'GET, HEAD' } });
    }

    const url = new URL(request.url);
    const name = releaseFile(url);
    if (name !== null) {
      // The call goes through the cache. The key leaves out the query string and any percent
      // encoding, so that neither gives the same file a second entry.
      const response = await ctx.exports.ReleaseFiles.fetch(request, { cf: { cacheKey: '/' + name } });
      return response.status === 404 ? notFound(request, env) : response;
    }

    // Go resolves import paths like capnproto.org/go/capnp/v3 by fetching
    // them with ?go-get=1. They all share the meta tags on /go/capnp/.
    if (url.pathname.startsWith('/go/capnp/')) {
      return Response.redirect(new URL('/go/capnp/', url).href, 301);
    }

    return notFound(request, env);
  },
} satisfies ExportedHandler<Env>;

async function notFound(request: Request, env: Env) {
  // dist/404.html is served at /404 (a request for /404.html would redirect).
  const page = await env.ASSETS.fetch(new URL('/404', request.url));
  return new Response(request.method === 'HEAD' ? null : page.body, {
    status: 404,
    headers: { 'Content-Type': page.headers.get('Content-Type') ?? 'text/html; charset=utf-8' },
  });
}
