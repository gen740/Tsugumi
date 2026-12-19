"""CI selection must cover consumers, preserve prerequisites and fail open."""

import importlib.util
import json
import re
from pathlib import Path
import subprocess

import pytest


ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("ci_selection", ROOT / "tests/ci/select_jobs.py")
selection = importlib.util.module_from_spec(spec)
spec.loader.exec_module(selection)


def checks(paths):
    selected = selection.select(paths)
    matrix = {
        entry["system"]: {check for job in entry["tests"]["include"] for check in job["checks"]}
        for entry in selected["matrix"]["include"]
    }
    if selected["vm"]:
        matrix["aarch64-linux"] = {"vm"}
    if selected["darwin-kit"]:
        matrix.setdefault("aarch64-darwin", set()).add("kit")
    return matrix


@pytest.mark.parametrize("path", [
    "protocol/host.fbs", "flake.lock", "flake.nix", "nix/core.nix", "CMakeLists.txt",
    "tsugumid/CMakeLists.txt", "nix/card-entry.nix",
    ".github/workflows/docs.yml", ".github/actions/setup-nix/action.yml",
    "tests/ci/select_jobs.py", "tests/conftest.py", "tests/fixtures/agent-contract.json",
    "unknown/new-file", "docs-with-a-new-name/Usage.md",
])
def test_shared_or_unclassified_paths_run_everything(path):
    assert selection.select([path]) == selection.select()


def test_full_run_schedules_only_supported_jobs():
    plan = selection.select()
    assert plan["pack-native"] and plan["darwin-kit"]
    assert {entry["system"]: [job["job"] for job in entry["tests"]["include"]]
            for entry in plan["matrix"]["include"]} == {
        "x86_64-linux": ["native-checks", "host-and-web", "kit-and-demos", "remote-execution"],
        "aarch64-darwin": ["native-checks", "swift", "demos"],
    }
    assert checks(None)["aarch64-linux"] == {"vm"}


