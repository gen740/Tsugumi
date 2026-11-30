"""A database-open failure preserves the existing history and artifacts."""

import pytest

from harness.fixtures import worker_project
from harness.scenario import run, wait_run
from Tsugumi.Data.RunState import RunState

from harness.daemon import Daemon, StartupFailure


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
