#!/usr/bin/env bash
# M13.1 acceptance: the chat pane says when pdftoppm is missing. Three app sessions share a
# project and talk to a fake sidecar (tests/acceptance/m13.1-fake-sidecar.py). No Claude
# calls, no network, and it does not matter whether this machine has pdftoppm.
#
# usage (from the worktree root, takes about 3 minutes):
#   tests/acceptance/m13.1.sh <outdir> [app]
#   e.g. tests/acceptance/m13.1.sh <repo>/.verify/m13.1/impl
#
# app defaults to ./build/app/agentic-reader. Screenshots go to
#   <outdir>/run1  tests/acceptance/m13.1.steps        when the notice shows and hides
#   <outdir>/run2  tests/acceptance/m13.1-setup.steps  the first-run banner, packaged app
#   <outdir>/run3  tests/acceptance/m13.1-scroll.steps the end of a long chat stays in view
#
# Fixture at /tmp/agentic-reader-m13.1:
#   proj/paper.pdf, other/paper.pdf   tests/data/sample.pdf, both saved projects
#   home1/.config/agentic-reader.conf turns on the developer login, also in home3. home2
#                       is empty, so run 2 starts with the first-run banner. The session bus is
#                       unreachable, so no keyring is touched.
#   pdftoppm            the tool the fake looks for. The steps create and remove it.
#   fake-run<N>.log     what the fake received and sent in run N
#
# Every run ends with Ctrl+Q. shot.sh then stops with "app exited during step: ..." and
# status 1. That is the expected end; this script checks that the run's last shot exists.
# After each run tests/acceptance/m13.1-check.py checks the fake's log and measures in each
# shot whether the notice is there. It does not read the text or the scroll position.
# Pass: exit status 0, and every shot matches its comment in the steps files.
set -euo pipefail

[ $# -ge 1 ] || { sed -n '2,27p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
out="$1"
app="${2:-./build/app/agentic-reader}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
fix=/tmp/agentic-reader-m13.1
status=0

rm -rf "$fix" "$out/run1" "$out/run2" "$out/run3"
mkdir -p "$fix/proj/.reader" "$fix/other/.reader" "$fix/home1/.config" "$fix/home2/.config" "$fix/home3/.config"
cp "$root/tests/data/sample.pdf" "$fix/proj/paper.pdf"
cp "$root/tests/data/sample.pdf" "$fix/other/paper.pdf"
printf '[Agent]\nUseLocalLogin=1\n' >"$fix/home1/.config/agentic-reader.conf"
cp "$fix/home1/.config/agentic-reader.conf" "$fix/home3/.config/"

run() { # n steps last-shot bundled
  local n="$1" steps="$2" last="$3" bundled="$4"
  rm -f "$fix/pdftoppm"
  "$root/scripts/shot.sh" -o "$out/run$n" -s "$here/$steps" -- \
    env HOME="$fix/home$n" DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent \
    READER_SIDECAR_CMD="python3 $here/m13.1-fake-sidecar.py" \
    READER_FAKE_LOG="$fix/fake-run$n.log" READER_FAKE_TOOL="$fix/pdftoppm" READER_FAKE_BUNDLED="$bundled" \
    "$app" "$fix/proj/paper.pdf" || true
  if ! ls "$out/run$n"/*-"$last".png >/dev/null 2>&1; then
    echo "m13.1.sh: FAIL run $n did not reach its last shot ($last)" >&2
    exit 1
  fi
  python3 -I "$here/m13.1-check.py" "run$n" "$fix" "$out/run$n" || status=1
}

echo "== run 1: the notice shows and hides"
run 1 m13.1.steps back-after-banner 0
echo "== run 2: first-run banner, packaged app"
run 2 m13.1-setup.steps shown-after-setup 1
echo "== run 3: the end of a long chat stays in view"
run 3 m13.1-scroll.steps scroll-position-kept 0

[ "$status" -eq 0 ] || { echo "m13.1.sh: FAIL, see the m13.1-check lines above" >&2; exit 1; }
echo "m13.1.sh: all checks ok, check each shot against its comment in the steps files."
