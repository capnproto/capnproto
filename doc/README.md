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
