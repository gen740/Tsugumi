"""Validate the native export manifest and its preflight failures."""

import json
import subprocess
import sys
from pathlib import Path

import flatbuffers
import pytest
from Tsugumi.Pack.ExportPlan import ExportPlanT
from Tsugumi.Pack.Mode import Mode
from Tsugumi.Pack.PackedBuilds import PackedBuildsT
from Tsugumi.State.PreparedCards import PreparedCardsT

from harness.daemon import DAEMON, NIX, WORKER, WORKERD
from harness.document import NATIVE_SYSTEM, card_document, card_readme, project_document
from harness.fixtures import mock_plan
from harness.file_events import TIMEOUT, process_file
from harness.scenario import STRING_OUTPUT


TARGET = "aarch64-darwin"


def write_project(root, declarations, host_path):
    root.mkdir(parents=True, exist_ok=True)
    (root / "tsugumi.json").write_text(json.dumps(project_document(
        canvas={"cards": [{"id": name} for name in declarations], "connections": []},
        hostPaths=[{"name": host_path, "description": "Exported app data"}],
    )))
    for name, definition in declarations.items():
        directory = root / "definitions" / name
        directory.mkdir(parents=True)
        (directory / "_card.json").write_text(json.dumps(card_document(definition)))
        (directory / "README.md").write_text(card_readme(name))
        if definition["type"] == "code":
            (directory / "default.nix").write_text("{ params, inputs }: { }")
            (directory / "_outputs.fbs").write_text(STRING_OUTPUT)


def read_plan(path):
    return ExportPlanT.InitFromPackedBuf(path.read_bytes(), 0)


def export(daemon, manifest):
    daemon.stop()
    daemon.args = ["--prepare-native-cards", str(manifest)]
    daemon.start(expect_exit=True)
    return daemon.proc.returncode, daemon.diagnostics()


def test_rejects_unsupported_nested_card_and_invalid_graph(project, core_factory, tmp_path):
    write_project(project, {"sub": {"type": "subgraph"}}, "root_data")
    child = project / "externals" / "sub"
    write_project(child, {
        "work": {"type": "code", "systems": ["aarch64-linux"]},
        "unfinished": {"type": "draft"},
    }, "child_data")
    daemon = core_factory()
    manifest = tmp_path / "export-plan.bin"

    result, diagnostics = export(daemon, manifest)

    assert result == 1, diagnostics
    assert "Card sub/work must declare aarch64-darwin in systems" in diagnostics
    assert "Card sub/unfinished: draft cards are not implemented" in diagnostics
    assert not manifest.exists()


def test_manifest_lists_declared_host_paths_without_grants(project, core_factory, tmp_path):
    write_project(project, {"sub": {"type": "subgraph"}}, "root_data")
    write_project(project / "externals" / "sub", {}, "child_data")
    daemon = core_factory()
    manifest = tmp_path / "export-plan.bin"

    result, diagnostics = export(daemon, manifest)

    assert result == 0, diagnostics
    plan = read_plan(manifest)
    assert plan.system == TARGET.encode()
    assert plan.hostPaths == [b"child_data", b"root_data"]
    assert not plan.cards


@pytest.mark.skipif(NATIVE_SYSTEM != TARGET, reason="requires an Apple Silicon native build target")
@pytest.mark.parametrize("build_error", [False, True])
def test_native_manifest_contains_resolved_leaves(project, core_factory, tmp_path, build_error):
    write_project(project, {"sub": {"type": "subgraph"}}, "root_data")
    child = project / "externals" / "sub"
    write_project(child, {
        "work": {"type": "code", "systems": ["aarch64-linux", TARGET], "reuseWorker": True},
    }, "child_data")
    definition = child / "definitions" / "work"
    options = {"error": "mock failed"} if build_error else {}
    package = str(tmp_path / "package")
    (definition / "mock-build.json").write_text(json.dumps(mock_plan([package], **options)))
    daemon = core_factory(mocked_builds=True)
    manifest = tmp_path / "export-plan.bin"

    result, diagnostics = export(daemon, manifest)

    if build_error:
        assert result == 1, diagnostics
        assert "Card sub/work:" in diagnostics
        assert "mock failed" in diagnostics
        assert not manifest.exists()
        return
    assert result == 0, diagnostics
    exported = read_plan(manifest)
    assert exported.system == TARGET.encode()
    assert exported.hostPaths == [b"child_data", b"root_data"]
    card, = exported.cards
    assert card.card == b"sub/work"
    assert card.system == TARGET.encode() and card.reuseWorker is True
    assert len(card.implementationLabels) == 1 and card.executionList is False
    assert card.plan in card.closure
    assert all(Path(path.decode()).is_absolute() for path in card.closure)
    assert json.loads(Path(card.plan.decode()).read_text())["runs"] == [package]


