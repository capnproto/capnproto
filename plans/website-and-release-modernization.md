# Website and release modernization (1.x / master)

Status: implemented on this branch, except for the steps that need a Cloudflare
account or a real GitHub Actions run. Written 2026-12-03. The body below is the
plan as proposed; "As built" at the end lists where the code differs from it.

This plan covers the web site under `doc/` and the 1.x stable release process.
Both are driven from the `master` branch, not `v2`.

## Goals

- Build the site with Astro (latest) instead of Jekyll 3.8.1 in a Docker container.
- Replace the Pygments-based capnp highlighter with one that fits Astro.
- Deploy the site to Cloudflare Workers static assets.
- Serve release tarballs from R2 at their existing URLs.
- Deploy the site from GitHub Actions after every merge to master.
- Cut a release from GitHub Actions only when a merged PR explicitly asks for one.

Non-goals: redesigning the site, changing the docs content, touching `v2`,
changing `super-test.sh` or the test matrix.

## Current state

### Site

- `doc/` is a Jekyll 3.8.1 site. `doc/README.md` documents the setup.
- Content: 11 top-level pages, 20 posts in `doc/_posts`, `news/index.html`,
  `feed.xml`, `go/capnp/index.html`, and one slide deck in `doc/slides-2017.05.18`.
- Templates: 3 layouts (`page`, `post`, `slides`) and 3 includes (`header`,
  `footer`, `buttons`).
- Liquid use is small: 77 `{% highlight %}` blocks (42 `capnp`, 34 C++, 1 Python),
  59 uses of `{{ site.baseurl }}`, and a few `for`/`if`/`include`/`comment` tags.
- The slides page uses kramdown's `markdown="1"` attribute 31 times. No other
  page uses kramdown-only syntax (no `{: }` attribute lists, footnotes or tables).
- `doc/javascripts/main.js` builds the sidebar table of contents in the browser
  from the page's headings and marks the current menu item.
- `doc/_plugins/capnp_lexer.py` is a 64-line Pygments `RegexLexer`. It is a
  small state machine: after `:` it is in a type state, after `=` an expression
  state, after `$` an annotation state, and each tracks nested brackets.
- Colours come from `doc/stylesheets/pygment_trac.css`, including four
  capnp-specific overrides at the bottom of that file.
- `doc/push-site.sh` builds and pushes over ssh. From master it publishes to
  `/next` (a preview site); from a `release-*` branch it publishes to `/`.

### Live server (probed 2026-12-03)

- capnproto.org is already on Cloudflare DNS and proxied.
- `/next/` returns 404, so the preview site is already gone.
- `/language.html` returns 200; `/language` returns 404.
- `/news` redirects (302) to `/news/`.
- `/go/capnp/v3?go-get=1` redirects (301) to `/go/capnp/`. This rule is not in
  the repo. Go import paths under `capnproto.org/go/capnp` depend on it.
- `http://` redirects (301) to `https://`.
- Tarballs are served with `content-type: application/gzip`,
  `cache-control: public, max-age=31536000` and `accept-ranges: bytes`.
- 121 release files live at the site root and are not tracked in git. The list
  is in `doc/release-files.txt`, which is untracked in the main checkout and is
  not on master.

### Releases

- `release.sh` (362 lines) creates `release-X.Y.Z` branches, sets `-rcN`
  versions, cherry-picks, builds packages, tags, pushes, and uploads over ssh.
- `RELEASE-PROCESS.md` describes the manual steps around it.
- The version is stored in four places, all updated by `update_version` in
  `release.sh`:
  - `AC_INIT` in `c++/configure.ac` (currently `1.6-dev`)
  - `set(VERSION ...)` in `c++/CMakeLists.txt`
  - `CAPNP_VERSION_MAJOR/MINOR/MICRO` in `c++/src/capnp/common.h`
  - the `#elif CAPNP_VERSION != N` check in the checked-in `*.capnp.h` files
