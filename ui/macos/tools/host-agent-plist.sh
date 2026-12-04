#!/usr/bin/env bash
# Prints the launch agent of the app's host service (build-app.sh puts it in
# Contents/Library/LaunchAgents/<label>.plist, the label being <bundle id>.hostd.<CDHash>).
#
#   ui/macos/tools/host-agent-plist.sh <bundle id> <support folder> <app name> <host CDHash>
#
# The app registers it with SMAppService.agent(plistName:) and the app and its
# tsugumi command start it with `launchctl kickstart` (HostAgent.swift,
# cli/src/launch.cc). launchd, not the app, is then hostd's parent, so the app
# is not the responsible process of hostd and the VM helper: macOS does not end
# them with the app, and hostd stops the VM in order when nobody uses it
# (docs/design/VMStoreHealth.md). Nothing starts it at login (no RunAtLoad).
# hostd derives its paths from the bundle and from
# ~/Library/Application Support/<support folder> (hostd/src/main.cc,
# --launch-agent). ExitTimeOut leaves the guest time to sync its disks when
# launchd stops the job (logout, the update's unregistering).
set -euo pipefail
[ $# = 4 ] || { sed -n '5s/^# \{0,1\}//p' "$0" >&2; exit 2; }
bundle_id=$1 folder=$2 name=$3
[[ $4 =~ ^[[:xdigit:]]{40}$ ]] || { echo "Expected a 20-byte host CDHash" >&2; exit 2; }
digest=$(python3 -c 'import base64, sys; print(base64.b64encode(bytes.fromhex(sys.argv[1])).decode("ascii"))' "$4")
escape() { printf '%s' "$1" | sed -e 's/&/\&amp;/g' -e 's/</\&lt;/g' -e 's/>/\&gt;/g'; }
cat <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key><string>$(escape "$bundle_id").hostd.$4</string>
  <key>BundleProgram</key><string>Contents/MacOS/tsugumi-hostd</string>
  <key>SpawnConstraint</key><dict><key>cdhash</key><data>$digest</data></dict>
  <key>ProgramArguments</key>
  <array>
    <string>tsugumi-hostd</string>
    <string>--launch-agent</string><string>$(escape "$folder")</string>
    <string>--application-name</string><string>$(escape "$name")</string>
  </array>
  <key>AssociatedBundleIdentifiers</key><array><string>$(escape "$bundle_id")</string></array>
  <key>ProcessType</key><string>Interactive</string>
  <key>ExitTimeOut</key><integer>120</integer>
</dict>
</plist>
PLIST