@pytest.fixture
def null_run_daemon(project, core_factory):
    write_project(project, {"data": {"type": "code", "systems": ["aarch64-linux"]}}, "app_data")
    definition = project / "definitions/data"
    (definition / "_outputs.fbs").unlink()
    (definition / "default.nix").write_text("{ params, inputs }: { run = null; }")
    (definition / "mock-build.json").write_text(json.dumps(mock_plan([])))
    return core_factory(mocked_builds=True)


def test_local_preparation_keeps_null_run_scalar_without_an_implementation(null_run_daemon, tmp_path):
    daemon = null_run_daemon
    manifest = tmp_path / "cards.bin"
    daemon.stop()
    daemon.args = ["--prepare-cards", str(manifest)]
    daemon.start(expect_exit=True)
    assert daemon.proc.returncode == 0, daemon.diagnostics()
    card, = PreparedCardsT.InitFromPackedBuf(manifest.read_bytes(), 0).cards
    assert card.card == b"data" and card.executionList is False
    assert card.implementations == 0 and not card.implementationLabels
    assert json.loads(Path(card.plan.decode()).read_text())["runs"] == []


def test_native_export_keeps_null_run_scalar_without_an_implementation(null_run_daemon, tmp_path):
    manifest = tmp_path / "export-plan.bin"
    result, diagnostics = export(null_run_daemon, manifest)

    # Pack targets Apple silicon even when the Card itself needs no worker.
    if NATIVE_SYSTEM != TARGET:
        assert result == 1, diagnostics
        assert f"Card data: system {TARGET} needs an emulator" in diagnostics
        assert not manifest.exists()
        return
    assert result == 0, diagnostics
    card, = read_plan(manifest).cards
    assert card.system == TARGET.encode()
    assert card.card == b"data" and card.executionList is False
    assert not card.implementationLabels
    assert json.loads(Path(card.plan.decode()).read_text())["runs"] == []


def packed_daemon(project, tmp_path, manifest):
    """Start the core on an exported app's native-builds.bin, as its launcher does."""
    control = tmp_path / "control"
    support = tmp_path / "support"
    support.mkdir()
    args = [str(DAEMON), "--project", str(project), "--unix", str(tmp_path / "rpc"),
            "--packed-builds", str(manifest), "--application-support", str(support),
            "--control-dir", str(control), "--worker", str(WORKER), "--workerd", str(WORKERD),
            "--nix-dir", str(NIX), "--scratch-dir", str(tmp_path / "scratch"),
            "--run-scratch-dir", str(tmp_path / "run-scratch"), "--cpus", "2"]
    log = tmp_path / "packed.log"
    with log.open("wb") as output:
        process = subprocess.Popen(args, stdout=output, stderr=output)
    return process, control / "server.ready", log


def packed_builds(host_paths, mode=Mode.Resident):
    builds = PackedBuildsT()
    builds.system = TARGET
    builds.mode = mode
    builds.hostPaths = host_paths
    builder = flatbuffers.Builder(256)
    builder.Finish(builds.Pack(builder))
    return bytes(builder.Output())


@pytest.mark.skipif(sys.platform != "darwin", reason="packed builds run on macOS")
def test_packed_core_reads_native_builds_and_rejects_other_bytes(project, tmp_path):
    write_project(project, {}, "app_data")
    resources = tmp_path / "Resources"
    resources.mkdir()
    manifest = resources / "native-builds.bin"
    manifest.write_bytes(packed_builds(["app_data"]))
    (tmp_path / "ok").mkdir()
    process, ready, log = packed_daemon(project, tmp_path / "ok", manifest)
    try:
        assert process_file(process, ready, timeout=TIMEOUT) is not None, log.read_text(errors="replace")
    finally:
        process.terminate()
        process.wait(timeout=30)

    manifest.write_bytes(b'{"system": "aarch64-darwin"}')
    (tmp_path / "bad").mkdir()
    process, ready, log = packed_daemon(project, tmp_path / "bad", manifest)
    assert process.wait(timeout=60) != 0
    assert "invalid packed build manifest: not a packed build manifest" in log.read_text(errors="replace")
