"""Local slots belong to workerd, and end with their starting core."""

import json
import sys
import time

import pytest

from harness.daemon import WORKERD
from harness.fixtures import SCRIPTED_WORKER_SANDBOX, mock_plan
from harness.file_events import TIMEOUT, wait_for_exit
from harness.scenario import Gate, Project, run, wait_run
from test_run_scoped_workers import counter_project, observed
from tsugumi_client import RpcFailure, path, text
from Tsugumi.Data.FailureKind import FailureKind
from Tsugumi.Data.RunState import RunState


def local_service(directory):
    """Observe our chosen executable without enumerating host processes.

    Worker PIDs are in a bwrap PID namespace on Linux; the service PID is
    always a host PID, so ownership assertions use this wrapper's identity.
    """
    marker = directory / "workerd.started"
    launcher = directory / "workerd"
    launcher.write_text(
        f"#!{sys.executable}\nimport os, json, sys\n"
        f"from pathlib import Path\nPath({str(marker)!r}).write_text("
        "json.dumps({'pid': os.getpid(), 'parent_pid': os.getppid()}))\n"
        f"os.execv({str(WORKERD)!r}, [{str(WORKERD)!r}, *sys.argv[1:]])\n"
    )
    launcher.chmod(0o700)
    return launcher, marker


@pytest.mark.parametrize("resident", [False, True])
def test_core_crash_ends_the_service_owning_an_active_worker(core_factory, project, tmp_path, resident):
    """A live local call's service ends when its starting core dies."""
    launcher, service_marker = local_service(tmp_path)
    daemon = core_factory(mocked_builds=True, mocked_worker=True, args=["--workerd", str(launcher)])
    client = daemon.connect()
    gate = Gate(tmp_path, "active")
    Project(project).card(
        "work", {"type": "code", "sandbox": SCRIPTED_WORKER_SANDBOX, "reuseWorker": resident},
        outputs="table Outputs {} root_type Outputs;", plan=mock_plan([str(project / "definitions/work")]),
        sources={"scenario.json": json.dumps({"actions": [gate.action()]})},
    ).save(client)
    run_id = run(client)
    gate.wait(timeout=TIMEOUT)
    owner = json.loads(service_marker.read_text())
    assert owner["parent_pid"] == daemon.proc.pid
    daemon.stop(crash=True)
    wait_for_exit(owner["pid"], timeout=TIMEOUT)
    daemon.start()
    status = daemon.connect().call("RunStatusRequest", runId=run_id)
    assert status.state == RunState.failed
    assert status.failure.kind == FailureKind.interrupted
    assert json.loads(service_marker.read_text()) == owner


def test_resident_connection_returns_with_its_call_counter(core_factory, project, tmp_path):
    """Within a run, lending a resident connection again preserves its
    identity and ordered call IDs; the service that owns it is this core's."""
    launcher, service_marker = local_service(tmp_path)
    daemon = core_factory(mocked_builds=True, mocked_worker=True, args=["--workerd", str(launcher)])
    client = daemon.connect()
    counter_project(client, project, tmp_path / "home.json")
    run_id = run(client, "seed", propagate=True)
    assert wait_run(client, run_id).state == RunState.succeeded
    assert len(set(observed(client, run_id, "pid"))) == 1
    assert observed(client, run_id, "call") == [1, 2, 3]
    records = client.call("RunInvocationsRequest", runId=run_id, card=path("work")).records
    assert {text(record.executionService) for record in records} == {"local"}
    owner = json.loads(service_marker.read_text())
    assert owner["parent_pid"] == daemon.proc.pid
    daemon.stop(crash=True)
    wait_for_exit(owner["pid"], timeout=TIMEOUT)
    daemon.start()
    client = daemon.connect()
    next_run = run(client, "seed", propagate=True)
    assert wait_run(client, next_run).state == RunState.succeeded
    assert observed(client, next_run, "call") == [1, 2, 3]


def test_running_card_rejects_definition_edit_and_retires_after_save(core_factory, project, tmp_path):
    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    client = daemon.connect()
    gate = Gate(tmp_path, "retired")
    definition = {"type": "code", "sandbox": SCRIPTED_WORKER_SANDBOX, "reuseWorker": True}

    def project_with(script):
        return Project(project).card(
            "work", definition, outputs="table Outputs {} root_type Outputs;",
            plan=mock_plan([str(project / "definitions/work")]),
            sources={"scenario.json": json.dumps({"actions": [gate.action()]}), "src/version.txt": script})

    project_with("old").save(client)
    current = run(client)
    gate.wait(timeout=TIMEOUT)
    try:
        with pytest.raises(RpcFailure) as error:
            project_with("new").save(client)
        assert error.value.kind == "busy"
    finally:
        gate.release()
    assert wait_run(client, current).state == RunState.succeeded
    project_with("new").save(client)
    replaced = run(client)
    assert wait_run(client, replaced).state == RunState.succeeded


