#!/usr/bin/env bash
# M13.2 acceptance: a selection from the first to the last page of a long PDF loads in the
# background. The window answers all through the drag, Ctrl+C right after it copies every
# page, and a prompt carries every page. No Claude calls: the sidecar is
# tests/acceptance/m5.3-fake-sidecar.py, which logs each prompt.
#
# usage (from the worktree root, takes about 3 minutes, more on a busy machine):
#   tests/acceptance/m13.2.sh <outdir> [app]
#   e.g. tests/acceptance/m13.2.sh <repo>/.verify/m13.2/impl
#
# app defaults to ./build/app/agentic-reader. Two app sessions:
#   <outdir>/long  tests/acceptance/m13.2.steps       copies of long.pdf (520 pages)
#   <outdir>/slow  tests/acceptance/m13.2-slow.steps  a PDF of 100 pages whose text takes
#                  many seconds to read (m13.2-make-pdf.py): the window must not freeze,
#                  and what happens to a copy that is still waiting
# Each PDF is opened once, because its pages stay loaded after the first drag.
#
# The drags and all checks are in tests/acceptance/m13.2-gesture.py. Its header says how it
# proves that the window does not freeze: it pings the window's event loop during the
# drag, and compares the longest wait for an answer with the time the pages took to load
# in those same seconds. So a loaded machine does not fail it.
#
# The steps use fixed paths, so the fixture lives at /tmp/agentic-reader-m13.2 (recreated
# on every run):
#   gesture        runs m13.2-gesture.py
#   m13.2-x11      built from tests/acceptance/m13.2-x11.c (needs cc and the libX11 headers)
#   xdnd-drop      built from tests/acceptance/xdnd_drop.c
#   proj/          the PDFs. empty/ is a folder without a PDF.
#   prompts.log    the prompts of a session. Copied to <outdir>/<session>/.
#   home/          HOME of both sessions, with the developer login on, so the chat pane
#                  shows the input and not the first-run banner. The session bus is
#                  unreachable, so no keyring is touched.
# Both sessions run even when one fails. Pass: exit status 0, and every shot matches its
# comment in the steps files.
set -uo pipefail

[ $# -ge 1 ] || { sed -n '2,37p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
out="$1"
app="${2:-./build/app/agentic-reader}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
fix=/tmp/agentic-reader-m13.2

rm -rf "$fix"
mkdir -p "$fix/proj" "$fix/empty" "$fix/home/.config"
printf '[Agent]\nUseLocalLogin=1\n' >"$fix/home/.config/agentic-reader.conf"
cc -O2 -o "$fix/m13.2-x11" "$here/m13.2-x11.c" -lX11 || exit 1
cc -O2 -o "$fix/xdnd-drop" "$here/xdnd_drop.c" -lX11 || exit 1
printf '#!/bin/sh\nexec python3 -B "%s/m13.2-gesture.py" "$@"\n' "$here" >"$fix/gesture"
chmod +x "$fix/gesture"

python3 -B "$here/m13.2-make-pdf.py" "$fix/proj/slow1.pdf" || exit 1
for n in 2 3 4 5; do cp "$fix/proj/slow1.pdf" "$fix/proj/slow$n.pdf"; done
for n in 1 2 3 4; do cp "$root/tests/data/long.pdf" "$fix/proj/long$n.pdf"; done
cp "$root/tests/data/sample.pdf" "$fix/proj/sample.pdf"

status=0
session() { # name steps pdf
  echo "== $1: $3"
  rm -rf "${out:?}/$1" "$fix/drag.json"
  : >"$fix/prompts.log"
  "$root/scripts/shot.sh" -o "$out/$1" -s "$here/$2" -- \
    env HOME="$fix/home" DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent \
    READER_SIDECAR_CMD="$here/m5.3-fake-sidecar.py" READER_FAKE_LOG="$fix/prompts.log" \
    "$app" "$fix/proj/$3" || { echo "== $1 FAILED"; status=1; }
  cp "$fix/prompts.log" "$out/$1/prompts.log"
}

session long m13.2.steps long1.pdf
session slow m13.2-slow.steps slow1.pdf

[ "$status" -eq 0 ] || { echo "m13.2.sh: FAIL, see the messages above" >&2; exit 1; }
echo "m13.2.sh: all checks ok, check each shot against its comment in the steps files."