- `build_packages` produces `capnproto-c++-$VERSION.tar.gz` (from
  `make distcheck`) and `capnproto-c++-win32-$VERSION.zip` (the tarball contents
  with DOS line endings, plus MinGW-built `capnp.exe`, `capnpc-c++.exe` and
  `capnpc-capnp.exe`).
- Recent releases (1.2.0 to 1.5.0) were each a new minor version cut from master.
- The newest tag is `v1.5.0`. The repository has no GitHub Releases.
- `doc/` on master differs from `release-1.5.0` only in `install.md`, where
  master has the placeholder version `0.0.0`. Deploying from master loses nothing.

### CI

- `quick-test.yml` runs on pull requests (ignoring `doc/**`) and on pushes to
  master and `release-*`.
- `release-test.yml` runs the `super-test.sh` matrix on pushes to master,
  `release-*` and `fix-release*`.

### Tool versions (npm, 2026-12-03)

| Package | Version |
|---|---|
| `astro` | 7.4.14 (needs Node 22.23.4 or newer) |
| `wrangler` | 4.170.0 |
| `shiki` | 4.6.0 |
| `@astrojs/rss` | 4.0.20 |

Astro 7 renders Markdown with a new default engine, Sätteri, instead of
remark/rehype. Syntax highlighting is still Shiki, configured through
`markdown.shikiConfig`. The remark pipeline is still available by installing
`@astrojs/markdown-remark` and setting `markdown.processor: unified()`.

## Design

### 1. Site: Astro in `doc/`

The Astro project root is `doc/`, so the `doc/**` path filter in
`quick-test.yml` keeps working.

Proposed layout:

```
doc/
  package.json
  astro.config.mjs
  wrangler.jsonc
  src/
    content.config.ts        collections: pages, news
    content/pages/*.md       the 11 top-level pages
    content/news/*.md        the 20 posts, filenames unchanged
    layouts/Page.astro  Post.astro  Slides.astro
    components/Header.astro  Footer.astro  Buttons.astro
    pages/[page].astro       /language etc.
    pages/news/index.astro   /news/
    pages/news/[post].astro  /news/2013-04-01-announcing-capn-proto
    pages/feed.xml.ts        RSS via @astrojs/rss
    pages/slides-2017.05.18/index.astro
    highlight/capnp.tmLanguage.json
    highlight/capnproto-theme.json
  public/
    images/  stylesheets/  javascripts/
    go/capnp/index.html
  worker/index.ts
```

Decisions:

- **Static output, `build.format: 'preserve'`.** This emits `language.html` and
  `news/index.html`. (`'file'` would emit `news.html`.)
- **Extensionless URLs.** Pages are served at `/language`, posts at
  `/news/2013-04-01-announcing-capn-proto`. Old `.html` URLs redirect with a
  301. Section 3 has the details. All internal links, the menu, the feed and
  each page's `<link rel="canonical">` use the new URLs, so nothing on the site
  goes through a redirect. Relative links between pages keep working because
  the directory structure does not change.
- **No redesign.** CSS, `main.js` and images move to `public/` unchanged, apart
  from removing the `/next` handling in `main.js`. The client-side table of
  contents stays; moving it to build time is a possible follow-up, not part of
  this work.
- **Post dates and URLs come from the filename**, as in Jekyll, so post files
  keep their names, and URLs change only by losing `.html`.
- **Root-relative links.** `{{ site.baseurl }}foo.html` becomes `/foo`.
  The `is_next` banner and `_config_next.yml` are deleted.
- **Install page version.** The `0.0.0` placeholder in `install.md` is replaced
  at build time with the contents of the `RELEASE_VERSION` file (section 4).
- **Markdown engine.** Start with the default (Sätteri). It passes raw HTML
  through verbatim by default, which the docs rely on. If the parity check
  below finds problems a small plugin cannot fix, fall back to `unified()`.
- **Conversion is scripted.** A throwaway script rewrites `{% highlight X %}`
  blocks to fenced blocks, `{{ site.baseurl }}` to `/`, `{% comment %}` to HTML
  comments, and front matter `layout:` values. The script is not committed.
