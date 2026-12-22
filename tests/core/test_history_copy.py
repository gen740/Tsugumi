"""A run history whose database lives outside the project (the shared VM's own
disk) keeps the project's .tsugumi/runs.sqlite as its copy."""

import sqlite3
import time
import uuid
from contextlib import closing

from harness.fixtures import worker_project
from harness.scenario import run, wait_run
from tsugumi_client import text
from Tsugumi.Data.RunState import RunState

OUTPUT = [{"op": "output", "port": "out", "type": "string", "value": "done"}]


def copied_runs(project):
    copy = project / ".tsugumi/runs.sqlite"
    if not copy.exists():
        return set()
    with closing(sqlite3.connect(f"file:{copy}?mode=ro", uri=True)) as db:
        return {row[0] for row in db.execute("SELECT run_id FROM runs")}


def wait_copied(project, run_id):
    deadline = time.monotonic() + 30
    while run_id not in copied_runs(project):
        assert time.monotonic() < deadline, "the run never reached the project's copy"
        time.sleep(0.1)


def listed_runs(client):
    return {text(r.status.runId) for r in client.call("RunHistoryRequest").runs}


def test_run_end_and_stop_reach_the_projects_copy(core_factory, project, tmp_path):
    live = tmp_path / "vm-disk"
    daemon = core_factory(mocked_builds=True, mocked_worker=True, args=["--history-dir", str(live)])
    client = daemon.connect()
    worker_project(client, project, tmp_path, OUTPUT)
    # A new history has its copy from the start.
    assert (project / ".tsugumi/runs.sqlite").exists()
    assert (live / "runs.sqlite").exists()
    run_id = run(client)
    assert wait_run(client, run_id).state == RunState.succeeded
    wait_copied(project, run_id)
    # The copy is a plain database file, not a live one.
    state = project / ".tsugumi"
    assert not (state / "runs.sqlite-wal").exists()
    with closing(sqlite3.connect(f"file:{state / 'runs.sqlite'}?mode=ro", uri=True)) as db:
        assert db.execute("PRAGMA journal_mode").fetchone() == ("delete",)

    daemon.stop()
    assert (live / "runs.sqlite.copied").exists()
    client = daemon.start().connect()
    # The database opens as it was; nothing is copied back.
    assert not (live / "runs.sqlite.copied").exists()
    assert run_id in listed_runs(client)
    assert client.call("RunLatestInvocationsRequest", runId=run_id).records


def test_a_newer_database_on_the_vm_disk_becomes_the_copy(core_factory, project, tmp_path):
    live = tmp_path / "vm-disk"
    daemon = core_factory(mocked_builds=True, mocked_worker=True, args=["--history-dir", str(live)])
    client = daemon.connect()
    worker_project(client, project, tmp_path, OUTPUT)
    run_id = run(client)
    wait_run(client, run_id)
    daemon.stop()
    # A core that stopped without copying: commits after its last copy exist
    # only on the VM's disk.
    (live / "runs.sqlite.copied").unlink()
    newer = str(uuid.uuid4())
    with closing(sqlite3.connect(live / "runs.sqlite")) as db, db:
        target = db.execute("SELECT target FROM runs").fetchone()[0]
        db.execute("INSERT INTO runs(run_id, state, target, propagate, partial_run, uses_partial_result) VALUES(?, ?, ?, 1, 0, 0)",
                   (newer, RunState.succeeded, target))
    assert newer not in copied_runs(project)
    client = daemon.start().connect()
    assert newer in copied_runs(project)
    assert {newer, run_id} <= listed_runs(client)


def test_a_copy_from_elsewhere_replaces_the_database_on_the_vm_disk(core_factory, project, tmp_path):
    live = tmp_path / "vm-disk"
    vm = core_factory(mocked_builds=True, mocked_worker=True, args=["--history-dir", str(live)])
    client = vm.connect()
    worker_project(client, project, tmp_path, OUTPUT)
    first = run(client)
    wait_run(client, first)
    vm.stop()
    # The project opens where its history is the project's own database
    # (natively), and runs there.
    native = core_factory(mocked_builds=True, mocked_worker=True)
    client = native.connect()
    second = run(client)
    wait_run(client, second)
    native.stop()
    # Back in the VM, the project's copy is the history.
    client = vm.start().connect()
    assert {first, second} <= listed_runs(client)


def test_without_a_copy_the_vm_disk_starts_a_new_history(core_factory, project, tmp_path):
    live = tmp_path / "vm-disk"
    daemon = core_factory(mocked_builds=True, mocked_worker=True, args=["--history-dir", str(live)])
    client = daemon.connect()
    worker_project(client, project, tmp_path, OUTPUT)
    run_id = run(client)
    wait_run(client, run_id)
    daemon.stop()
    # The person moved the history aside (or deleted it).
    (project / ".tsugumi/runs.sqlite").unlink()
    client = daemon.start().connect()
    assert run_id not in listed_runs(client)
