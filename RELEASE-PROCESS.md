How to release
==============

Releases of Cap'n Proto 1.x are cut from `master` by CI. The file `RELEASE_VERSION` at the root
of the repository names the latest release. To make a release, change it.

Before releasing
----------------

* Keep the documentation up-to-date as you go. For a notable release, write a news post in
  `doc/src/content/news/`.

* Run `super-test.sh` on as many platforms as you have available. You can run it on any machine
  reachable over ssh with `./super-test.sh remote [hostname]`. Also run it in Clang mode. (If you
  are Kenton, at home, use `./mega-test.py mega-test.cfg` to run on all supported compilers and
  platforms.)

* Manually test Windows/MSVC; `super-test.sh` cannot do this.

* Manually run the pointer fuzz tests under Valgrind. This takes 40-80 minutes.

      valgrind ./capnp-test -fcapnp/fuzz-test.c++

* Manually run the AFL fuzz tests with `c++/afl-fuzz.sh`. There are three test cases; ideally run
  each for 24 hours or more.

Choosing the version
--------------------

`RELEASE_VERSION` must be `X.Y.Z` or `X.Y.Z.W`, greater than the current value, and not yet
tagged. A release always contains everything on `master` at the time it is merged; there are no
cherry-picked release branches.

* **Minor release** (`1.5.0` to `1.6.0`): the usual case. New features, and any ABI change.

* **Point release** (`1.5.0` to `1.5.1`): bug fixes. Point releases are cut from `master` too, so
  choose this only if everything that landed since the last release is suitable for one.

* **Four-part version** (`1.5.0` to `1.5.0.1`): use with care. `configure.ac` drops the fourth
  component from the library soname, so `1.5.0.1` installs `libkj-1.5.0.so`, the same soname as
  1.5.0, and replaces it for programs that are already linked against it. Choosing a four-part
  version is therefore a claim that the ABI has not changed since `X.Y.Z`. CI cannot check that
  claim, so review every change on `master` since `X.Y.Z` before using one. This is mainly for
  urgent security fixes.

The library soname is the full version (`libkj-1.6.0.so`), so builds of different versions are
never expected to be ABI-compatible. That is why `master` always carries an `X.Y-dev` version and
only the tagged release commit carries the release version.

Requesting a release
--------------------

Open a PR that changes `RELEASE_VERSION`, usually together with the release notes or the fix. The
"Version" check (`.github/workflows/version.yml`) checks the new value with
`./release.sh check-pr` (valid, greater than the old value, not yet tagged), stamps it over the
tree and builds the release packages, so packaging problems show up before merge. The packages are
attached to the check's run. Merging the PR makes the release.

For a security release, make the change in the advisory's private fork, as part of the fix PR.
GitHub Actions do not run in private forks, so nothing is checked until the advisory is merged
into `master`. Check the PR locally before merging it: `./release.sh check-pr origin/master`,
then build the packages as described under "Dry runs and local builds" below.

What CI does
------------

`.github/workflows/master.yml` runs on every push to `master`. Its `detect` job runs
`./release.sh pending`, which checks whether tag `vX.Y.Z` exists for the version in
`RELEASE_VERSION`. If it does not, the push is a release:

1. `test` runs the full test matrix (`release-test.yml`).
2. `package`, in parallel, runs `./release.sh release-commit`, which stamps the release version
   over the tree and commits "Set release version to X.Y.Z." This commit is a child of the pushed
   `master` commit, but is not on any branch. It then runs `./release.sh package`, which builds
   `capnproto-c++-X.Y.Z.tar.gz` (with `make distcheck`, which runs the tests again) and
   `capnproto-c++-win32-X.Y.Z.zip` from that commit. The files, their checksums (`SHA256SUMS`) and
   the release commit (as a git bundle) are attached to the run. This job has read-only access
   and no secrets.
3. `publish` runs once both have passed. It does not build anything; it imports the release
   commit, checks that it is the one the packages were built from, and then, in this order:
   uploads the two files to the R2 bucket that serves them at `https://capnproto.org/<file>`;
   pushes tag `vX.Y.Z` for the release commit (the tag keeps it reachable); and creates a GitHub
   Release for the tag with both files and `SHA256SUMS`. It never replaces a file in the bucket
   (see "If a release fails").
4. `bump-dev` then moves `master` to the next minor `-dev` version, if it is not ahead of the
   release (see below).
5. `deploy-site` builds and deploys the web site (this job and `bump-dev` are in
   `bump-and-deploy.yml`, which `master.yml` calls). The install page takes its version from
   `RELEASE_VERSION`, so it starts advertising the new release only now.

On a push that is not a release, `detect` finds the tag, and `bump-dev` and `deploy-site` run
straight away without waiting for the tests. So every push to `master` deploys the site.

No release branch is created. If you need one, create it from the tag.

