"""A database-open failure preserves the existing history and artifacts."""

import sqlite3

import pytest

from harness.daemon import Daemon, StartupFailure
from harness.fixtures import worker_project
from harness.scenario import run, wait_run
from Tsugumi.Data.RunState import RunState


def test_unreadable_history_is_preserved(project):
    folder = project / ".tsugumi"
    folder.mkdir(exist_ok=True)
    database = folder / "runs.sqlite"
    database.write_bytes(b"invalid SQLite database")
    artifact = folder / "artifacts/7/recorded"
    artifact.parent.mkdir(parents=True)
    artifact.write_bytes(b"result")

    with pytest.raises(StartupFailure) as failure:
        with Daemon(project):
            pass
    assert failure.value.kind == "project_open_failed"
    assert database.read_bytes() == b"invalid SQLite database"
    assert artifact.read_bytes() == b"result"


@pytest.mark.parametrize("database,table", [("document.sqlite", "pending_file"), ("runs.sqlite", "runs")])
def test_old_schema_stops_before_recovery(project, database, table):
    folder = project / ".tsugumi"
    folder.mkdir(exist_ok=True)
    with sqlite3.connect(folder / database) as db:
        db.execute(f"CREATE TABLE {table}(legacy TEXT)")
        db.execute(f"INSERT INTO {table} VALUES ('saved')")
    log = folder / "runs/1/logs/output.log"
    log.parent.mkdir(parents=True)
    log.write_bytes(b"retained")
    with pytest.raises(StartupFailure) as failure:
        with Daemon(project):
            pass
    assert database in str(failure.value) and table in str(failure.value)
    assert "older format" in str(failure.value)
    with sqlite3.connect(folder / database) as db:
        assert db.execute(f"SELECT legacy FROM {table}").fetchone() == ("saved",)
    assert log.read_bytes() == b"retained"


def test_committed_file_end_controls_recovery(core_factory, project, tmp_path):
    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    client = daemon.connect()
    worker_project(client, project, tmp_path, [
        {"op": "log", "text": "saved output"},
        {"op": "output", "port": "out", "type": "string", "value": "done"},
    ])
    run_id = run(client)
    assert wait_run(client, run_id).state == RunState.succeeded
    request = dict(runId=run_id, stream=1)
    expected = client.call("LogRangeRequest", **request).text
    daemon.stop()
    storage = project / ".tsugumi"
    body = storage / "runs" / run_id / "logs/output.log"
    committed = body.read_bytes()
    with body.open("ab") as log:
        log.write(b"uncommitted tail")
    orphan = body.with_name("interrupted-write")
    orphan.write_bytes(b"unpublished")
    daemon.start()
    assert daemon.connect().call("LogRangeRequest", **request).text == expected
    assert body.read_bytes() == committed
    assert not orphan.exists()

    daemon.stop()
    body.write_bytes(committed[:-1])
    with pytest.raises(StartupFailure) as failure:
        daemon.start()
    assert failure.value.kind == "project_open_failed"
    assert "shorter than committed end" in str(failure.value)
    assert body.read_bytes() == committed[:-1]