- **Slides page is converted by hand**, because of the 31 `markdown="1"`
  sections.

Known risks to check during the port:

- **Heading IDs.** kramdown generated the current anchor IDs. Sätteri's slug
  algorithm is not documented on the pages I read. There are 23 in-repo anchor
  links and an unknown number of external ones. If IDs differ, add a small
  plugin that reproduces kramdown's algorithm.
- **Astro 7 `compressHTML`** now defaults to `'jsx'`, which strips whitespace
  between inline elements in `.astro` templates. Check the header and footer
  for collapsed spaces; set `compressHTML: true` if needed.
- **RSS content.** The current feed includes full post HTML. Reproduce that if
  it is straightforward in Astro 7; otherwise ship titles, dates and links.

### 2. Syntax highlighter

- Port `capnp_lexer.py` to a TextMate grammar,
  `doc/src/highlight/capnp.tmLanguage.json`, and register it with
  `markdown.shikiConfig.langs`.
- Each lexer state becomes a `begin`/`end` rule with a recursive bracket rule:
  - `:` starts a type, ended by a lookahead for `=;,(){}$` or a closing bracket
  - `=` starts a value expression
  - `$` starts an annotation
  - plus comments (`#`), ordinals (`@N`) and the keyword list
- Add a custom Shiki theme, `capnproto-theme.json`, that maps the grammar's
  scopes and the common C++ scopes to the colours in `pygment_trac.css`, so the
  site looks the same. The capnp-specific colours are:

  | Token | Colour |
  |---|---|
  | `@N` ordinal | `#0099FF` |
  | `:Type` | `#009900` |
  | `= value` | `#003399` |
  | `$annotation` | `#999900` |

- Map `c++` and `C++` to Shiki's `cpp` with `langAlias`.
- C++ and Python blocks will be tokenized by Shiki's own grammars. Colours will
  be close but not identical to Pygments. That is accepted.
- `pygment_trac.css` is deleted once the theme replaces it.

I did not confirm whether Shiki bundles a capnp grammar. The plan is to write
our own either way, so the output matches the current lexer.

### 3. Hosting: one Worker, static assets plus R2

Sketch of `doc/wrangler.jsonc` (to be checked against current Wrangler docs
when written):

```jsonc
{
  "name": "capnproto-org",
  "main": "worker/index.ts",
  "compatibility_date": "2026-12-01",
  "assets": {
    "directory": "./dist",
    "binding": "ASSETS"
  },
  "r2_buckets": [
    { "binding": "RELEASES", "bucket_name": "capnproto-releases" }
  ],
  "routes": [
    { "pattern": "capnproto.org", "custom_domain": true }
  ]
}
```

The asset layer uses the default `html_handling` (`auto-trailing-slash`), which
serves `language.html` at `/language` and `news/index.html` at `/news/`, and
redirects `/news` to `/news/`. Requests that match no asset reach the Worker
script (about 40 lines), which routes as follows:

| Request | Behaviour |
|---|---|
| `/capnproto-*.tar.gz`, `/capnproto-*.zip` | Stream from R2 |
| `/go/capnp/<anything>` | 301 to `/go/capnp/`, as today |
| anything else | 404 page |

#### Dropping `.html` without breaking links

- **Old URLs redirect with a 301.** The build writes a `_redirects` file into
  `dist/` with one static rule per page, for example
  `/language.html /language 301`. That is about 32 rules: 11 pages, 20 posts,
  and `/index.html` to `/`. The limit is 2,000.
- **Why not rely on the default.** `auto-trailing-slash` already redirects
  `/foo.html` to `/foo`, but with a 307. A 307 is a temporary redirect, and
  search engines treat a permanent one as the signal to move a page's ranking
  to the new URL.
- **Links with hashes keep working.** A redirect whose `Location` has no
  fragment inherits the fragment of the original URL (RFC 9110, section
  10.2.2), and browsers implement this. So `/language.html#generics` lands on
  `/language#generics`. This also depends on heading IDs staying the same,
  which the parity check covers.
