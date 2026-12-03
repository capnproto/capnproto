#!/usr/bin/env bash
#
# Lists the commits on the branch tip that are not reachable from <commit>, leaving out the
# "Set mainline version to X.Y-dev." commits that CI pushes itself (those don't start a workflow
# run). Prints nothing if <commit> is the latest push. Used by .github/workflows/master.yml so
# that a run that was overtaken does not deploy an older site over a newer one.
#
#   newer-pushes.sh <commit> [<remote> [<branch>]]     (default: origin master)
#
# Needs the full history of the branch.

set -euo pipefail

[[ $# -ge 1 && $# -le 3 ]] || { sed -n '3,10p' "$0" | sed 's/^# \?//' >&2; exit 2; }
commit=$1 remote=${2:-origin} branch=${3:-master}

git fetch -q "$remote" "+refs/heads/$branch:refs/remotes/$remote/$branch"
git log --format='%h %s' "$commit..refs/remotes/$remote/$branch" |
    { grep -Ev '^[0-9a-f]+ Set mainline version to [0-9]+\.[0-9]+-dev\.$' || true; }
