#!/usr/bin/env bash
# Run from the repository root after checking the release app and extracting
# the distributed CLI into dist/check. Never publish the submission archives.
set -euo pipefail
: "${APPLE_NOTARY_KEY_ID:?Missing App Store Connect key ID}"
: "${APPLE_NOTARY_ISSUER_ID:?Missing App Store Connect issuer ID}"
: "${APPLE_NOTARY_KEY_P8:?Missing App Store Connect team API key}"
source "$(dirname "$0")/signing.sh"
configure_signing release
work=$(mktemp -d "$RUNNER_TEMP/tsugumi-notary.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
key="$work/AuthKey.p8"
(umask 077; printf '%s\n' "$APPLE_NOTARY_KEY_P8" > "$key")
unset APPLE_NOTARY_KEY_P8
auth=(--key "$key" --key-id "$APPLE_NOTARY_KEY_ID" --issuer "$APPLE_NOTARY_ISSUER_ID")

notarize() {
  local file=$1 result="$work/result.json" id status
  echo "Submitting ${file##*/}"
  xcrun notarytool submit "$file" "${auth[@]}" --wait --timeout 60m --output-format json > "$result" || {
    cat "$result" >&2
    return 1
  }
  id=$(plutil -extract id raw -o - "$result")
  status=$(plutil -extract status raw -o - "$result")
  echo "Submission $id: $status"
  if [[ $status != Accepted ]]; then
    xcrun notarytool log "$id" "${auth[@]}" >&2
    return 1
  fi
}

app=dist/Tsugumi.app
dmg=dist/Tsugumi.dmg
# A ZIP cannot carry its own ticket. Staple the app before creating both
# user-facing containers, then compute the updater checksum from the final ZIP.
ditto -c -k --sequesterRsrc --keepParent "$app" "$work/app.zip"
notarize "$work/app.zip"
xcrun stapler staple "$app"
xcrun stapler validate "$app"
codesign --verify --deep --strict "$app"
spctl --assess --type execute --verbose "$app"
(cd dist && ditto -c -k --sequesterRsrc --keepParent Tsugumi.app Tsugumi.zip &&
  shasum -a 256 Tsugumi.zip > Tsugumi.zip.sha256)

mkdir "$work/dmg"
ditto "$app" "$work/dmg/Tsugumi.app"
ln -s /Applications "$work/dmg/Applications"
hdiutil create -volname Tsugumi -srcfolder "$work/dmg" -ov -format UDZO "$dmg"
sign_disk_image "$dmg"
notarize "$dmg"
xcrun stapler staple "$dmg"
xcrun stapler validate "$dmg"
codesign --verify --strict "$dmg"
spctl --assess --type open --context context:primary-signature --verbose "$dmg"

# The service accepts ZIP, not tar.gz. Submit the exact unpacked CLI payload.
# Standalone tools obtain their tickets online by code hash.
ditto -c -k --keepParent dist/check/tsugumi "$work/cli.zip"
notarize "$work/cli.zip"
