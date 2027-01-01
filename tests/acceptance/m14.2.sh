#!/usr/bin/env bash
# M14.2 acceptance: a click on a citation in the chat opens its page. Three app sessions
# share one scratch HOME and one project and talk to a fake sidecar
# (tests/acceptance/m14.2-fake-sidecar.py). No Claude calls, no network.
#
# usage (from the worktree root, takes about 2 minutes, more on a busy machine):
#   tests/acceptance/m14.2.sh <outdir> [app]
#   e.g. tests/acceptance/m14.2.sh <repo>/.verify/m14.2/impl
#
# app defaults to ./build/app/agentic-reader. Screenshots go to
#   <outdir>/run1  tests/acceptance/m14.2.steps          every kind of link, both layouts,
#                                                        a click while a reply streams
#   <outdir>/run2  tests/acceptance/m14.2-restart.steps  the loaded chat, with a shorter PDF
#   <outdir>/run3  tests/acceptance/m14.2-nopdf.steps    the loaded chat, with no PDF
#
# The checks are in tests/acceptance/m14.2-gui.py, which compares pixels.
#
# Fixture at /tmp/agentic-reader-m14.2 (recreated on every run):
#   gui                 runs m14.2-gui.py
#   proj/paper.pdf      tests/data/long.pdf (520 pages). proj/.reader/ makes it a saved project.
#   proj/slides.pdf     tests/data/slides-16x9.pdf (8 pages, opens in Single Page)
#   bin/xdg-open, home/.local/share/applications/fake.desktop
#                       the browser, and the program for files: writes what it is asked to
#                       open to browser.log
#   home/.config/agentic-reader.conf  turns on the developer login, so the chat pane shows
#                       the input. The session bus is unreachable, so no keyring is touched.
#   fake.log            what the fake received and did
#   failures            the failed checks
#
# All runs are made even when a check fails. Pass: exit status 0, and every shot matches its
# comment in the steps files.
set -uo pipefail

[ $# -ge 1 ] || { sed -n '2,34p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
out="$1"
app="${2:-./build/app/agentic-reader}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
fix=/tmp/agentic-reader-m14.2
status=0

rm -rf "$fix" "$out/run1" "$out/run2" "$out/run3"
apps="$fix/home/.local/share/applications"
mkdir -p "$fix/proj/.reader" "$fix/bin" "$fix/home/.config" "$apps"
cp "$root/tests/data/long.pdf" "$fix/proj/paper.pdf"
cp "$root/tests/data/slides-16x9.pdf" "$fix/proj/slides.pdf"
printf '[Agent]\nUseLocalLogin=1\n' >"$fix/home/.config/agentic-reader.conf"
printf '#!/bin/sh\nexec python3 -B "%s/m14.2-gui.py" "$@"\n' "$here" >"$fix/gui"
printf '#!/bin/sh\nprintf "%%s\\n" "$1" >>%s/browser.log\n' "$fix" >"$fix/bin/xdg-open"
chmod +x "$fix/gui" "$fix/bin/xdg-open"
types="x-scheme-handler/http x-scheme-handler/https x-scheme-handler/ftp x-scheme-handler/mailto
  x-scheme-handler/file x-scheme-handler/ssh application/pdf text/html text/plain"
printf '[Desktop Entry]\nType=Application\nName=Fake\nExec=%s/bin/xdg-open %%u\nMimeType=%s\n' \
  "$fix" "$(printf '%s;' $types)" >"$apps/fake.desktop"
{ echo '[Default Applications]'; printf '%s=fake.desktop\n' $types; } >"$fix/home/.config/mimeapps.list"

run() { # n steps [pdf]
  local n="$1" steps="$2"
  shift 2
  "$root/scripts/shot.sh" -o "$out/run$n" -s "$here/$steps" -- \
    env HOME="$fix/home" PATH="$fix/bin:$PATH" DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent \
    READER_SIDECAR_CMD="python3 $here/m14.2-fake-sidecar.py" READER_FAKE_LOG="$fix/fake.log" \
    "$app" "$@" || { echo "m14.2.sh: FAIL run $n did not reach its end" >&2; status=1; }
}

echo "== run 1: every kind of link"
run 1 m14.2.steps "$fix/proj/paper.pdf"
echo "== run 2: restart, with a shorter PDF"
run 2 m14.2-restart.steps "$fix/proj/slides.pdf"
echo "== run 3: restart, with no PDF"
rm "$fix/proj/paper.pdf" "$fix/proj/slides.pdf"
run 3 m14.2-nopdf.steps

if [ -s "$fix/failures" ]; then
  echo "== failed checks" >&2
  cat "$fix/failures" >&2
  status=1
fi
[ "$status" -eq 0 ] || { echo "m14.2.sh: FAIL, see the messages above" >&2; exit 1; }
echo "m14.2.sh: all checks ok, check each shot against its comment in the steps files."
