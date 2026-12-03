#!/usr/bin/env bash
#
# Carries the release commit from the job that builds the packages to the job that publishes them,
# and tags it. Used by .github/workflows/master.yml; see RELEASE-PROCESS.md.
#
# The release commit made by `./release.sh release-commit` exists only in the package job's
# clone, and recreating it elsewhere would give a different hash (the commit time differs). So
# the package job exports it as a git bundle, and the publish job imports that bundle and tags
# exactly the commit the packages were built from.
#
#   release-commit.sh export <bundle>
#       Writes HEAD (the release commit) to <bundle>, relative to its parent, and prints its hash.
#   release-commit.sh import <bundle> <commit> <version>
#       Fetches the bundle into the current clone, whose HEAD must be the release commit's
#       parent, and checks that it holds <commit> with RELEASE_VERSION <version>.
#   release-commit.sh tag-status <version> <commit>
#       Prints "new" if tag v<version> does not exist on the remote, "ours" if it points at
#       <commit>, and "other" if it points at anything else.
#   release-commit.sh push-tag [--dry-run] <version> <commit>
#       Pushes tag v<version> for <commit> to the remote. Fails if the tag exists. With --dry-run,
#       runs `git push --dry-run` instead, which checks the push with the remote but writes nothing.
#
# The remote is $REMOTE, default origin.

set -euo pipefail

REMOTE=${REMOTE:-origin}

usage() { sed -n '3,23p' "$0" | sed 's/^# \?//' >&2; exit 2; }
fail() { echo "release-commit.sh: $*" >&2; exit 1; }

case "${1:-}:$#" in
  export:2 )
    git bundle create -q "$2" HEAD ^HEAD^
    git rev-parse HEAD
    ;;
  import:4 )
    bundle=$2 commit=$3 version=$4
    git bundle verify -q "$bundle" > /dev/null || fail "bad bundle $bundle"
    git fetch -q "$bundle" HEAD
    [ "$(git rev-parse FETCH_HEAD)" = "$commit" ] ||
        fail "the bundle holds $(git rev-parse FETCH_HEAD), not $commit"
    [ "$(git rev-parse "$commit^")" = "$(git rev-parse HEAD)" ] ||
        fail "$commit is not a child of the checked-out commit $(git rev-parse HEAD)"
    [ "$(git show "$commit:RELEASE_VERSION")" = "$version" ] ||
        fail "$commit has RELEASE_VERSION $(git show "$commit:RELEASE_VERSION"), not $version"
    echo "imported release commit $commit"
    ;;
  tag-status:3 )
    tag=$(git ls-remote "$REMOTE" "refs/tags/v$2") || fail "can't list tags of $REMOTE"
    tag=${tag%%[[:space:]]*}
    if [ -z "$tag" ]; then
      echo new
    elif [ "$tag" = "$3" ]; then
      echo ours
    else
      echo other
    fi
    ;;
  push-tag:3 | push-tag:4 )
    flag=-q
    if [ $# = 4 ]; then
      [ "$2" = --dry-run ] || usage
      flag=--dry-run
      shift
    fi
    git push "$flag" "$REMOTE" "$3:refs/tags/v$2"
    ;;
  * ) usage ;;
esac
