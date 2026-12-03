#!/usr/bin/env bash
#
# Moves master to the next -dev version after a release, if it is not already ahead, and pushes
# the result. Used by .github/workflows/master.yml; see RELEASE-PROCESS.md.
#
#   push-dev-bump.sh [<remote> [<branch>]]     (default: origin master)
#
# Works on the branch's current tip, not on the commit that triggered the workflow, so that it
# still works if other changes were pushed meanwhile. If the push is rejected because the branch
# moved, starts again from the new tip. Does nothing if the tip's RELEASE_VERSION has not been
# tagged yet: then that release is still owed, and the run that publishes it bumps the version.
#
# Resets the current clone to the branch tip, so run it only in a CI checkout. Needs a git
# identity, and the permission to push.

set -euo pipefail

# Everything is in a function, so that bash has read the whole script before `git checkout`
# replaces it with the version on the branch tip.
main() {
  local remote=${1:-origin} branch=${2:-master} attempt pending next
  cd "$(git rev-parse --show-toplevel)"

  for attempt in 1 2 3 4 5; do
    git fetch -q --tags --force "$remote" "+refs/heads/$branch:refs/remotes/$remote/$branch"
    git checkout -q --force --detach "refs/remotes/$remote/$branch"

    pending=$(./release.sh pending)
    if [ -n "$pending" ]; then
      echo "v$pending is not tagged yet, so the version on $branch stays as it is."
      return 0
    fi

    next=$(./release.sh bump-dev)
    if [ -z "$next" ]; then
      echo "$branch is already ahead of $(cat RELEASE_VERSION); nothing to do."
      return 0
    fi

    if git push -q "$remote" "HEAD:refs/heads/$branch"; then
      echo "Pushed \"Set mainline version to $next.\" to $branch."
      return 0
    fi
    echo "Push to $branch failed (attempt $attempt); retrying from the new tip." >&2
    sleep $(( attempt * 2 ))
  done

  echo "push-dev-bump.sh: giving up after $attempt attempts" >&2
  return 1
}

main "$@"
exit
