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

Open a PR that changes `RELEASE_VERSION`, usually together with the release notes or the fix. CI
checks the new value and builds the release packages from the PR, so packaging problems show up
before merge. Merging the PR makes the release.

For a security release, make the change in the advisory's private fork, as part of the fix PR.
GitHub Actions do not run in private forks, so nothing is checked until the advisory is merged
into `master`; check the PR locally (below) before merging it.

What CI does
------------

On every push to `master`, the release workflow checks whether tag `vX.Y.Z` exists for the version
in `RELEASE_VERSION`. If it does not, the push is a release:

1. The usual test matrix runs.
2. `./release.sh release-commit` stamps the release version over the tree and commits "Set release
   version to X.Y.Z." This commit is a child of the merged `master` commit, but is not on any
   branch.
3. `./release.sh package` builds `capnproto-c++-X.Y.Z.tar.gz` (with `make distcheck`, which runs the
   tests again) and `capnproto-c++-win32-X.Y.Z.zip` from that commit.
4. Once tests and packaging pass, the files are uploaded to capnproto.org, the release commit is
   tagged `vX.Y.Z` (the tag keeps it reachable), and a GitHub Release is created with both files
   and their checksums.
5. If `master`'s version is not ahead of the release, CI moves it to the next minor `-dev` version
   (see below).
6. The web site is deployed. The install page takes its version from `RELEASE_VERSION`, so it
   starts advertising the new release only now.

No release branch is created. If you need one, create it from the tag.

### The `-dev` version on master

`master` must always be ahead of the latest release. After releasing `X.Y.Z`, if `master` says
`A.B-dev` with `A.B` no greater than `X.Y`, CI pushes "Set mainline version to X.(Y+1)-dev."
directly to `master`. So releasing 1.6.0 from `1.6-dev` moves `master` to `1.7-dev`, while
releasing 1.5.1 from `1.6-dev` leaves it alone. The check is repeated on every push, so a bump
that failed is retried.

### If a release fails

Fix forward. If anything fails after merge, the tag does not exist yet, so the next push to
`master` (typically the fix) makes the release again from scratch. Nothing needs to be reverted.
Do not create the tag by hand.

Dry runs and local builds
-------------------------

The release workflow can be run by hand (`workflow_dispatch`) on any ref. That builds the packages
and attaches them to the run, without publishing anything. Use it to give people something to
test before a release.

To build the packages locally, from a checkout:

    ./release.sh set-version 1.6.0      # optional; otherwise the -dev version is used
    ./release.sh package                # writes both files to the repo root
    git checkout c++                    # undo set-version

`package` needs autoconf, automake, libtool, cmake, a C++ compiler, MinGW-w64 (for the Windows
executables), `unix2dos` and `zip`. It builds from a temporary copy of the tracked files, so it
does not touch your working tree. Run `./release.sh` with no arguments for the other commands,
which are what the release workflow uses.

After a release, install the tarball on your machine as a user would, then run
`c++/samples/test.sh`, which builds the samples against the installed copy.
