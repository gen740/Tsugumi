# shellcheck shell=bash
# Sourced by both macOS packagers after stripping and before computing the
# launch agent's CDHash. A release never falls back to the developer's key.
configure_signing() {
  signing_args=(--force --sign "${TSUGUMI_CODESIGN_IDENTITY:--}")
  if [[ $1 == release ]]; then
    [[ ${APPLE_TEAM_ID:-} =~ ^[A-Z0-9]{10}$ ]] || { echo 'Expected APPLE_TEAM_ID' >&2; return 1; }
    local release_identity
    local query=(find-identity -v -p codesigning)
    if [[ -n ${TSUGUMI_RELEASE_KEYCHAIN:-} ]]; then
      query+=("$TSUGUMI_RELEASE_KEYCHAIN")
    fi
    release_identity=$(security "${query[@]}" |
      awk -v team="$APPLE_TEAM_ID" '/"Developer ID Application: / && index($0, "(" team ")\"") {print $2}')
    [[ $release_identity =~ ^[[:xdigit:]]{40}$ ]] || {
      echo 'Expected exactly one valid Developer ID Application identity for APPLE_TEAM_ID' >&2
      return 1
    }
    signing_args=(--force --sign "$release_identity" --timestamp)
    if [[ -n ${TSUGUMI_RELEASE_KEYCHAIN:-} ]]; then
      signing_args+=(--keychain "$TSUGUMI_RELEASE_KEYCHAIN")
    fi
    disk_image_args=("${signing_args[@]}")
    signing_args+=(--options runtime)
  fi
}

sign_disk_image() {
  codesign "${disk_image_args[@]}" "$1"
}

sign_code() {
  codesign "${signing_args[@]}" "$@"
}

# Exercise dyld after signing, before publishing a broken cache helper.
check_signed_cache() {
  local state
  state=$(mktemp -d)
  "$1" usage --state-dir "$state" --json >/dev/null
  rmdir "$state"
}
