#!/usr/bin/env bash
# M11.1 acceptance: File > Open Link, steps in tests/acceptance/m11.1*.steps.
#
# usage (from the repo root):
#   tests/acceptance/m11.1.sh <outdir> [app]
#
# app defaults to ./build/app/agentic-reader. Three runs: no folder open, a saved
# project, and an unsaved project. Downloads come from m11.1-server.py on
# 127.0.0.1:18711. No other network. Fixtures are in /tmp/agentic-reader-m11.1.
#
# Screenshots go to <outdir>. Each shot's comment in the steps says what it must
# show. The steps check the folder after every failure, and this script checks
# the downloaded bytes and the server log.
set -euo pipefail

[ $# -ge 1 ] || { sed -n '2,11p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
out="$1"
app="${2:-./build/app/agentic-reader}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
fix=/tmp/agentic-reader-m11.1
pdf="$root/tests/data/sample.pdf"

rm -rf "$fix"
mkdir -p "$fix/proj/.reader" "$fix/loose" "$fix/home-none" "$fix/home-saved" "$fix/home-unsaved"
cp "$pdf" "$fix/proj/sample.pdf"
cp "$pdf" "$fix/loose/sample.pdf"
mkdir -p "$out"
rm -f "$out"/[0-9][0-9]-*.png "$out"/none/[0-9][0-9]-*.png "$out"/unsaved/[0-9][0-9]-*.png

python3 -I "$here/m11.1-server.py" 18711 "$pdf" "$fix/server.log" &
server=$!
trap 'kill "$server" 2>/dev/null || true' EXIT
sleep 1

run_app() { # <steps> <home> [app args]
  local steps="$1" home="$2"
  shift 2
  "$root/scripts/shot.sh" -o "$out/${steps#-}" -s "$here/m11.1$steps.steps" -- \
    env HOME="$fix/$home" DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent \
    READER_SIDECAR_CMD="$here/m6.2-fake-sidecar.sh" READER_FAKE_LOG="$fix/fake.log" \
    "$app" "$@"
}

run_app -none home-none
run_app "" home-saved "$fix/proj/sample.pdf"
run_app -unsaved home-unsaved "$fix/loose/sample.pdf"

cmp "$pdf" "$fix/proj/notes.pdf"
cmp "$pdf" "$fix/loose/loose.pdf"
[ "$(stat -c %a "$fix/proj/notes.pdf")" = 644 ] || { echo "m11.1.sh: FAIL saved file is not 644" >&2; exit 1; }
[ ! -e "$fix/loose/.reader" ] || { echo "m11.1.sh: FAIL download saved the project" >&2; exit 1; }
# Rejected before any network call: the existing name and the file:// link.
if grep -qx '/sample.pdf' "$fix/server.log"; then
  echo "m11.1.sh: FAIL an existing name still sent a request" >&2
  exit 1
fi
expected='/missing.pdf /private.pdf /page.html /slides.pptx /slow.pdf /notes.pdf /loose.pdf'
[ "$(tr '\n' ' ' <"$fix/server.log")" = "$expected " ] || {
  echo "m11.1.sh: FAIL server log: $(cat "$fix/server.log")" >&2
  exit 1
}
echo "m11.1.sh: all checks passed, check each shot against its comment in the steps"
