#!/usr/bin/env bash
# M12.1 acceptance: subscription usage in the status bar, against the fake sidecar
# (tests/acceptance/m12.1-fake-sidecar.py). No Claude calls, no network.
#
# usage (from the worktree root, takes about 2.5 minutes):
#   tests/acceptance/m12.1.sh <outdir> [app]
#   e.g. tests/acceptance/m12.1.sh <repo>/.verify/m12.1/impl
#
# app defaults to ./build/app/agentic-reader. Fixture at /tmp/agentic-reader-m12.1:
#   proj/paper.pdf      tests/data/sample.pdf
#   proj/.reader/       empty, so proj is a saved project with no chats
#   home/.config/       agentic-reader.conf turns on the developer login, so the
#                       first-run banner does not replace the chat input.
#                       The session bus is unreachable, so no keyring is touched.
# The app and the fake run in US Eastern time, so a reset shown in UTC is wrong.
#
# Steps: tests/acceptance/m12.1.steps. Each shot's comment says what it must show.
# At the end this script prints the exact text each event must give, to compare
# with the shots. The reset times are relative to the run.
set -euo pipefail

[ $# -ge 1 ] || { sed -n '2,21p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
out="$1"
app="${2:-./build/app/agentic-reader}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
fix=/tmp/agentic-reader-m12.1

rm -rf "$fix"
mkdir -p "$fix/proj/.reader" "$fix/home/.config"
cp "$root/tests/data/sample.pdf" "$fix/proj/paper.pdf"
printf '[Agent]\nUseLocalLogin=1\n' >"$fix/home/.config/agentic-reader.conf"

"$root/scripts/shot.sh" -o "$out" -s "$here/m12.1.steps" -- \
  env HOME="$fix/home" DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent \
  TZ=EST5EDT,M3.2.0,M11.1.0 \
  READER_SIDECAR_CMD="python3 $here/m12.1-fake-sidecar.py" \
  READER_FAKE_LOG="$fix/expected.log" \
  "$app" "$fix/proj/paper.pdf"

echo "m12.1.sh: all shots taken, check each against its comment in m12.1.steps."
echo "m12.1.sh: the usage field must read, in this order:"
cat "$fix/expected.log"