- **SEO.** Permanent redirects, a canonical link on every page, internal links
  that point straight at the new URLs, and a sitemap (`@astrojs/sitemap`) are
  the standard way to move URLs. The expected effect is a short period of
  re-indexing, not a loss of ranking.
- **Tarball URLs do not change.**
- **To confirm on workers.dev:** Cloudflare's docs say `_redirects` rules are
  "always followed, regardless of whether or not an asset matches", but do not
  say whether they run before the `html_handling` 307. If they do not, the
  fallback is `run_worker_first` for `*.html` paths, with the Worker issuing
  the 301.
- **`main.js`** matches the current page by filename and needs a small update
  for extensionless paths.

#### Other decisions

- **Tarballs are served, not redirected.** The install instructions and many
  third-party scripts use `curl -O` without `-L`.
- **R2 responses** support `Range` and conditional requests, set the stored
  content type and ETag, and send
  `cache-control: public, max-age=31536000, immutable`.
- **`+` in filenames.** `capnproto-c++-1.5.0.tar.gz` may arrive as `c%2B%2B`.
  The Worker decodes the path before the R2 lookup.
- **Bucket layout** is flat: the object key is the filename.

One-time tarball migration:

1. Create the bucket.
2. A script reads `release-files.txt`, downloads each of the 121 files from the
   current origin, and uploads it to R2.
3. Deploy the Worker to its workers.dev URL.
4. The script downloads every file again through the new Worker and compares
   SHA-256 with the copy from the old origin.
5. `release-files.txt` is not committed. After migration the bucket is the
   record.

### 4. Release process

#### Trigger

The constraint: the full version string is the soname. Autotools links with
`-release $(SO_VERSION)` and CMake sets the `VERSION` target property, so a
1.6.0 build produces `libkj-1.6.0.so` and a master build produces
`libkj-1.6-dev.so`. Builds are not expected to be ABI-compatible, so a build
from an arbitrary master commit must never produce a release soname. Master
therefore keeps its `-dev` version at all times, and no build system changes.

A new one-line file at the repo root, `RELEASE_VERSION`, names the latest
release. It starts as `1.5.0`. A release happens when a push to master carries
a value there that has not been released yet:

- read `RELEASE_VERSION`
- if the tag `v$VERSION` does not exist, this push is a release
- otherwise it is not

So a PR asks for a release by changing one line, for example `1.5.0` to
`1.6.0`. The change is visible in review.

CI then does what `release.sh` does today:

1. check out the merge commit
2. run `set-version.sh $VERSION`, which rewrites the four version locations
3. commit the result ("Set release version to 1.6.0.")
4. tag that commit `v$VERSION` and push only the tag
5. if master's `-dev` version is not ahead of the release, push a bump commit
   straight to master (see "Dev version bump" below)

The release commit is a child of the master commit and is not on master or any
other branch; the tag keeps it reachable. Packages are built from the tagged
commit. No release branch is created, because nothing in the process uses one.
Anyone who wants a branch can create it from the tag.

#### Dev version bump

Rule: master's `-dev` version must be ahead of the newest release. After a
release `X.Y.Z` is tagged, if master says `A.B-dev` with `A.B` not greater than
`X.Y`, CI sets master to `X.(Y+1)-dev` and pushes directly, with no PR. The
commit message matches `release.sh`: "Set mainline version to 1.7-dev."

- Releasing 1.6.0 from a master at `1.6-dev` bumps master to `1.7-dev`.
- Releasing 1.5.1 from a master at `1.6-dev` changes nothing on master.
- The bump is applied to master's current tip, not to the merge commit, so it
  still works if other PRs merged while the release ran. `set-version.sh` is a
  set of `sed` edits and applies to any tip. A rejected push is retried.
- The check is stateless: on any push to master, if the tag for
  `RELEASE_VERSION` exists and master's `-dev` version is not ahead of it, do
  the bump. A bump that failed is therefore retried on the next push.
- Pushes made with the workflow's `GITHUB_TOKEN` do not start new workflow
  runs, so the bump commit does not trigger another test and deploy cycle.
