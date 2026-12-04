"""The Mac app's launch agent for hostd (ui/macos/tools/host-agent-plist.sh)."""
from pathlib import Path
import plistlib
import re
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "ui/macos/tools/host-agent-plist.sh"


CDHASH = "0123456789abcdef" * 2 + "01234567"


def agent(*args):
    out = subprocess.run([str(SCRIPT), *args, CDHASH], check=True, capture_output=True).stdout
    return plistlib.loads(out)


@pytest.mark.parametrize("bundle_id, folder, name", [
    ("app.tsugumi.Tsugumi", "Tsugumi", "Tsugumi"),
    ("app.tsugumi.Tsugumi.dev", "Tsugumi-dev", "Tsugumi Dev"),
])
def test_each_channel_has_its_own_agent_and_state(bundle_id, folder, name):
    plist = agent(bundle_id, folder, name)
    assert plist["Label"] == bundle_id + ".hostd." + CDHASH
    assert plist["SpawnConstraint"] == {"cdhash": bytes.fromhex(CDHASH)}
    # launchd resolves the program inside the bundle that registered it.
    assert plist["BundleProgram"] == "Contents/MacOS/tsugumi-hostd"
    assert plist["ProgramArguments"] == ["tsugumi-hostd", "--launch-agent", folder, "--application-name", name]
    assert plist["AssociatedBundleIdentifiers"] == [bundle_id]
    # Started on demand by a client (launchctl kickstart), never at login,
    # and never restarted after it ended itself once nobody used it.
    assert "RunAtLoad" not in plist and "KeepAlive" not in plist
    # Enough for the guest's orderly shutdown when launchd stops the job.
    assert plist["ExitTimeOut"] >= 60


def test_names_are_escaped():
    assert agent("a.b", "F", "A & <B>")["ProgramArguments"][-1] == "A & <B>"


def test_the_app_carries_the_agent_and_names_it():
    build = (ROOT / "ui/macos/build-app.sh").read_text()
    assert re.search(r'host_agent="\$bundle_id\.hostd\.\$host_cdhash"', build)
    assert 'Contents/Library/LaunchAgents/$host_agent.plist' in build
    assert "<key>TsugumiHostAgent</key><string>$host_agent</string>" in build
