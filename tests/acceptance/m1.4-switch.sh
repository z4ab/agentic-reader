#!/usr/bin/env bash
# M1.4 acceptance: from a project to a folder whose name is not valid text and back
# (Linux), with a reply running at the switch. The sidecar cannot be told of that folder,
# so the app restarts it. Steps in tests/acceptance/m1.4-switch.steps, the sidecar is
# tests/acceptance/m1.4-fake-sidecar.py. No Claude calls, no network.
#
# usage (from the repo root, needs cc and libX11):
#   tests/acceptance/m1.4-switch.sh <outdir> [app]
#
# app defaults to ./build/app/agentic-reader. Fixtures are in /tmp/agentic-reader-m1.4s.
# The run ends with Ctrl+Q, so shot.sh stops with "app exited during step: ...". That is
# expected; this script checks that the last shot exists.
set -euo pipefail

[ $# -ge 1 ] || { sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
out="$1"
app="${2:-./build/app/agentic-reader}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
fix=/tmp/agentic-reader-m1.4s
pdf="$root/tests/data/sample.pdf"

rm -rf "$fix"
rm -f "$out"/[0-9][0-9]-*.png
mkdir -p "$fix/A/.reader" "$fix/"$'bad \xff' "$fix/"$'bad2 \xff' "$fix/home/.config"
cp "$pdf" "$fix/A/paper.pdf"
cp "$pdf" "$fix/A/"$'x \xff.pdf'
ln -s $'bad \xff' "$fix/bad"
ln -s $'bad2 \xff' "$fix/bad2"
ln -s $'A/x \xff.pdf' "$fix/badpdf"
printf '[Agent]\nUseLocalLogin=1\n' >"$fix/home/.config/agentic-reader.conf"
cc -O2 -o "$fix/xdnd-drop" "$here/xdnd_drop.c" -lX11

"$root/scripts/shot.sh" -o "$out" -s "$here/m1.4-switch.steps" -- \
  env HOME="$fix/home" DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent \
  READER_SIDECAR_CMD="python3 $here/m1.4-fake-sidecar.py" READER_FAKE_LOG="$fix/fake.log" \
  "$app" "$fix/A/paper.pdf" || true
ls "$out"/*-file-named.png >/dev/null 2>&1 \
  || { echo "m1.4-switch.sh: FAIL the run did not reach its last shot" >&2; exit 1; }

python3 -I - "$fix" <<'PY'
import json, pathlib, sys

fix = pathlib.Path(sys.argv[1])
log = [json.loads(line) for line in (fix / "fake.log").read_text().splitlines()]
failed = False


def check(ok, what):
    global failed
    failed = failed or not ok
    print(("ok   " if ok else "FAIL ") + what)


errors = [m["kind"] for m in log if m.get("fake") == "error"]
check(not errors, f"the sidecar sent no error: {errors}")
# One at the start and one for each way from A to a bad folder, none from bad to bad2.
runs = "".join("|" if m.get("fake") == "start" else "p" if m.get("type") == "open_project" else ""
               for m in log)
check(runs == "|p|p|p", f"3 sidecars, each told of one project: {runs}")
check({m["path"] for m in log if m.get("type") == "open_project"} == {str(fix / "A")},
      "only A was opened")
check(sum(m.get("fake") == "eof" for m in log) == 3, "each sidecar was closed, none crashed")
prompts = [m["text"] for m in log if m.get("type") == "prompt"]
check(prompts == ["HOLD one", "OKAY two"], f"each prompt was sent once: {prompts}")

chats = list((fix / "A" / ".reader" / "chats").glob("*.jsonl"))
lines = [json.loads(line) for chat in chats for line in chat.read_text().splitlines()]
got = [(m["role"], m["text"].strip(), m.get("incomplete", False)) for m in lines]
want = [("user", "HOLD one", False), ("assistant", "Part of HOLD.", True),
        ("user", "OKAY two", False), ("assistant", "Part of OKAY.", False)]
check(got == want, f"A has both prompts and replies: {got}")
sys.exit(failed)
PY
echo "m1.4-switch.sh: all checks passed, check each shot against its comment in the steps"
