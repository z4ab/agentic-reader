#!/usr/bin/env bash
# M8.2 acceptance: the installed Flatpak, headless, with a fresh home. No
# Claude calls. A chat with the live API is a separate, later check.
#
# usage (from the worktree root, after `flatpak-builder --user --install`):
#   tests/acceptance/m8.2.sh <outdir> [app-id]
#   e.g. tests/acceptance/m8.2.sh <repo>/.verify/m8.2/impl
#
# app-id defaults to io.github.zaid.AgenticReader. FLATPAK_USER_DIR is honoured
# when the app is installed somewhere other than ~/.local/share/flatpak.
# Needs flatpak, dbus, gnome-keyring, libsecret-tools and what shot.sh needs.
#
# Fixture, made afresh at /tmp/agentic-reader-m8.2:
#   home/               HOME of every sandbox here. Empty but for the project.
#   home/Papers/        sample.pdf, the project the steps open
#   run/                XDG_RUNTIME_DIR
# A private session bus runs a private keyring with a throwaway password, so the
# user's own keyring is never touched. The key typed is fake.
#
# Checks, in order:
#   1. The installed permissions are the five finish args. The desktop entry,
#      the icon and the metainfo are exported.
#   2. In the sandbox: pdftoppm from /app/bin renders a page of a PDF in the
#      home folder, the packaged sidecar says `ready`, and its bundled CLI
#      still is the CLI (stripping it leaves a bare JavaScript runtime).
#   3. Run 1 (m8.2.steps): opens the project, saves a key. During the run the
#      app has started /app/lib/agentic-reader/reader-sidecar/reader-sidecar and
#      pdftoppm is on that process's PATH.
#   4. The project was written to the real folder in home. The key is in the
#      keyring and in no file under home, in plain text.
#   5. Run 2 (m8.2-restart.steps): a new sandbox with the same home has the
#      project and the key.
# Pass: every check prints "ok", and every shot matches the comment above it in
# the steps files.
#
# Choices where the spec is silent, each with its reason:
#   - The bus addresses are passed on by hand, because shot.sh cleans the
#     environment. Flatpak also wants a system bus. A container has none, so
#     the private session bus stands in for it there.
#   - `m8.2.sh --in-session` and `--check-sidecar` are for this script and the
#     steps file only. They keep the check in one file.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
fix=/tmp/agentic-reader-m8.2
key=sk-ant-test-FAKEKEY0123456789
sidecar=/app/lib/agentic-reader/reader-sidecar/reader-sidecar
cli=/app/lib/agentic-reader/reader-sidecar/_internal/claude_agent_sdk/_bundled/claude

fail() {
  echo "m8.2.sh: FAIL $*" >&2
  exit 1
}

ok() {
  echo "m8.2.sh: ok, $*"
}

# Called from the steps while the app runs. The sandbox's processes are visible
# in the host's /proc.
if [ "${1:-}" = "--check-sidecar" ]; then
  for proc in /proc/[0-9]*; do
    # The link holds the resolved path, whatever way the app spelled it.
    [ "$(readlink "$proc/exe" 2>/dev/null)" = "$sidecar" ] || continue
    path="$(tr '\0' '\n' <"$proc/environ" | sed -n 's/^PATH=//p')"
    IFS=: read -r -a dirs <<<"$path"
    for dir in "${dirs[@]}"; do
      [ -x "$proc/root$dir/pdftoppm" ] && { ok "sidecar runs, pdftoppm is in $dir on its PATH"; exit 0; }
    done
    fail "no pdftoppm on the sidecar's PATH ($path)"
  done
  fail "no process runs $sidecar"
fi

in_session=""
if [ "${1:-}" = "--in-session" ]; then
  in_session=1
  shift
