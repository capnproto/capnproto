#!/usr/bin/env bash
#
# One-time migration of the release files (capnproto-*.tar.gz, *.zip) from the
# old web server to the R2 bucket that the capnproto-org Worker serves them from.
#
# The migration was done in December 2026, before capnproto.org was switched to
# the Worker. This script is kept as a record. To run `upload` again, --origin
# must name the old server: capnproto.org is now the Worker, which serves these
# files from the bucket itself.
#
#   tools/migrate-release-files.sh upload [--local] [--origin URL] LIST DIR
#     Downloads each file named in LIST (one per line) from the origin (default
#     https://capnproto.org) into DIR, records its SHA-256 in DIR/SHA256SUMS,
#     and uploads it to the bucket. Uploads go to the real bucket unless
#     --local is given, in which case they go to Wrangler's local simulation
#     used by `wrangler dev` (in doc/.wrangler/state).
#
#   tools/migrate-release-files.sh verify LIST DIR BASE_URL
#     Downloads each file again from BASE_URL (e.g. https://capnproto.org, or
#     http://localhost:8787 for `wrangler dev`) and fails if any SHA-256
#     differs from DIR/SHA256SUMS.

set -euo pipefail

BUCKET=capnproto-releases
DOC_DIR=$(cd "$(dirname "$0")/.." && pwd)

usage() { sed -n '3,21p' "$0" | sed 's/^# \?//' >&2; exit 1; }

# Reads the non-blank lines of LIST into the array NAMES.
read_list() {
  [[ -r $1 ]] || { echo "cannot read $1" >&2; exit 1; }
  mapfile -t NAMES < <(grep -v '^[[:space:]]*$' "$1")
  (( ${#NAMES[@]} )) || { echo "no file names in $1" >&2; exit 1; }
}

content_type() {
  case "$1" in
    *.tar.gz) echo application/gzip ;;
    *.zip) echo application/zip ;;
    *) echo "unexpected file name: $1" >&2; exit 1 ;;
  esac
}

upload() {
  local mode=--remote origin=https://capnproto.org
  while [[ $# -gt 0 && $1 == --* ]]; do
    case "$1" in
      --local) mode=--local; shift ;;
      --origin) origin=${2%/}; shift 2 ;;
      *) usage ;;
    esac
  done
  [[ $# -eq 2 ]] || usage
  local dir name
  read_list "$1"
  mkdir -p "$2"
  dir=$(cd "$2" && pwd)  # wrangler runs in DOC_DIR
  : > "$dir/SHA256SUMS"
  for name in "${NAMES[@]}"; do
    echo "== $name"
    curl -fsS -o "$dir/$name" "$origin/$name"
    (cd "$dir" && sha256sum -- "$name") >> "$dir/SHA256SUMS"
    (cd "$DOC_DIR" && npx wrangler r2 object put "$BUCKET/$name" "$mode" \
        --file "$dir/$name" --content-type "$(content_type "$name")")
  done
}

verify() {
  [[ $# -eq 3 ]] || usage
  local dir=$2 base=${3%/} name expected actual failed=0
  read_list "$1"
  for name in "${NAMES[@]}"; do
    expected=$(awk -v n="$name" '$2 == n { print $1 }' "$dir/SHA256SUMS")
    actual=$(curl -fsS "$base/$name" | sha256sum | cut -d' ' -f1) || actual="download failed"
    if [[ -n $expected && $actual == "$expected" ]]; then
      echo "ok       $name"
    else
      echo "MISMATCH $name: expected ${expected:-nothing}, got $actual"
      failed=1
    fi
  done
  return $failed
}

case "${1:-}" in
  upload|verify) cmd=$1; shift; "$cmd" "$@" ;;
  *) usage ;;
esac