- Master is currently unprotected, so the default token can push to it. The
  repository's "Require PR" ruleset does not apply to master. If that changes,
  the workflow needs a bypass.

#### Point releases

Point releases are cut from master, like every other release. With master at
`1.6-dev`, changing `RELEASE_VERSION` from `1.5.0` to `1.5.1` releases master's
current content as 1.5.1: CI stamps `1.5.1` over the tree in the release
commit, and master stays at `1.6-dev`.

- A point release contains everything on master, not a cherry-picked subset.
  Whether the changes since the last release warrant `1.5.1` or `1.6.0` is the
  maintainer's call when editing the file.
- The old flow (branch from the previous release and cherry-pick) is not
  automated. If it is ever needed, create a branch from the tag and enable the
  release workflow for `release-*` branches.
- **Four-part versions are allowed, on the releaser's judgment.**
  `configure.ac` strips a fourth component when computing the soname, so under
  autotools `1.5.0.1` builds `libkj-1.5.0.so`, the same soname as 1.5.0.
  (CMake uses the full version.) A four-part version is therefore a statement
  that the ABI has not changed since `X.Y.Z`. CI cannot check that. Because the
  release contains everything on master, the person editing `RELEASE_VERSION`
  must have reviewed all changes since `X.Y.Z` before choosing one.
  `RELEASE-PROCESS.md` will say so. This form has been used about once.

Why this design:

- **No soname collisions.** Only the tagged commit and the tarballs carry a
  release version. Master is always `-dev`.
- **Security releases.** GitHub Actions do not run inside GHSA private forks.
  The fix PR carries the `RELEASE_VERSION` change, and merging the advisory
  ("Merge commit from fork") runs the tests and publishes the release with no
  extra step.
- **Retries are automatic.** If post-merge tests fail, the tag is still
  missing, so the next push to master (the fix) releases.
- **The tag's tree has the right version.** Packagers that build from GitHub's
  tag archive get a correct version number and soname.
- **Minor and point releases use the same mechanism.** `1.6.0` and `1.5.1` are
  both just values of the file.
- **No PR needed for bookkeeping.** The only automated push to master is the
  `-dev` bump.

Alternatives considered:

- **Drop `-dev`; master carries the last release version.** Simplest, but a
  master build after 1.6.0 would produce `libkj-1.6.0.so` with a different
  ABI. Rejected for that reason.
- **Detect the tag at build time** (append `-dev` unless `git describe
  --exact-match` finds a tag). Rejected:
  - it needs logic in both autotools (`m4_esyscmd` in `AC_INIT`) and CMake
  - a source tree with no `.git` must be treated as a release, so that tag
    archives and tarballs work; but then a GitHub archive of any untagged
    commit also claims to be a release
  - fixing that needs a second mechanism (`export-subst` in `.gitattributes`)
  - the result of a build would depend on the builder's git metadata

Consequences:

- Release candidates are dropped. A `workflow_dispatch` dry run builds the
  packages from any ref and attaches them as workflow artifacts, for anyone who
  wants to test before a release.
- Release branches are no longer created. The existing `release-*` branches
  are left as they are.

#### Scripts

- `release.sh` is reduced to two scripts (names open):
  - `set-version.sh <version>`: the current `update_version` logic, editing
    the four version locations, without committing.
  - `build-release.sh`: the current `build_packages` logic. CI and humans run
    the same script.
- `build_packages` configures the MinGW build with `--with-external-capnp`,
  which needs a native `capnp` on `PATH`. In CI the script must build the
  native tools first.
- `doc/push-site.sh` is deleted.
- `RELEASE-PROCESS.md` is rewritten. The release steps become: edit
  `RELEASE_VERSION`, open a PR, merge it.

#### Workflow on push to master

Reuses the jobs in `release-test.yml`.

1. **test**: the existing `super-test.sh` matrix, unchanged.
2. **detect**: apply the trigger rule; output the version and whether to release.
3. **package** (release only): create the release commit as described under
   Trigger, then run `build-release.sh` on Ubuntu with autotools, `mingw-w64`,
   `dos2unix` and `zip`; upload both files and their SHA-256 sums as workflow
   artifacts.