fi
[ $# -ge 1 ] || { sed -n '2,31p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
out="$1"
id="${2:-io.github.zaid.AgenticReader}"

if [ -z "$in_session" ]; then
  for tool in flatpak dbus-run-session gnome-keyring-daemon secret-tool gdbus; do
    command -v "$tool" >/dev/null || { echo "m8.2.sh: $tool not found" >&2; exit 2; }
  done
  # Set before HOME changes, or flatpak looks for the app in the fresh home.
  export FLATPAK_USER_DIR="${FLATPAK_USER_DIR:-${XDG_DATA_HOME:-$HOME/.local/share}/flatpak}"
  flatpak info "$id" >/dev/null || fail "$id is not installed"
  rm -rf "$fix"
  mkdir -p "$fix/home/Papers" "$out"
  mkdir -m 700 "$fix/run"
  cp "$root/tests/data/sample.pdf" "$fix/home/Papers/sample.pdf"
  unset XDG_CONFIG_HOME XDG_DATA_HOME XDG_CACHE_HOME XDG_STATE_HOME
  unset DISPLAY WAYLAND_DISPLAY READER_SIDECAR_CMD
  export HOME="$fix/home" XDG_RUNTIME_DIR="$fix/run"
  exec dbus-run-session -- "$here/m8.2.sh" --in-session "$out" "$id"
fi

if [ -S /run/dbus/system_bus_socket ]; then
  system_bus="${DBUS_SYSTEM_BUS_ADDRESS:-unix:path=/run/dbus/system_bus_socket}"
else
  system_bus="$DBUS_SESSION_BUS_ADDRESS"
fi
export DBUS_SYSTEM_BUS_ADDRESS="$system_bus"

keyring_items() {
  gdbus call --session --dest org.freedesktop.secrets --object-path /org/freedesktop/secrets \
    --method org.freedesktop.Secret.Service.SearchItems '{}' \
    | { grep -o '/org/freedesktop/secrets/collection/[A-Za-z0-9_/]*' || true; } | wc -l
}

echo "== 1. what is installed"
permissions="$(flatpak info --show-permissions "$id")"
has() { # section key, then the exact set of values
  local section="$1" name="$2" want got
  shift 2
  want="$(printf '%s\n' "$@" | sort)"
  got="$(printf '%s\n' "$permissions" \
    | awk -v s="[$section]" -v k="$name=" '$0 ~ /^\[/ { on = ($0 == s) } on && index($0, k) == 1 { print substr($0, length(k) + 1) }' \
    | tr ';' '\n' | sed '/^$/d' | sort)"
  [ "$got" = "$want" ] || fail "[$section] $name is: ${got//$'\n'/ }, expected: ${want//$'\n'/ }"
}
# `--socket=fallback-x11` is stored as "x11" plus "fallback-x11" by some versions.
permissions="$(printf '%s\n' "$permissions" | sed '/^sockets=/s/=x11;/=/; /^sockets=/s/;x11;/;/')"
has Context shared network
has Context sockets wayland fallback-x11
has Context filesystems home
has "Session Bus Policy" org.freedesktop.secrets talk
ok "permissions"
location="$(flatpak info --show-location "$id")"
desktop="$location/export/share/applications/$id.desktop"
grep -q '^MimeType=application/pdf;' "$desktop" || fail "$desktop is missing or has no PDF MIME type"
[ -n "$(find "$location/export/share/icons" -name "$id.*" 2>/dev/null)" ] || fail "no exported icon"
[ -f "$location/files/share/metainfo/$id.metainfo.xml" ] || fail "no metainfo"
ok "desktop entry, icon, metainfo"

echo "== 2. inside the sandbox"
sandbox() {
  flatpak run --command=sh "$id" -c "$@"
}
[ "$(sandbox 'command -v pdftoppm' 2>/dev/null)" = /app/bin/pdftoppm ] || fail "pdftoppm is not /app/bin/pdftoppm"
# As the CLI calls it.
sandbox 'pdftoppm -v && pdftoppm -jpeg -r 100 -f 1 -l 1 "$HOME/Papers/sample.pdf" "$HOME/page"' >"$out/pdftoppm.log" 2>&1 \
  || { cat "$out/pdftoppm.log" >&2; fail "pdftoppm does not run"; }
file "$fix"/home/page*.jpg | grep -q 'JPEG image data' || fail "pdftoppm wrote no JPEG"
mv "$fix"/home/page*.jpg "$out/pdftoppm-page.jpg"
ok "pdftoppm renders a page"
ready="$(sandbox "$sidecar </dev/null" 2>"$out/sidecar.log" | head -n 1)" || true
[[ "$ready" == '{"type":"ready"'* ]] || { tail -n 20 "$out/sidecar.log" >&2; fail "the sidecar said '$ready'"; }
ok "sidecar says $ready"
version="$(sandbox "$cli --version" 2>/dev/null)" || true
[[ "$version" =~ ^[0-9.]+\ \(Claude\ Code\)$ ]] || fail "the bundled CLI says '$version'. Was it stripped?"
ok "bundled CLI $version"

echo "== 3. run 1: open a project, save a key"
printf 'throwaway' | gnome-keyring-daemon --unlock --components=secrets >/dev/null 2>"$out/keyring.log"
gdbus wait --session --timeout 10 org.freedesktop.secrets || fail "the keyring did not start"
keyring_pid="$(gdbus call --session --dest org.freedesktop.DBus --object-path /org/freedesktop/DBus \
  --method org.freedesktop.DBus.GetConnectionUnixProcessID org.freedesktop.secrets | grep -o '[0-9]*,' | tr -d ,)"
trap 'kill "$keyring_pid" 2>/dev/null || true' EXIT
[ "$(keyring_items)" -eq 0 ] || fail "the private keyring is not empty"
rm -rf "$out/run1" "$out/run2"
gui() { # name steps
  "$root/scripts/shot.sh" -t 60 -o "$out/$1" -s "$here/$2" -- \
    env DBUS_SYSTEM_BUS_ADDRESS="$system_bus" FLATPAK_USER_DIR="$FLATPAK_USER_DIR" flatpak run "$id"
}
cd "$root"
gui run1 m8.2.steps || fail "run 1 stopped early"

echo "== 4. what run 1 left"
[ -s "$fix/home/Papers/.reader/project.json" ] || fail "no project.json in the real project folder"
ok "the project is in home/Papers/.reader"
[ "$(keyring_items)" -ge 1 ] || fail "the key is not in the keyring"
if grep -rlF -- "$key" "$fix/home" "$out" >&2; then
  fail "the key is in the files above, in plain text"
fi
ok "the key is in the keyring only"

echo "== 5. run 2: a new sandbox, the same home"
gui run2 m8.2-restart.steps || fail "run 2 stopped early"
echo "m8.2.sh: all checks ok. Check each shot against its comment in m8.2.steps and m8.2-restart.steps"