def active_row(client, run_id, check, timeout=30):
    deadline = time.monotonic() + timeout
    rows = []
    while time.monotonic() < deadline:
        rows = client.call("RunStatusRequest", runId=run_id).active or []
        row = next((r for r in rows if list(map(text, r.card.segments)) == ["work"]), None)
        if row is not None and check(row):
            return row
        time.sleep(0.05)
    raise AssertionError(f"no matching active invocation: {rows}")


@pytest.mark.parametrize("child", [False, True])
def test_silent_cpu_bound_local_card_reports_growing_cpu_time(core_factory, project, tmp_path, child):
    """A local Card computing in silence, in its worker or in a child process,
    shows growing CPU time, as a remote job does."""
    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    client = daemon.connect()
    release = tmp_path / "release"
    Project(project).card(
        "work", {"type": "code", "sandbox": SCRIPTED_WORKER_SANDBOX},
        outputs="table Outputs {} root_type Outputs;", plan=mock_plan([str(project / "definitions/work")]),
        sources={"scenario.json": json.dumps({"actions": [
            {"op": "log", "text": "computing"}, {"op": "spin", "release": str(release), "child": child}]})},
    ).save(client)
    run_id = run(client)
    try:
        first = active_row(client, run_id, lambda r: r.cpuMs is not None)
        active_row(client, run_id, lambda r: r.cpuMs is not None and r.cpuMs >= first.cpuMs + 1000)
    finally:
        release.touch()
    assert wait_run(client, run_id).state == RunState.succeeded


def test_resident_worker_counts_cpu_time_from_its_call(core_factory, project, tmp_path):
    """A resident worker's earlier calls are not this call's CPU time."""
    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    client = daemon.connect()
    gate = Gate(tmp_path, "second")
    # The first call spins until the test has seen its CPU time: CPU time is
    # sampled every two seconds, and a loaded machine gives a fixed-length
    # spin no fixed share of it.
    release = tmp_path / "release-first"
    counter_project(client, project, tmp_path / "home.json", extra=[
        {"op": "spin", "release": str(release), "call": 1}, {**gate.action(), "call": 2}])
    run_id = run(client, "seed", propagate=True)
    try:
        busy = active_row(client, run_id, lambda r: r.invocation == 1 and (r.cpuMs or 0) >= 1000)
    finally:
        release.touch()
    assert busy.cpuMs >= 1000
    gate.wait(timeout=TIMEOUT)
    try:
        row = active_row(client, run_id, lambda r: r.invocation == 2 and r.cpuMs is not None)
        time.sleep(2.5)
        later = active_row(client, run_id, lambda r: r.invocation == 2)
        assert row.cpuMs < 1000 and later.cpuMs < 1000, (row.cpuMs, later.cpuMs)
    finally:
        gate.release()
    assert wait_run(client, run_id).state == RunState.succeeded
    # Both calls ran in the same resident worker.
    assert len(set(observed(client, run_id, "pid"))) == 1


def test_local_cpu_time_includes_its_build_and_stays_in_history(core_factory, project, tmp_path):
    """A local invocation includes its Nix build's CPU time and keeps the
    total in history across a core restart. A run that reuses the build
    excludes the earlier build's CPU time."""
    build_cpu = 40_000
    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    client = daemon.connect()
    gate = Gate(tmp_path, "built")
    Project(project).card(
        "work", {"type": "code", "sandbox": SCRIPTED_WORKER_SANDBOX},
        outputs="table Outputs {} root_type Outputs;",
        plan=mock_plan([str(project / "definitions/work")], buildCpuMs=build_cpu),
        sources={"scenario.json": json.dumps({"actions": [gate.action()]})},
    ).save(client)
    built = run(client)
    try:
        gate.wait(timeout=TIMEOUT)
        running_cpu = active_row(client, built, lambda r: r.cpuMs is not None).cpuMs
        assert running_cpu >= build_cpu
    finally:
        gate.release()
    assert wait_run(client, built).state == RunState.succeeded

    def recorded(c, run_id):
        record, = c.call("RunInvocationsRequest", runId=run_id, card=path("work")).records
        return record.cpuMs

    final = recorded(client, built)
    assert final is not None and final >= running_cpu, final
    daemon.stop()
    daemon.start()
    client = daemon.connect()
    assert recorded(client, built) == final
    detail = client.call("RunRecordRequest", runId=built, card=path("work"), invocation=1).record
    assert detail.summary.cpuMs == final

    again = run(client)
    assert wait_run(client, again).state == RunState.succeeded
    reused = recorded(client, again)
    assert (reused or 0) < build_cpu, reused