def test_result_waits_for_every_selected_job():
    # GitHub exposes only direct dependencies in the result job's needs.
    # Every boolean in the selector is looked up there by its exact key.
    workflow = (ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8")
    jobs = workflow.split("\njobs:\n", 1)[1]
    result = jobs.split("\n  result:\n", 1)[1]
    needs = re.search(r"^    needs: \[([^\]]+)\]", result, re.MULTILINE)
    assert needs
    expected = (set(selection.select()) - {"matrix"}) | {"changes", "static"}
    assert {key.strip() for key in needs[1].split(",")} == expected
    assert set(re.findall(r"^  ([\w-]+):$", jobs, re.MULTILINE)) == expected | {"result"}


def test_changed_paths_produce_only_selected_matrix_entries():
    assert not selection.select(["README.md"])["platform"]
    assert checks(["ui/macos/Package.swift"]) == {"aarch64-darwin": {"swift"}}
    assert checks(["tests/remote/test_worker.py"]) == {"x86_64-linux": {"remote-execution"}}
    assert checks(["tests/core/vm_guest_wire_test.cc"]) == {"aarch64-linux": {"vm"}}
    assert selection.select(["pack/build.sh"])["pack-native"]
    assert not selection.select(["pack/build.sh"])["vm"]
    assert checks(["tests/core/agent/project_rpc_test.cc"])["aarch64-linux"] == {"vm"}

    assert selection.select()["qt"]
    assert not selection.select(["ui/macos/Package.swift"])["qt"]
    for path in ("ui/qt/Workflow.qml", "ui/qt/CMakeLists.txt"):
        assert selection.select([path])["qt"]
        assert checks([path]) == {"x86_64-linux": {"qt"}}
    for path in (
        "docs/assets/tsugumi-icon.svg", "ui/shared/i18n/en.json", "protocol/layout_document.fbs",
        "hostd/agent/Shared/agent.json", "cli/src/desktop.cc", "cli/src/desktop_events.cc",
        "util/src/wire_geometry.cc", "util/include/tsugumi/util/wire_geometry.hh",
    ):
        assert "qt" in checks([path])["x86_64-linux"]

    boundary = selection.select(["ui/web/scripts/check-boundaries.mjs"])
    assert boundary["web-typecheck"] and not boundary["platform"]
    web = selection.select(["ui/web/src/App.tsx"])
    assert web["web-typecheck"]
    assert checks(["ui/web/src/App.tsx"]) == {
        "x86_64-linux": {"adapters", "web-contracts"},
    }
    assert all(
        job["checks"] and all(job["checks"].values())
        for plan in (web, selection.select())
        for entry in plan["matrix"]["include"]
        for job in entry["tests"]["include"]
    )


def guest_fileset():
    """The entries of nix/core-source.nix's fileset, without the Darwin extras."""
    text = (ROOT / "nix/core-source.nix").read_text()
    body = text[text.index("lib.fileset.unions"):text.index("++ extra")]
    return re.findall(r"\.\./([^\s()\]]+)", body)


def test_every_guest_identity_input_selects_the_vm_job():
    # The guest image's identity is the vm-boot output of guest-source
    # (nix/flake/packages.nix): core.src, nix/, flake.{nix,lock}, vm/guest/.
    # Without the vm job, no image for the new identity is ever published.
    entries = guest_fileset()
    assert "hostd/agent/src" in entries and "protocol" in entries
    paths = ["flake.nix", "flake.lock", "nix/core.nix", "vm/guest/vm-boot.nix"]
    for entry in entries:
        if entry == "protocol":  # the fileFilter of its .fbs files
            paths.append("protocol/host.fbs")
        elif (ROOT / entry).is_dir():
            paths.append(f"{entry}/new-file.cc")
        else:
            paths.append(entry)
    missing = [path for path in paths if not selection.select([path])["vm"]]
    assert not missing, f"guest identity inputs that do not select the vm job: {missing}"


def test_paths_outside_the_guest_identity_do_not_select_the_vm_job():
    for path in ["hostd/agent/Shared/mcp-transport.md", "hostd/tools/build-macos.sh", "ui/macos/Package.swift",
                 "client/swift/Package.swift", "cli/package-macos.sh"]:
        assert not selection.select([path])["vm"], path


def test_a_shared_native_test_fixture_selects_all_its_consumers():
    selected = checks(["tests/core/doubles/nix_eval.cc"])
    assert {"swift", "rpc", "agent-rpc"} <= selected["aarch64-darwin"]
    assert {"adapters", "rpc"} <= selected["x86_64-linux"]


def test_scheduled_manual_missing_base_and_initial_push_run_all(monkeypatch):
    def no_diff(*args, **kwargs):
        pytest.fail("A full run must not depend on a diff")
    monkeypatch.setattr(subprocess, "run", no_diff)
    for event, base in [("schedule", "abc"), ("workflow_dispatch", "abc"),
                        ("push", ""), ("push", "0" * 40)]:
        assert selection.select(selection.changed_paths(event, base, "HEAD")) == selection.select()


def test_diff_handles_both_sides_of_renames_and_unusual_filenames(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    def git(*args):
        return subprocess.check_output(
            ["git", "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid", *args],
            text=True,
        ).strip()

    git("init", "--quiet")
    old = Path("docs/old name.md")
    new = Path("core/new\nname.cc")
    old.parent.mkdir()
    new.parent.mkdir()
    old.write_text("fixture")
    git("add", str(old))
    git("commit", "--quiet", "-m", "Before rename")
    base = git("rev-parse", "HEAD")
    git("mv", str(old), str(new))
    git("commit", "--quiet", "-m", "Rename fixture")
    paths = selection.changed_paths("pull_request", base, "HEAD")
    assert set(paths) == {str(old), str(new)}
    assert selection.select(paths)["docs"] and "rpc" in checks(paths)["x86_64-linux"]


def test_empty_or_failed_push_diff_runs_all(monkeypatch):
    def diff(command, **kwargs):
        assert "before" in command and "head" in command
        return subprocess.CompletedProcess(command, 0, stdout=b"")
    monkeypatch.setattr(subprocess, "run", diff)
    assert selection.changed_paths("push", "before", "head") is None
    def failed(*args, **kwargs):
        raise subprocess.CalledProcessError(128, "git diff")
    monkeypatch.setattr(subprocess, "run", failed)
    assert selection.changed_paths("push", "before", "head") is None


def test_demos_pin_selects_demo_consumers_without_unrelated_jobs(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)

    def git(*args):
        return subprocess.check_output(
            ["git", "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid", *args],
            text=True,
        ).strip()

    def commit(message):
        Path("flake.lock").write_text(json.dumps(lock))
        git("add", "flake.lock")
        git("commit", "-qm", message)
        return git("rev-parse", "HEAD")

    git("init", "-q")
    lock = json.loads((ROOT / "flake.lock").read_text())
    base = commit("Base")
    root_inputs = lock["nodes"][lock["root"]]["inputs"]
    lock["nodes"][root_inputs["tsugumi-demos"]]["locked"]["rev"] = "1" * 40
    head = commit("Repin demos")
    paths = selection.changed_paths("pull_request", base, head)
    assert paths == [selection.DEMOS_PIN]
    assert selection.select(paths)["docs"]
    assert checks(paths) == {
        "x86_64-linux": {"agent-rpc", "rpc", "adapters", "web-contracts", "demos", "qt"},
        "aarch64-darwin": {"demos"},
    }

    lock["nodes"][root_inputs["nixpkgs"]]["locked"]["rev"] = "2" * 40
    head = commit("Repin nixpkgs too")
    assert selection.changed_paths("push", base, head) == ["flake.lock"]


def test_ci_scripts_do_not_shadow_standard_modules():
    # A script's own folder is first on sys.path: a file named like a standard
    # module replaces it for every other script in that folder.
    import sys

    shadowing = sorted(p.name for p in (ROOT / "tests/ci").glob("*.py") if p.stem in sys.stdlib_module_names)
    assert shadowing == []