Two pushes in quick succession both see the release as owed, and both build packages. Their
`publish` jobs run one at a time; the second finds the tag and publishes nothing. `deploy-site`
jobs also run one at a time, and a run skips deploying if `master` has newer pushes (other than
CI's own `-dev` bumps), since their runs deploy a newer site.

### The `-dev` version on master

`master` must always be ahead of the latest release. After releasing `X.Y.Z`, if `master` says
`A.B-dev` with `A.B` no greater than `X.Y`, CI pushes "Set mainline version to X.(Y+1)-dev."
directly to `master`. So releasing 1.6.0 from `1.6-dev` moves `master` to `1.7-dev`, while
releasing 1.5.1 from `1.6-dev` leaves it alone. The bump is applied to `master`'s current tip, and
retried from the new tip if the push is rejected. It is skipped if the tip's `RELEASE_VERSION` is
not tagged yet, since that release is still owed. The check is repeated on every push, so a bump
that failed is retried. Pushes made by CI do not start another run.

### If a release fails

Fix forward. If `test` or `package` fails, nothing has been published and the tag does not exist,
so the next push to `master` (typically the fix) makes the release again from scratch. Nothing
needs to be reverted. `bump-dev` and `deploy-site` are skipped until the release succeeds, so the
site never advertises a release whose files are not published, and doc changes in the meantime go
live with the release. Do not create the tag by hand: CI treats an existing tag as a finished
release, and publishes nothing for it.

If `publish` fails, use "Re-run failed jobs" on that run. Every step of `publish` can be repeated:
it reuses the same packages, skips files that are already in the bucket with the same contents,
and skips the tag if it already points at the release commit. Do not use "Re-run all jobs", which
builds new packages.

Release files are never overwritten. A tarball is not reproducible byte for byte, so if an
earlier attempt uploaded files but never pushed the tag, and a later push builds the release
again, `publish` finds a file in the bucket with different contents and fails, naming the file.
Since the tag does not exist, that file was never announced. Either re-run the earlier attempt's
failed `publish` job, which finishes the release with its own files, or inspect the file, delete it
from the bucket by hand (`npx wrangler r2 object delete capnproto-releases/<file> --remote` in
`doc/`) and re-run the failed job.

Dry runs and local builds
-------------------------

`master.yml` can be run by hand ("Run workflow", `workflow_dispatch`) on any branch or tag that
has it, optionally with a version to stamp. That builds the packages and attaches them to the run,
without testing, tagging, publishing or deploying anything. Use it to give people something to
test before a release.

To build the packages locally, from a checkout:

    ./release.sh set-version 1.6.0      # optional; otherwise the -dev version is used
    ./release.sh package                # writes both files to the repo root
    git checkout c++                    # undo set-version

`package` needs autoconf, automake, libtool, cmake, a C++ compiler, MinGW-w64 (for the Windows
executables), `unix2dos` and `zip`. It builds from a temporary copy of the tracked files, so it
does not touch your working tree. Run `./release.sh` with no arguments for the other commands,
which are what the workflows use.

After a release, install the tarball on your machine as a user would, then run
`c++/samples/test.sh`, which builds the samples against the installed copy.

One-time setup
--------------

Before the first push to `master` with these workflows:

* **Cloudflare.** The Worker `capnproto-org` and the R2 bucket `capnproto-releases` (see
  `doc/README.md`). Create an API token for the account with permission to deploy Workers
  ("Account / Workers Scripts: Edit"; the "Edit Cloudflare Workers" template is a good start) and
  to write to R2 ("Account / Workers R2 Storage: Edit"). Once `doc/wrangler.jsonc` routes
  `capnproto.org` to the Worker, the token also needs to manage Workers routes on that zone.

* **GitHub environment.** In the repository settings, create an environment named `production`,
  restrict its deployment branches to `master`, and give it two secrets: `CLOUDFLARE_API_TOKEN`
  (the token above) and `CLOUDFLARE_ACCOUNT_ID`. Only the `publish` and `deploy-site` jobs use
  it. If you add required reviewers to it, every push to `master` waits for approval before
  deploying.

* **`master` must accept pushes from the workflow's `GITHUB_TOKEN`**, for the `-dev` bump. It
  does today. If a ruleset or branch protection is ever applied to `master`, give GitHub Actions
  a bypass.

Recommended:

* **Protect `v*` tags** with a tag ruleset that restricts creating, updating and deleting them to
  GitHub Actions and admins. CI treats an existing tag as a finished release, so a stray tag
  would silently skip a release, and a moved tag would change what a release contains.

* **Add an R2 bucket lock rule**, as a second guard against overwriting a published file:

      npx wrangler r2 bucket lock add capnproto-releases release-files capnproto- \
          --retention-indefinite --remote

  The upload script already refuses to replace a file with different contents, but the lock
  makes the bucket itself refuse. Note that it also stops you from deleting a file left over from
  a failed release attempt (see "If a release fails"), so to do that you would have to remove the
  rule first, or finish that attempt instead.
