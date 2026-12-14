#!/usr/bin/env bash
# Run from the repository root after checking the release app and extracting
# the distributed CLI into dist/check. Never publish the submission archives.
set -euo pipefail
: "${APPLE_ID:?Missing Apple Account email}"
: "${APPLE_APP_SPECIFIC_PASSWORD:?Missing app-specific password}"
: "${TSUGUMI_RELEASE_KEYCHAIN:?Missing temporary keychain path}"
source "$(dirname "$0")/signing.sh"
configure_signing release
work=$(mktemp -d "$RUNNER_TEMP/tsugumi-notary.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
# Validate once and use the job's disposable keychain for all submissions.
xcrun notarytool store-credentials tsugumi-release --keychain "$TSUGUMI_RELEASE_KEYCHAIN" \
  --apple-id "$APPLE_ID" --team-id "$APPLE_TEAM_ID" --password "$APPLE_APP_SPECIFIC_PASSWORD"
unset APPLE_ID APPLE_APP_SPECIFIC_PASSWORD
auth=(--keychain-profile tsugumi-release --keychain "$TSUGUMI_RELEASE_KEYCHAIN")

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
