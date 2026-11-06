#!/usr/bin/env bash
# usage: m11.1-files.sh <folder> <name>...
# Fails unless <folder> holds exactly these names, hidden ones included. A run
# step uses it to prove a failed download left nothing behind, temp files too.
set -euo pipefail
folder="$1"
shift
actual="$(ls -A "$folder" | LC_ALL=C sort)"
expected="$(printf '%s\n' "$@" | LC_ALL=C sort)"
if [ "$actual" != "$expected" ]; then
  printf 'm11.1-files.sh: %s holds:\n%s\nexpected:\n%s\n' "$folder" "$actual" "$expected" >&2
  exit 1
fi
