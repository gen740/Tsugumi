"""Run the release scripts with synthetic identities and notary responses."""
import os
from pathlib import Path
import subprocess

import pytest

TOOLS = Path(__file__).resolve().parents[2] / "ui/macos/tools"
TEAM = "ABC1234567"
SHA = "A" * 40
IDENTITY = f'  1) {SHA} "Developer ID Application: Example ({TEAM})"'


def sign(channel, identities):
    return subprocess.run(
        ["bash", "-euc", """
            source "$1/signing.sh"
            security() { echo "$IDENTITIES"; }
            codesign() { echo "$@"; }
            configure_signing "$2"
            sign_code example
        """, "sign", str(TOOLS), channel],
        env=dict(os.environ, APPLE_TEAM_ID=TEAM, TSUGUMI_CODESIGN_IDENTITY="Apple Development",
                 TSUGUMI_RELEASE_KEYCHAIN="/tmp/test.keychain-db", IDENTITIES=identities),
        text=True, capture_output=True,
    )


@pytest.mark.parametrize("identities", [
    "", IDENTITY.replace(TEAM, "XYZ1234567"), IDENTITY.replace("Developer ID Application", "Apple Development"),
    IDENTITY + "\n" + IDENTITY.replace(SHA, "B" * 40),
])
def test_no_release_fallback(identities):
    result = sign("release", identities)
    assert result.returncode != 0 and not result.stdout


def test_only_release_uses_the_team_certificate_and_runtime():
    assert sign("dev", IDENTITY).stdout.strip() == "--force --sign Apple Development example"
    result = sign("release", IDENTITY)
    assert result.returncode == 0, result.stderr
    assert result.stdout.strip() == (
        f"--force --sign {SHA} --timestamp --keychain /tmp/test.keychain-db --options runtime example"
    )


@pytest.mark.parametrize("status", ["Accepted", "Invalid", "In Progress"])
def test_notary_gate_and_packaging_order(tmp_path, status):
    (tmp_path / "dist").mkdir()
    # Source the script in a child shell with stubbed Apple tools on every CI platform.
    script = r"""
        security() { echo "$IDENTITIES"; }
        codesign() { echo "codesign $*"; }
        spctl() { echo "spctl $*"; }
        hdiutil() { echo "hdiutil $*"; }
        ditto() { echo "ditto $*"; }
        shasum() { echo checksum; }
        xcrun() {
          echo "$1 $2 $3" >&2
          if [[ $2 == store-credentials ]]; then
            [[ $6 == --apple-id && $7 == test@example.org && $8 == --team-id && $9 == "$APPLE_TEAM_ID" ]]
            [[ ${10} == --password && ${11} == dummy ]]
          elif [[ $1 == notarytool ]]; then
            [[ $4 == --keychain-profile && $5 == tsugumi-release && $7 == "$TSUGUMI_RELEASE_KEYCHAIN" ]]
            [[ -z ${APPLE_APP_SPECIFIC_PASSWORD+x} ]]
          fi
          if [[ $2 == submit ]]; then echo '{"id":"test","status":"'"$STATUS"'"}'; fi
        }
        plutil() { python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))[sys.argv[2]])' "$6" "$2"; }
        source "$0"
    """
    result = subprocess.run(
        ["bash", "-c", script, str(TOOLS / "notarize.sh")], cwd=tmp_path,
        env=dict(os.environ, RUNNER_TEMP=str(tmp_path), APPLE_TEAM_ID=TEAM, IDENTITIES=IDENTITY,
                 APPLE_ID="test@example.org", APPLE_APP_SPECIFIC_PASSWORD="dummy",
                 TSUGUMI_RELEASE_KEYCHAIN=str(tmp_path / "test.keychain-db"),
                 STATUS=status), text=True, capture_output=True,
    )
    assert result.stderr.count("notarytool store-credentials") == 1
    assert not list(tmp_path.glob("tsugumi-notary.*"))
    checksum = tmp_path / "dist/Tsugumi.zip.sha256"
    if status == "Accepted":
        assert result.returncode == 0, result.stderr
        assert result.stderr.count("notarytool submit") == 3
        assert result.stderr.count("stapler validate") == 2
        assert checksum.exists()
    else:
        assert result.returncode != 0
        assert "notarytool log test" in result.stderr
        assert "stapler" not in result.stderr and not checksum.exists()