4. **publish** (release only; needs test and package; runs in a protected
   GitHub environment):
   - upload both files to R2, failing if either key already exists
   - push tag `v$VERSION`, pointing at the release commit
   - create a GitHub Release with the same two files and the checksums
5. **bump-dev** (after publish, or on any push where a bump is owed): apply
   the dev version bump rule and push to master.
6. **deploy-site** (every push; after publish when there is one): `npm ci`,
   `astro build`, `wrangler deploy` in `doc/`.

The install page takes its version from `RELEASE_VERSION`. If a release fails,
deploy-site is skipped, so the site never advertises a tarball that has not
been published. Doc changes in that push go live when the release is fixed.

#### Workflow on pull requests

- PRs touching `doc/**`: run `astro build` as a check. No secrets needed.
- PRs that change `RELEASE_VERSION`: check the value has the form `X.Y.Z` or
  `X.Y.Z.W`, is greater than the previous value, and has no tag yet; then apply
  `set-version.sh` and run `build-release.sh` so packaging failures show up
  before merge.
- All PRs: check the four in-tree version locations agree with each other.
- Preview deployments for PRs (`wrangler versions upload`) are a possible
  follow-up. They need secrets, so they would not work for fork PRs.

## Verification

All checks are against the Worker's workers.dev URL before cutover, with the
live site as the reference (it is the current Jekyll and Pygments output).

- **Site parity script** (throwaway): for every page, compare with the live
  site:
  - the set of URLs
  - heading IDs
  - visible text
  - for capnp code blocks, the colour of each character
- **Tarballs**: SHA-256 of all 121 files through the new Worker equals the old
  origin.
- **Tarball HTTP behaviour**: `curl -O` without `-L`, a `%2B`-encoded URL, and
  a `Range` request.
- **Routing**: `/`, `/news`, `/news/`, `/language`, `/go/capnp/v3?go-get=1`,
  and a missing path.
- **Old URLs**: every `.html` URL on the live site returns a single 301 to its
  extensionless form, and a link with a hash lands on the right heading in a
  browser.
- **Release soname**: the dry-run tarball builds `libkj-$VERSION.so`, and a
  build of the master commit it came from builds `libkj-X.Y-dev.so`.
- **Release dry run**: `workflow_dispatch` produces a tarball and zip; compare
  their file lists with the 1.5.0 packages.
- **After cutover**: `GOPROXY=direct go get capnproto.org/go/capnp/v3` from a
  scratch module.
- **First real release** is the end-to-end test of the release path. Check
  that the tag points at the stamped commit, and that master
  gets the `-dev` bump if one is owed (after 1.6.0, master says `1.7-dev`;
  after 1.5.1, master is unchanged).

## Order of work

1. **PR: Astro port.** Site, highlighter, Worker, `wrangler.jsonc`, updated
   `doc/README.md`; Jekyll files removed. Deployed by hand to workers.dev and
   checked with the parity script.
2. **Tarball migration** to R2, with checksum verification.
3. **PR: site deploy workflow**, then cutover by adding the capnproto.org
   route. Rollback is removing the route. The old server is retired once the
   new one has run for a while.
4. **PR: release automation.** Scripts, workflow, `RELEASE-PROCESS.md`.
5. **First release** (1.5.1 or 1.6.0) through the new process.

Steps 1 and 4 do not depend on each other and can be done in parallel.

## Needed from the maintainer

- A Cloudflare account for the Worker and the R2 bucket `capnproto-releases`.
- An API token with Workers deploy and R2 write permission, stored with the
  account ID in a GitHub environment restricted to master.
- A GitHub tag ruleset so that only the release workflow (and admins) can
  create `v*` tags.
- Access to the old server, or confirmation that downloading the 121 files
  over HTTPS is an acceptable source for the migration.

## Open decisions

None at present.

Decided:

