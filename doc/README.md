# Cap'n Proto Documentation

This directory contains the source code for the Cap'n Proto web site,
https://capnproto.org. It is built with [Astro](https://astro.build) as a static site.

## Setup

Install Node.js 22.23.4 or newer, then install the dependencies:

    npm install

## Editing

Start a local server that rebuilds as you edit:

    npm run dev

The content is Markdown:

* `src/content/pages/`: the top-level pages, e.g. `language.md` is served at `/language`.
* `src/content/news/`: news posts. The file name gives the date and URL, e.g.
  `2023-07-28-capnproto-1.0.md` is served at `/news/2023-07-28-capnproto-1.0`.
* `src/pages/slides-2017.05.18/index.md`: a slide deck. Each `<section>` is one slide.

Link between pages without `.html`, e.g. `[RPC](rpc#introduction)` or `/rpc`.

Templates live in `src/layouts/` and `src/components/`. Stylesheets, scripts and
images in `public/` are copied to the site unchanged.

Fenced code blocks are highlighted at build time by [Shiki](https://shiki.style). Use
`capnp`, `cpp` or `python` as the language. The Cap'n Proto grammar and the colour
theme are in `src/highlight/`.

The install page refers to the release version as `0.0.0`. The build replaces it
with the contents of `RELEASE_VERSION` at the root of the repository.

## Building

    npm run build

This writes the site to `dist/`. To serve the result locally:

    npm run preview

The build also writes `dist/_redirects`, which permanently redirects the old
`.html` URLs of every page to the new extensionless ones.

## Hosting

The site is served by a Cloudflare Worker named `capnproto-org`, configured in
`wrangler.jsonc`. Requests that match a file in `dist/` are answered by Workers
static assets, which also applies `dist/_redirects` and redirects `/news` to `/news/`.
Everything else goes to the script in `worker/index.ts`, which:

* serves release files such as `/capnproto-c++-1.5.0.tar.gz` from the R2 bucket
  `capnproto-releases`, where the object key is the file name;
* redirects `/go/capnp/<anything>` to `/go/capnp/`, which holds the `go-import`
  meta tags for `capnproto.org/go/capnp/...`;
* answers anything else with `404.html` and status 404.

To build the site and serve it with the Worker at http://localhost:8787:

    npm run preview:worker

This runs entirely locally, with a simulated, initially empty R2 bucket stored in
`.wrangler/state`. To put a file in it, run e.g.:

    npx wrangler r2 object put capnproto-releases/capnproto-c++-1.5.0.tar.gz --local \
        --file capnproto-c++-1.5.0.tar.gz --content-type application/gzip

The Worker's tests run in the Workers runtime, also locally, and do not need a
build. To run them, and to type-check the Worker:

    npm test
    npm run typecheck

### Deploying

Deploying needs a Cloudflare account with access to the Worker and bucket, via
`npx wrangler login` or a `CLOUDFLARE_API_TOKEN`. To build and deploy:

    npm run deploy

Until `capnproto.org` is switched over to the Worker, `wrangler.jsonc` has no route,
so this deploys only to the Worker's workers.dev URL.

### Migrating the release files

The release files used to live in the root of the old web server.
`tools/migrate-release-files.sh` copies them to R2, once. Given a file `LIST` that
names them, one per line:

    npx wrangler r2 bucket create capnproto-releases
    tools/migrate-release-files.sh upload LIST DIR
    npm run deploy
    tools/migrate-release-files.sh verify LIST DIR https://capnproto-org.<account>.workers.dev

`upload` downloads each file from https://capnproto.org into `DIR`, records its
SHA-256 in `DIR/SHA256SUMS`, and uploads it to the bucket. `verify` downloads each
file again through the Worker and fails if any differs.

To try this without an account, run `npm run preview:worker` in one terminal and,
in another, give `upload` the `--local` flag and `verify` the local URL:

    tools/migrate-release-files.sh upload --local LIST DIR
    tools/migrate-release-files.sh verify LIST DIR http://localhost:8787
