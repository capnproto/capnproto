#! /usr/bin/env bash
#
# Release tooling for Cap'n Proto 1.x. See RELEASE-PROCESS.md for the process. The release
# workflow calls these commands; all of them can also be run by hand.

set -euo pipefail
shopt -s inherit_errexit

usage() {
  cat >&2 <<'EOF'
usage: ./release.sh <command> [args]

  set-version <version>  Write <version> (X.Y-dev, X.Y.Z or X.Y.Z.W) into the four places in
                         c++/ that carry it. Does not commit.
  check-version          Check that those four places agree. Prints the version.
  package [<outdir>]     Build capnproto-c++-<version>.tar.gz and
                         capnproto-c++-win32-<version>.zip from the version in the tree, into
                         <outdir> (default: the repo root).
  pending                Prints RELEASE_VERSION if tag v<RELEASE_VERSION> does not exist.
  check-pr <base>        If RELEASE_VERSION differs from <base>, check that the new value is
                         valid, greater than the old one and not yet tagged, and print it.
  release-commit [<version>]
                         Set the tree to RELEASE_VERSION and commit "Set release version to X.Y.Z."
                         With <version>, first write it to RELEASE_VERSION (for dry runs).
  bump-dev               If the tree's X.Y-dev is not ahead of RELEASE_VERSION, set it to the next
                         minor -dev version, commit "Set mainline version to X.Y-dev." and print it.
EOF
  exit 2
}

CALLER_DIR=$PWD
cd "$(dirname "${BASH_SOURCE[0]}")"

fail() {
  echo "release.sh: $*" >&2
  exit 1
}

run() {
  echo "@@@@ $*" >&2
  "$@"
}

NUM='(0|[1-9][0-9]*)'
RELEASE_RE="^$NUM[.]$NUM[.]$NUM([.]$NUM)?\$"
DEV_RE="^$NUM[.]$NUM-dev\$"

# Prints the CAPNP_VERSION_MAJOR, _MINOR and _MICRO values for a version, separated by spaces.
version_parts() {
  local IFS=.
  local parts=(${1%-dev})
  echo "${parts[0]} ${parts[1]} ${parts[2]:-0}"
}

capnp_headers() {
  git ls-files 'c++/src/*.capnp.h'
}

read_release_version() {
  local version
  version=$(cat RELEASE_VERSION)
  [[ $version =~ $RELEASE_RE ]] || fail "RELEASE_VERSION must be X.Y.Z or X.Y.Z.W, not '$version'"
  echo "$version"
}

require_clean_tree() {
  git diff --quiet HEAD || fail "the working tree has uncommitted changes"
}

tag_exists() {
  # A checkout without tags would make every version look unreleased.
  [ -n "$(git tag -l 'v*')" ] || fail "no v* tags found; fetch tags first"
  git rev-parse -q --verify "refs/tags/v$1" > /dev/null
}

check_version() {
  local version cmake header major minor micro combined file found
  version=$(sed -nE 's/^AC_INIT\(\[[^]]*\],\[([^]]*)\].*$/\1/p' c++/configure.ac)
  [[ $version =~ $RELEASE_RE || $version =~ $DEV_RE ]] ||
      fail "can't parse the version in c++/configure.ac: '$version'"

  cmake=$(sed -nE 's/^set\(VERSION ([^)]*)\)$/\1/p' c++/CMakeLists.txt)
  [ "$cmake" = "$version" ] ||
      fail "c++/CMakeLists.txt has version '$cmake' but c++/configure.ac has '$version'"

  read major minor micro <<< "$(version_parts "$version")"
  header=$(sed -nE 's/^#define CAPNP_VERSION_(MAJOR|MINOR|MICRO) ([0-9]+)$/\1=\2/p' \
      c++/src/capnp/common.h | paste -sd ' ')
  [ "$header" = "MAJOR=$major MINOR=$minor MICRO=$micro" ] ||
      fail "c++/src/capnp/common.h has '$header' but c++/configure.ac has '$version'"

  combined=$(( major * 1000000 + minor * 1000 + micro ))
  found=0
  for file in $(capnp_headers); do
    found=1
    grep -qx "#elif CAPNP_VERSION != $combined" "$file" ||
        fail "$file does not check for CAPNP_VERSION $combined (version '$version')"
  done
  [ $found = 1 ] || fail "no checked-in *.capnp.h files found"

  echo "$version"
}

