#!/usr/bin/env bash
# M13.5 acceptance: a crash leaves a chat usable and offers Retry, two in a row also
# offer "Continue in new chat", and only session_missing marks a chat "(cannot
# resume)". Three app sessions share one scratch HOME and one project and talk to a
# fake sidecar (tests/acceptance/m13.5-fake-sidecar.py). No Claude calls, no network.
#
# usage (from the worktree root, takes about 4 minutes):
#   tests/acceptance/m13.5.sh <outdir> [app]
#   e.g. tests/acceptance/m13.5.sh <repo>/.verify/m13.5/impl
#
# app defaults to ./build/app/agentic-reader. Screenshots go to
#   <outdir>/run1  tests/acceptance/m13.5.steps          a crash in a new chat, and
#                  the chats of run 2
#   <outdir>/run2  tests/acceptance/m13.5-restart.steps  failures in saved chats
#   <outdir>/run3  tests/acceptance/m13.5-switch.steps   two events of one crash, and
#                  a project switch
#
# Fixture at /tmp/agentic-reader-m13.5:
#   proj/paper.pdf, other/paper.pdf   tests/data/sample.pdf
#   proj/.reader/, other/.reader/     empty, so both are saved projects
#   home/.config/agentic-reader.conf  turns on the developer login, so the
#                       first-run banner does not replace the chat input.
#                       The session bus is unreachable, so no keyring is touched.
#   fake-state.json     how often the fake got each prompt
#   fake-run<N>.log     what the fake received and did in run N
#
# Every run ends with Ctrl+Q. shot.sh then stops with "app exited during
# step: ..." and status 1. That is the expected end; this script checks that the
# run's last shot exists.
#
# After each run tests/acceptance/m13.5-check.py compares the fake's log and the saved
# chats with the plan. All runs are made even when a check fails. Pass: exit status 0,
# and every shot matches its comment in the steps files.
set -euo pipefail

[ $# -ge 1 ] || { sed -n '2,35p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
out="$1"
app="${2:-./build/app/agentic-reader}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
fix=/tmp/agentic-reader-m13.5
status=0

rm -rf "$fix" "$out/run1" "$out/run2" "$out/run3"
mkdir -p "$fix/proj/.reader" "$fix/other/.reader" "$fix/home/.config"
cp "$root/tests/data/sample.pdf" "$fix/proj/paper.pdf"
cp "$root/tests/data/sample.pdf" "$fix/other/paper.pdf"
printf '[Agent]\nUseLocalLogin=1\n' >"$fix/home/.config/agentic-reader.conf"

run() { # n steps last-shot
  local n="$1" steps="$2" last="$3"
  "$root/scripts/shot.sh" -o "$out/run$n" -s "$here/$steps" -- \
    env HOME="$fix/home" DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent \
    READER_SIDECAR_CMD="python3 $here/m13.5-fake-sidecar.py" \
    READER_FAKE_LOG="$fix/fake-run$n.log" READER_FAKE_STATE="$fix/fake-state.json" \
    "$app" "$fix/proj/paper.pdf" || true
  if ! ls "$out/run$n"/*-"$last".png >/dev/null 2>&1; then
    echo "m13.5.sh: FAIL run $n did not reach its last shot ($last)" >&2
    exit 1
  fi
  python3 -I "$here/m13.5-check.py" "run$n" "$fix" || status=1
}

echo "== run 1: a crash in a new chat"
run 1 m13.5.steps chats-ready
echo "== run 2: failures in saved chats after a restart"
run 2 m13.5-restart.steps retry-found-no-session
echo "== run 3: two events of one crash, project switch"
run 3 m13.5-switch.steps after-project-switch

[ "$status" -eq 0 ] || { echo "m13.5.sh: FAIL, see the m13.5-check lines above" >&2; exit 1; }
echo "m13.5.sh: all checks ok, check each shot against its comment in the steps files."
