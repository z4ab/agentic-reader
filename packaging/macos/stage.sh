#!/bin/bash
# Collects the built app and pdftoppm in "build-macos/Agentic Reader.app". Run it after the CMake
# build. The sidecar folder then goes to Contents/Resources/reader-sidecar, beside the tools folder.
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
app="$root/build-macos/Agentic Reader.app"
tools="$app/Contents/Resources/reader-sidecar/tools"

rm -rf "$root/build-macos"
mkdir "$root/build-macos"
cp -R "$root/build/app/agentic-reader.app" "$app"
mkdir -p "$tools"
cp "$root/build/vcpkg_installed/arm64-osx/tools/poppler/pdftoppm" "$tools/"

# vcpkg links its libraries statically, so nothing goes to Contents/Frameworks.
missing=0
for program in "$app/Contents/MacOS/agentic-reader" "$tools/pdftoppm"; do
  libraries=$(otool -L "$program" | sed -n 's/^[[:space:]]\{1,\}\(.*\) (compatibility version.*/\1/p')
  [ -n "$libraries" ] || { echo "stage.sh: otool lists no libraries of $program" >&2; exit 1; }
  while IFS= read -r library; do
    case "$library" in
      /usr/lib/* | /System/*) ;;
      *)
        echo "stage.sh: ${program##*/} needs $library, which macOS does not have" >&2
        missing=1
        ;;
    esac
  done <<< "$libraries"
done
exit "$missing"