set_version() {
  local version=$1 major minor micro
  [[ $version =~ $RELEASE_RE || $version =~ $DEV_RE ]] ||
      fail "version must be X.Y-dev, X.Y.Z or X.Y.Z.W, not '$version'"
  read major minor micro <<< "$(version_parts "$version")"

  sed -i -E "s/^(AC_INIT\(\[[^]]*\],\[)[^]]*\]/\1$version]/" c++/configure.ac
  sed -i -E "s/^set\(VERSION [^)]*\)$/set(VERSION $version)/" c++/CMakeLists.txt
  sed -i -E "
      s/^(#define CAPNP_VERSION_MAJOR) [0-9]+\$/\1 $major/
      s/^(#define CAPNP_VERSION_MINOR) [0-9]+\$/\1 $minor/
      s/^(#define CAPNP_VERSION_MICRO) [0-9]+\$/\1 $micro/" c++/src/capnp/common.h
  capnp_headers | xargs sed -i -E \
      "s/^#elif CAPNP_VERSION != [0-9]+\$/#elif CAPNP_VERSION != $(( major * 1000000 + minor * 1000 + micro ))/"

  [ "$(check_version)" = "$version" ] || fail "failed to set version to $version"
}

package() {
  local out=${1:-.} tool missing="" version work name tools jobs
  case $out in
    /* ) ;;
    * ) [ $# = 0 ] || out=$CALLER_DIR/$out ;;
  esac
  mkdir -p "$out"
  out=$(cd "$out" && pwd)

  for tool in autoreconf automake libtoolize make cmake i686-w64-mingw32-g++ \
      i686-w64-mingw32-strip unix2dos zip; do
    command -v $tool > /dev/null || missing="$missing $tool"
  done
  [ -z "$missing" ] || fail "missing required tools:$missing
(on Ubuntu: apt-get install autoconf automake libtool cmake g++ mingw-w64 dos2unix zip)"

  version=$(check_version)
  name=capnproto-c++-$version
  tools=capnproto-tools-win32-$version
  jobs=$(nproc)

  if git grep -E KJ_DBG c++/src | grep -Ev '/debug(-test)?[.]' | grep -v 'See KJ_DBG\.$'; then
    fail "there are instances of KJ_DBG in the code"
  fi
  if git grep -E 'TODO\((now|soon)\)'; then
    fail "there are release-blocking TODOs in the code"
  fi

  # Build from a copy of the tracked files, so that the result does not depend on whatever else
  # is in the working tree (such as an in-tree build) and the build leaves no files behind.
  work=$(mktemp -d)
  trap "rm -rf '$work'" EXIT
  git ls-files -z c++ | tar --null -T - -cf - | tar -xf - -C "$work"

  echo "========================================================================="
  echo "Building $name.tar.gz"
  echo "========================================================================="
  cd "$work/c++"
  run autoreconf -i
  run ./configure
  run make -j$jobs distcheck
  run mv $name.tar.gz "$work"
  cd "$work"
  run tar -xzf $name.tar.gz

  echo "========================================================================="
  echo "Building Windows executables"
  echo "========================================================================="
  # Building just the executables never runs capnp: the only rule that does generates the test
  # schemas, for `make all` and `make check`. --with-external-capnp stops those from trying to run
  # capnp.exe, and since nothing here uses it, no native capnp is needed. Setting CXXFLAGS
  # replaces configure's default of -O2 -DNDEBUG, so it is repeated.
  mkdir win32 $tools
  cd "$work/win32"
  run ../$name/configure --host=i686-w64-mingw32 --with-external-capnp --disable-shared \
      CXXFLAGS='-O2 -DNDEBUG -static-libgcc -static-libstdc++'
  run make -j$jobs capnp.exe capnpc-c++.exe capnpc-capnp.exe
  run i686-w64-mingw32-strip capnp.exe capnpc-c++.exe capnpc-capnp.exe
  run mv capnp.exe capnpc-c++.exe capnpc-capnp.exe "$work/$tools"

  echo "========================================================================="
  echo "Building capnproto-c++-win32-$version.zip"
  echo "========================================================================="
  # The zip holds the tarball's contents with DOS line endings, plus the executables.
  mkdir "$work/zip"
  cd "$work/zip"
  run tar -xzf ../$name.tar.gz
  find $name -name '*.c++' -o -name '*.h' -o -name '*.capnp' -o -name '*.md' -o -name '*.txt' |
      grep -v testdata | xargs unix2dos -q
  mv ../$tools .
  run zip -qr ../capnproto-c++-win32-$version.zip $name $tools

  run mv "$work/$name.tar.gz" "$work/capnproto-c++-win32-$version.zip" "$out"
  echo "Built:"
  echo "  $out/$name.tar.gz"
  echo "  $out/capnproto-c++-win32-$version.zip"
}

pending() {
  local version
  version=$(read_release_version)
  tag_exists "$version" || echo "$version"
}

check_pr() {
  local old new
  git rev-parse -q --verify "$1^{commit}" > /dev/null || fail "can't read commit '$1'"
  if ! git cat-file -e "$1:RELEASE_VERSION" 2> /dev/null; then
    # <base> predates RELEASE_VERSION, so there is no old value to compare with. The change
    # requests a release only if the version is not tagged yet.
    pending
    return
  fi
  old=$(git show "$1:RELEASE_VERSION")
  new=$(cat RELEASE_VERSION)
  [ "$new" != "$old" ] || return 0

  new=$(read_release_version)
  [ "$(printf '%s\n' "$old" "$new" | sort -V | tail -n 1)" = "$new" ] ||
      fail "RELEASE_VERSION must increase, but it went from $old to $new"
  ! tag_exists "$new" || fail "tag v$new already exists"
  echo "$new"
}

release_commit() {
  local version
  require_clean_tree
  # Dry runs (in .github/workflows/master.yml) pretend that RELEASE_VERSION names an unreleased
  # version. The release commit then carries that value too, as a real one would.
  if [ $# = 1 ]; then
    echo "$1" > RELEASE_VERSION
  fi
  version=$(read_release_version)
  set_version "$version"
  git commit -qam "Set release version to $version."
}

bump_dev() {
  local release dev release_major release_minor dev_major dev_minor next
  release=$(read_release_version)
  dev=$(check_version)
  [[ $dev =~ $DEV_RE ]] || fail "expected an X.Y-dev version in the tree, found $dev"
  IFS=. read release_major release_minor _ <<< "$release"
  IFS=. read dev_major dev_minor <<< "${dev%-dev}"

  if (( dev_major < release_major ||
        (dev_major == release_major && dev_minor <= release_minor) )); then
    next=$release_major.$(( release_minor + 1 ))-dev
    require_clean_tree
    set_version "$next"
    git commit -qam "Set mainline version to $next."
    echo "$next"
  fi
}

case "${1-}:$#" in
  set-version:2 ) set_version "$2" ;;
  check-version:1 ) check_version ;;
  package:1 | package:2 ) shift; package "$@" ;;
  pending:1 ) pending ;;
  check-pr:2 ) check_pr "$2" ;;
  release-commit:1 | release-commit:2 ) shift; release_commit "$@" ;;
  bump-dev:1 ) bump_dev ;;
  * ) usage ;;
esac
