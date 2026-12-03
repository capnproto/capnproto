#!/usr/bin/env bash
#
# Uploads release files (capnproto-c++-X.Y.Z.tar.gz, capnproto-c++-win32-X.Y.Z.zip) to the R2
# bucket that the capnproto-org Worker serves them from. The release workflow runs this; it can
# also be run by hand.
#
#   tools/upload-release-files.sh [--local] FILE...
#
# Each file is stored under its base name. A published file must never change, so for each file:
#   - if the bucket has no object of that name, the file is uploaded, then downloaded again and
#     compared;
#   - if the bucket has an object with the same SHA-256, the file is skipped, so that running this
#     again with the same files is harmless;
#   - if the bucket has an object with different contents, this fails without uploading anything.
# Uploads go to the real bucket unless --local is given, in which case they go to Wrangler's
# local simulation used by `wrangler dev` (in doc/.wrangler/state).

set -euo pipefail

BUCKET=capnproto-releases
DOC_DIR=$(cd "$(dirname "$0")/.." && pwd)

usage() { sed -n '3,16p' "$0" | sed 's/^# \?//' >&2; exit 2; }

mode=--remote
if [[ ${1:-} == --local ]]; then mode=--local; shift; fi
[[ $# -gt 0 && ${1:-} != -* ]] || usage

content_type() {
  case "$1" in
    capnproto-*.tar.gz) echo application/gzip ;;
    capnproto-*.zip) echo application/zip ;;
    *) echo "unexpected file name: $1" >&2; exit 1 ;;
  esac
}

sha256() { sha256sum < "$1" | cut -d' ' -f1; }

# Downloads object $1 into file $2. Returns 0 if it exists, 1 if it does not, and fails on any
# other error, so that a transient error is never mistaken for a missing object.
fetch() {
  local err status=0
  err=$(cd "$DOC_DIR" && npx wrangler r2 object get "$BUCKET/$1" "$mode" --pipe \
      2>&1 > "$2") || status=$?
  [[ $status == 0 ]] && return 0
  if grep -q 'The specified key does not exist' <<< "$err"; then
    return 1
  fi
  echo "$err" >&2
  echo "failed to check for $1 in the bucket" >&2
  exit 1
}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# Check every file before uploading any, so that a conflict leaves the bucket untouched.
declare -a files=() names=() todo=()
for file in "$@"; do
  [[ -f $file && -r $file ]] || { echo "cannot read $file" >&2; exit 1; }
  name=$(basename -- "$file")
  content_type "$name" > /dev/null
  files+=("$(cd "$(dirname -- "$file")" && pwd)/$name")  # wrangler runs in DOC_DIR
  names+=("$name")
done

conflict=0
for i in "${!files[@]}"; do
  file=${files[$i]} name=${names[$i]}
  if fetch "$name" "$work/existing"; then
    if [[ $(sha256 "$work/existing") == "$(sha256 "$file")" ]]; then
      echo "already uploaded: $name"
    else
      cat >&2 <<EOF
ERROR: $BUCKET/$name already exists with different contents.
  in the bucket: $(sha256 "$work/existing")
  to upload:     $(sha256 "$file")
A published release file must never change, so nothing was uploaded. If tag v<version> does not
exist, this object is left over from an earlier attempt to release that uploaded files but never
tagged, so it was never announced. Either re-run that attempt's failed publish job, which finishes
the release with its own files, or inspect the object, delete it by hand, and re-run this job:
  npx wrangler r2 object delete $BUCKET/$name --remote
EOF
      conflict=1
    fi
  else
    todo+=("$i")
  fi
done
[[ $conflict == 0 ]] || exit 1

for i in "${todo[@]}"; do
  file=${files[$i]} name=${names[$i]}
  echo "uploading: $name"
  (cd "$DOC_DIR" && npx wrangler r2 object put "$BUCKET/$name" "$mode" \
      --file "$file" --content-type "$(content_type "$name")")
  fetch "$name" "$work/uploaded" || { echo "$name is missing after upload" >&2; exit 1; }
  [[ $(sha256 "$work/uploaded") == "$(sha256 "$file")" ]] ||
      { echo "$name has different contents after upload" >&2; exit 1; }
done