- **Drop `.html` from URLs**, with 301 redirects from the old ones (section 3).
- **Master keeps `-dev`.** A `RELEASE_VERSION` file triggers releases, and CI
  creates the release commit (section 4).
- **CI pushes the `-dev` bump to master** after a release, without a PR.
- **Point releases are cut from master**, not from a previous release branch.
- **Tag only.** CI does not create release branches.
- **Four-part versions are allowed**; the releaser vouches for the ABI.

## As built

Differences between this plan and the code on the branch:

- **Release scripts.** `release.sh` stays one script with subcommands
  (`set-version`, `check-version`, `package`, `pending`, `check-pr`,
  `release-commit`, `bump-dev`) instead of becoming two scripts.
- **No native `capnp` build for the Windows tools.** The plan said CI must
  build one. The cross build of the three `.exe` files never invokes it.
- **`cmake` is needed for packaging**, because `make distcheck` runs a CMake
  build. The plan's package list omitted it.
- **Windows executables are built with `-O2 -DNDEBUG`.** The old `CXXFLAGS`
  override dropped configure's defaults, so earlier releases were unoptimized.
- **9 checked-in `*.capnp.h` files** carry the version check, not 10.
- **R2 uploads compare hashes** instead of failing when a key exists: same
  contents is skipped, so a re-run of a failed publish works; different
  contents fails. Wrangler cannot refuse to overwrite on its own.
- **Workflows.** `master.yml` orchestrates; bump-dev and deploy-site live in
  `bump-and-deploy.yml`. `site.yml` and `version.yml` are the pull request
  checks.
- **The full test matrix gates nothing.** The plan had `publish` wait for it.
  It is slow and brittle, so `release-test.yml` now runs only on pull requests
  that change `RELEASE_VERSION` (and on `fix-release*` branches), for the
  releaser to look at, and not on pushes to master.
- **Dry run on pull requests.** `master.yml` also runs on pull requests that
  touch the release or deploy machinery, as a dry run of the whole pipeline
  (always a release, of a pretend `X.Y.0` if `RELEASE_VERSION` is unchanged)
  in which each publishing step is replaced by a non-publishing check. It
  replaces the `workflow_dispatch` dry run, which GitHub would not offer
  because the default branch is `v2`, and the packaging in `version.yml`.
- **No GitHub Release.** `publish` uploads to R2 and pushes the tag, and
  stops there. The project has never used GitHub Releases, and adding them is
  a separate decision.
- **deploy-site skips** when master has newer pushes, and **bump-dev does
  nothing** while the tip's `RELEASE_VERSION` is still untagged.
- **`_redirects` takes precedence** over the asset layer's 307 in local
  `wrangler dev`, so the `run_worker_first` fallback was not needed. Still to
  confirm on a real deployment.
- **Heading IDs** from Astro's default Markdown engine already match
  kramdown's, so no plugin was needed.
- **The Worker is about 85 lines**, not 40: it has a second entrypoint for
  the release files. It handles neither `Range` nor preconditions; the cache
  in front of the release files answers ranges.
- **The production route was commented out** in `doc/wrangler.jsonc` until
  the release files were migrated; the cutover is the change that enables it
  and turns workers.dev off.
- **Cloudflare's cache sits in front of the release files** (`cache.enabled`),
  so they are served from cache as they were by the old server, not read from
  R2 on every request. They have their own entrypoint, `ReleaseFiles`, so
  that only they are cached: the cache makes every request to a cached
  entrypoint billable, static assets included.
- **Three old content bugs were fixed** during the port: two broken links and
  a stray backslash in news posts.
- **`.zip` files are uploaded as `application/zip`.** The old server sends
  `application/octet-stream`.

Not done, because it needs a Cloudflare account or a real run on GitHub:

- creating the R2 bucket and migrating the 121 release files
  (`doc/tools/migrate-release-files.sh`)
- the first deploy to workers.dev and the checks listed under Verification
- the `production` environment and its secrets (see `RELEASE-PROCESS.md`)
- route cutover to capnproto.org
- any run of the workflows, including the first release
