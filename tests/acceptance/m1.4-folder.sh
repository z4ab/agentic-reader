#!/usr/bin/env bash
# M1.4 acceptance: a folder whose name is not valid text (Linux). A PDF opens
# there, the chat pane says why the assistant is not available, and File > Open
# Link saves a PDF into the folder. Steps in tests/acceptance/m1.4-folder.steps.
#
# usage (from the repo root):
#   tests/acceptance/m1.4-folder.sh <outdir> [app]
#
# app defaults to ./build/app/agentic-reader. The download comes from
# m11.1-server.py on 127.0.0.1:18714. Fixtures are in /tmp/agentic-reader-m1.4.
set -euo pipefail

[ $# -ge 1 ] || { sed -n '2,11p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
out="$1"
app="${2:-./build/app/agentic-reader}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
fix=/tmp/agentic-reader-m1.4
folder="$fix/"$'bad \xff'
pdf="$root/tests/data/sample.pdf"

rm -rf "$fix"
mkdir -p "$folder" "$fix/home/.config"
cp "$pdf" "$folder/sample.pdf"
printf '[Agent]\nUseLocalLogin=1\n' >"$fix/home/.config/agentic-reader.conf"

python3 -I "$here/m11.1-server.py" 18714 "$pdf" "$fix/server.log" &
server=$!
trap 'kill "$server" 2>/dev/null || true' EXIT
sleep 1

"$root/scripts/shot.sh" -o "$out" -s "$here/m1.4-folder.steps" -- \
  env HOME="$fix/home" DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent \
  READER_SIDECAR_CMD="$here/m6.2-fake-sidecar.sh" READER_FAKE_LOG="$fix/fake.log" \
  "$app" "$folder/sample.pdf"

cmp "$pdf" "$folder/notes.pdf"
[ -s "$fix/fake.log" ] || { echo "m1.4-folder.sh: FAIL the sidecar did not run" >&2; exit 1; }
# The sidecar must not get a path that only looks like the folder's.
if grep -q 'open_project' "$fix/fake.log"; then
  echo "m1.4-folder.sh: FAIL the sidecar was told of the folder" >&2
  exit 1
fi
echo "m1.4-folder.sh: all checks passed, check each shot against its comment in the steps"
