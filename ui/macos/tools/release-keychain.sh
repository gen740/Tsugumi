#!/usr/bin/env bash
# Import only into the disposable keychain on the GitHub-hosted runner.
set -euo pipefail
umask 077
: "${APPLE_CERTIFICATE_P12_BASE64:?Missing Developer ID certificate}"
: "${APPLE_CERTIFICATE_PASSWORD:?Missing P12 password}"
: "${TSUGUMI_RELEASE_KEYCHAIN:?Missing temporary keychain path}"
certificate=$(mktemp "$RUNNER_TEMP/tsugumi.XXXXXXXX")
trap 'rm -f "$certificate"' EXIT
printf '%s' "$APPLE_CERTIFICATE_P12_BASE64" | /usr/bin/base64 -D > "$certificate"
unset APPLE_CERTIFICATE_P12_BASE64
password=$(openssl rand -hex 32)
security create-keychain -p "$password" "$TSUGUMI_RELEASE_KEYCHAIN"
security set-keychain-settings -lut 14400 "$TSUGUMI_RELEASE_KEYCHAIN"
security unlock-keychain -p "$password" "$TSUGUMI_RELEASE_KEYCHAIN"
security import "$certificate" -f pkcs12 -k "$TSUGUMI_RELEASE_KEYCHAIN" \
  -P "$APPLE_CERTIFICATE_PASSWORD" -T /usr/bin/codesign
unset APPLE_CERTIFICATE_PASSWORD
security set-key-partition-list -S apple-tool:,apple:,codesign: -s -k "$password" "$TSUGUMI_RELEASE_KEYCHAIN" >/dev/null
source "$(dirname "$0")/signing.sh"
configure_signing release
