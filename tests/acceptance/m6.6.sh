#!/usr/bin/env bash
# M6.6 acceptance: project folders made by someone else whose .reader/ holds
# links to files outside the project. The app shows an error, stays usable, and
# changes nothing outside.
#
# usage (from the worktree root):
#   tests/acceptance/m6.6.sh <outdir> [app]
#   e.g. tests/acceptance/m6.6.sh <repo>/.verify/m6.6/impl
#
# app defaults to ./build/app/agentic-reader. Screenshots go to
#   <outdir>/chats    m6.6-chats.steps    .reader/chats is a link, open_file
#                                         leads outside. Opened as last project.
#   <outdir>/reader   m6.6-reader.steps   .reader is a link
#   <outdir>/project  m6.6-project.steps  .reader/project.json is a link
#
# Fixture, at a fixed place F=/tmp/agentic-reader-m6.6:
#   outside/      stands for the reader's own files. Its names and bytes are
#                 listed before and compared after each run.
#   <run>/        the project of the run, with paper.pdf (sample.pdf)
#   home-<run>/   a scratch HOME. The session bus is unreachable, so no keyring
#                 is touched. The fake sidecar of M6.2 answers "Echo: <text>".
#
# Pass: the script prints "m6.6.sh: all checks ok" and every shot matches the
# comment above it in the steps.
set -euo pipefail

[ $# -ge 1 ] || { sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
out="$1"
app="${2:-./build/app/agentic-reader}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
fix=/tmp/agentic-reader-m6.6
pdf="$root/tests/data/sample.pdf"
chat=11111111-2222-4333-8444-555555555555

project_json() { # open_file title
  printf '{"version":1,"open_file":"%s","files":{},"chats":[{"id":"%s","title":"%s","session_id":null,"created":"2026-01-01T00:00:00.000Z","updated":"2026-01-01T00:00:00.000Z"}]}\n' \
    "$1" "$chat" "$2"
}

# Every name under outside/, with the target of links and the bytes of files.
list_outside() {
  (cd "$fix/outside" && find . -printf '%p %y %l\n' | sort && find . -type f -print0 | sort -z | xargs -0 sha256sum)
}

rm -rf "$fix"
mkdir -p "$fix/outside/chats" "$fix/outside/reader/chats" "$fix/chats/.reader" \
  "$fix/reader" "$fix/project/.reader"
for run in chats reader project; do
  cp "$pdf" "$fix/$run/paper.pdf"
  mkdir -p "$fix/home-$run/.config"
  printf '[Agent]\nUseLocalLogin=1\n' >"$fix/home-$run/.config/agentic-reader.conf"
done
printf '[Session]\nLastProject=%s\n' "$fix/chats" >>"$fix/home-chats/.config/agentic-reader.conf"

outside="$fix/outside"
printf 'export SECRET=1\n' >"$outside/rc"
cp "$root/tests/data/twocol.pdf" "$outside/secret.pdf"
printf '{"role":"user","text":"OUTSIDE CHAT","ts":"t"}\n' >"$outside/chats/$chat.jsonl"
cp "$outside/chats/$chat.jsonl" "$outside/reader/chats/"
project_json paper.pdf "OUTSIDE TITLE" >"$outside/reader/project.json"
cp "$outside/reader/project.json" "$outside/project.json"

project_json ../outside/secret.pdf "Planted chat" >"$fix/chats/.reader/project.json"
ln -s "$outside/chats" "$fix/chats/.reader/chats"
ln -s "$outside/rc" "$fix/chats/.reader/project.json.tmp"
ln -s ../outside/reader "$fix/reader/.reader"
ln -s "$outside/project.json" "$fix/project/.reader/project.json"

list_outside >"$fix/before"
rm -rf "$out/chats" "$out/reader" "$out/project"

run() { # name [app args]
  local name="$1"
  shift
  echo "== run: $name"
  "$root/scripts/shot.sh" -o "$out/$name" -s "$here/m6.6-$name.steps" -- \
    env HOME="$fix/home-$name" DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent \
    READER_SIDECAR_CMD="$here/m6.2-fake-sidecar.sh" READER_FAKE_LOG="$fix/fake-$name.log" \
    "$app" "$@"
  list_outside >"$fix/after"
  diff "$fix/before" "$fix/after" || {
    echo "m6.6.sh: FAIL run $name changed files outside the project" >&2
    exit 1
  }
  # The message sent in the run was answered, so the app was usable.
  grep -qx prompt "$fix/fake-$name.log" || {
    echo "m6.6.sh: FAIL run $name sent no message" >&2
    exit 1
  }
}

run chats
run reader "$fix/reader/paper.pdf"
run project "$fix/project/paper.pdf"
echo "m6.6.sh: all checks ok"
