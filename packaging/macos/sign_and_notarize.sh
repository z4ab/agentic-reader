#!/bin/bash
# Signs the app in place and packs it into a .dmg, replacing an older one.
#
# usage: packaging/macos/sign_and_notarize.sh APP DMG
#
# Without credentials the signature is ad hoc: the app runs on this Mac, and other Macs warn about
# a download. With them the app and the .dmg are signed and notarized. All five or none:
#   MACOS_CERT_P12         the "Developer ID Application" certificate and its key, a .p12 in base64
#   MACOS_CERT_PASSWORD    the password of that file
#   MACOS_NOTARY_KEY       an App Store Connect API key, the .p8 file in base64
#   MACOS_NOTARY_KEY_ID    its key ID
#   MACOS_NOTARY_ISSUER    its issuer ID
set -euo pipefail

fail() {
  echo "sign_and_notarize.sh: $1" >&2
  exit 1
}

[ $# -eq 2 ] || fail "usage: sign_and_notarize.sh APP DMG"
app="${1%/}"
dmg="$2"
# An older .dmg must not be taken for the result of a run that fails.
rm -f "$dmg"
[ -d "$app" ] || fail "$app is not a folder"
entitlements="$(cd "$(dirname "$0")" && pwd)/entitlements.plist"
sidecar="$app/Contents/Resources/reader-sidecar"
cli="$sidecar/_internal/claude_agent_sdk/_bundled/claude"

signed=""
missing=""
for name in MACOS_CERT_P12 MACOS_CERT_PASSWORD MACOS_NOTARY_KEY MACOS_NOTARY_KEY_ID MACOS_NOTARY_ISSUER; do
  if [ -n "${!name:-}" ]; then signed=yes; else missing="$missing $name"; fi
done
[ -z "$signed" ] || [ -z "$missing" ] || fail "signing needs all five credentials. Missing:$missing"

# The Claude CLI keeps the signature it came with, which has the rights it needs.
[ -f "$cli" ] || fail "$cli is missing"
# Only a Developer ID certificate has this field. codesign reads -R=TEXT as a requirement, and
# refuses a second = before it.
developer_id='anchor apple generic and certificate leaf[field.1.2.840.113635.100.6.1.13] exists'
codesign --verify --strict "$cli" || fail "the signature of $cli is not valid"
codesign --verify --strict -R="$developer_id" "$cli" || fail "$cli has no Developer ID signature"
details=$(codesign -dvv "$cli" 2>&1) || fail "cannot read the signature of $cli"
grep -Eq '^CodeDirectory .*flags=0x[0-9a-f]+\([a-z,-]*runtime' <<< "$details" \
  || fail "$cli does not use the hardened runtime"
grep -Eq '^TeamIdentifier=[A-Z0-9]+$' <<< "$details" || fail "the signature of $cli names no team"

work=$(mktemp -d "${TMPDIR:-/tmp}/sign.XXXXXX")
keychain=""
finish() {
  local status=$?
  # This also takes it off the user's list of keychains.
  [ -z "$keychain" ] || security delete-keychain "$keychain" || true
  rm -rf "$work"
  # A .dmg without its ticket must not be taken for a good one.
  [ "$status" -eq 0 ] || rm -f "$dmg"
}
trap finish EXIT
trap 'exit 1' HUP INT TERM

identity="-"
if [ -n "$signed" ]; then
  printf '%s' "$MACOS_CERT_P12" | base64 --decode > "$work/cert.p12"
  printf '%s' "$MACOS_NOTARY_KEY" | base64 --decode > "$work/notary.p8"

  keychain="$work/sign.keychain-db"
  password=$(od -An -N16 -tx1 /dev/urandom | tr -d ' \n')
  security create-keychain -p "$password" "$keychain"
  # Without this it locks itself after some minutes.
  security set-keychain-settings "$keychain"
  security unlock-keychain -p "$password" "$keychain"
  security import "$work/cert.p12" -k "$keychain" -f pkcs12 -P "$MACOS_CERT_PASSWORD" -T /usr/bin/codesign
  # Without this macOS asks the user before codesign may use the key.
  security set-key-partition-list -S apple-tool:,apple: -s -k "$password" "$keychain" > /dev/null
  # codesign looks only in the keychains on this list.
  keychains=("$keychain")
  security list-keychains -d user > "$work/keychains"
  while IFS= read -r line; do
    line="${line#*\"}"
    keychains+=("${line%\"*}")
  done < "$work/keychains"
  security list-keychains -d user -s "${keychains[@]}"
  security find-identity -v -p codesigning "$keychain" > "$work/identities"
  identity=$(sed -n 's/^ *[0-9]*) \([0-9A-F]\{40\}\) "Developer ID Application: .*/\1/p' "$work/identities" | head -n 1)
  [ -n "$identity" ] || fail "MACOS_CERT_P12 holds no valid \"Developer ID Application\" certificate"
fi

# The hardened runtime also with an ad hoc signature, so that a missing entitlement shows early.
sign=(codesign --force --sign "$identity" --options runtime)
[ -z "$signed" ] || sign+=(--timestamp)

# codesign refuses some extended attributes, and needs to change the files.
chmod -R u+w "$app"
xattr -cr "$app"

# --deep would skip Contents/Resources. The deepest files come first, so that a framework's
# program, which seals its framework, comes after the libraries inside.
find "$app" -type f | awk -F/ '{ print NF "\t" $0 }' | sort -rn | cut -f 2- > "$work/files"
while IFS= read -r path; do
  # The app's own program is signed with the app.
  case "$path" in "$cli" | "$app/Contents/MacOS/agentic-reader") continue ;; esac
  kind=$(file -b "$path")
  case "$kind" in Mach-O*) ;; *) continue ;; esac
  if [ "$path" = "$sidecar/reader-sidecar" ]; then
    # Its Python library has another team, or none.
    "${sign[@]}" --entitlements "$entitlements" "$path"
  else
    "${sign[@]}" "$path"
  fi
done < "$work/files"
"${sign[@]}" "$app"
codesign --verify --strict "$app"

mkdir "$work/dmg"
ditto "$app" "$work/dmg/${app##*/}"
ln -s /Applications "$work/dmg/Applications"
mkdir -p "$(dirname "$dmg")"
# macOS sometimes still scans the new files, and hdiutil then fails with "Resource busy".
for try in 1 2 3; do
  if hdiutil create -volname "Agentic Reader" -srcfolder "$work/dmg" -format UDZO -ov "$dmg"; then
    break
  fi
  [ "$try" -lt 3 ] || fail "hdiutil cannot make $dmg"
  sleep 5
done
[ -n "$signed" ] || exit 0

codesign --force --sign "$identity" --timestamp "$dmg"
notary=(--key "$work/notary.p8" --key-id "$MACOS_NOTARY_KEY_ID" --issuer "$MACOS_NOTARY_ISSUER")
# notarytool can exit 0 for a refused upload, so the status decides.
xcrun notarytool submit "$dmg" "${notary[@]}" --wait --timeout 30m --output-format json > "$work/notary.json" || true
cat "$work/notary.json"
answer() { sed -n "s/.*\"$1\" *: *\"\([^\"]*\)\".*/\1/p" "$work/notary.json" | head -n 1; }
if [ "$(answer status)" != Accepted ]; then
  id=$(answer id)
  [ -z "$id" ] || xcrun notarytool log "$id" "${notary[@]}" || true
  fail "Apple did not notarize $dmg"
fi
xcrun stapler staple "$dmg"
