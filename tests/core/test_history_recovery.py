"""A database-open failure preserves the existing history and artifacts."""

import shutil
import sqlite3
import uuid
from contextlib import closing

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


def old_database(state, name, scratch):
    # Generate a committed schema that exists only in a WAL. Copy the fixture
    # while its writer holds the WAL, then close it before starting the core.
    with closing(sqlite3.connect(scratch / name)) as db:
        db.execute("PRAGMA journal_mode=WAL")
        db.execute("CREATE TABLE legacy(value TEXT)")
        db.execute("INSERT INTO legacy VALUES ('retained')")
        if name == "runs.sqlite":
            db.execute("CREATE TABLE history_files(path TEXT)")
            db.execute("INSERT INTO history_files VALUES ('payloads/old/log')")
        db.commit()
        for suffix in ("", "-wal", "-shm"):
            shutil.copyfile(scratch / (name + suffix), state / (name + suffix))


def file_contents(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


@pytest.mark.parametrize("document,runs", [(False, True), (True, False), (True, True)])
def test_move_only_old_stores(project, tmp_path, document, runs):
    with Daemon(project):
        pass
    state = project / ".tsugumi"
    document_db, runs_db = state / "document.sqlite", state / "runs.sqlite"
    if document:
        old_database(state, document_db.name, tmp_path)
    else:
        with closing(sqlite3.connect(document_db)) as db:
            db.execute("UPDATE document_state SET rev=73")
            db.commit()
    if runs:
        old_database(state, runs_db.name, tmp_path)
        for suffix in ("", "-wal", "-shm"):
            (state / (runs_db.name + suffix)).chmod(0o444)
    else:
        with closing(sqlite3.connect(runs_db)) as db:
            db.execute("INSERT INTO run_counter VALUES(1,83)")
            db.commit()

    selected = []
    if document:
        selected += ["document-files/pending", "checkout-ABC123/original/file", "checkout.bin"]
    if runs:
        selected += ["runs/1/logs/output.log", "artifacts/1/tree/result", "last-inputs/a",
                     "schemas/s", "receipts/r", "logs/legacy", "artifact-invocations/staged",
                     "payloads/old/log"]
    for name in [*selected, "payloads/old/unrelated", "sessions/conversation"]:
        path = state / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(name)
    before = file_contents(state)
    with pytest.raises(StartupFailure) as failure:
        with Daemon(project):
            pass
    assert failure.value.kind == "stale_project_state"
    assert file_contents(state) == before
    with Daemon(project, args=["--move-old-state"]) as daemon:
        assert daemon.connect().call("ProjectOpenRequest").snapshot is not None
    archive, = state.glob("old-*")
    moved = set(selected)
    for old, db in [(runs, runs_db), (document, document_db)]:
        if old:
            moved.update(db.name + suffix for suffix in ("", "-wal", "-shm"))
    assert file_contents(archive) == {name: before[name] for name in moved}
    if runs:
        for suffix in ("", "-wal", "-shm"):
            assert (archive / (runs_db.name + suffix)).stat().st_mode & 0o777 == 0o444
    for name in ["project-id", "payloads/old/unrelated", "sessions/conversation"]:
        assert (state / name).read_bytes() == before[name]
    with closing(sqlite3.connect(document_db)) as db:
        assert db.execute("SELECT rev FROM document_state").fetchone() == (0 if document else 73,)
    with closing(sqlite3.connect(runs_db)) as db:
        assert db.execute("SELECT value FROM run_counter").fetchall() == ([] if runs else [(83,)])
    # A headless open and a restart do not consume the project view's notice.
    with Daemon(project) as reopened:
        client = reopened.connect()
        assert client.call("ProjectOpenRequest", viewId=str(uuid.uuid4())).movedState.decode() == ".tsugumi/" + archive.name
        assert not client.call("ProjectOpenRequest", viewId=str(uuid.uuid4())).movedState
    assert file_contents(archive) == {name: before[name] for name in moved}


@pytest.mark.parametrize("fault", ["old_state_move", "old_state_crash"])
def test_failed_move_restores_every_file(project, tmp_path, fault):
    with Daemon(project):
        pass
    state = project / ".tsugumi"
    old_database(state, "runs.sqlite", tmp_path)
    old_database(state, "document.sqlite", tmp_path)
    for name in ["logs/run", "payloads/old/log", "payloads/old/unrelated", "document-files/staged"]:
        p = state / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(name)
    (state / ".old-state-notice").write_text("old-20260101T000000Z")
    before = file_contents(state)
    with pytest.raises(StartupFailure):
        with Daemon(project, args=["--move-old-state"],
                    env={"TSUGUMI_ENABLE_FAULTS": "1", "TSUGUMI_FAULT": fault}):
            pass
    if fault == "old_state_crash":
        with pytest.raises(StartupFailure) as failure:
            with Daemon(project):
                pass
        assert failure.value.kind == "stale_project_state"
    assert file_contents(state) == before
    assert not (state / ".move-old-state").exists()
    assert not list(state.glob("old-*"))


def test_second_move_keeps_the_first_archive(project, tmp_path):
    state = project / ".tsugumi"
    state.mkdir(exist_ok=True)
    for index in range(2):
        scratch = tmp_path / str(index)
        scratch.mkdir()
        old_database(state, "runs.sqlite", scratch)
        (state / "logs").mkdir()
        (state / "logs/output").write_text(str(index))
        with Daemon(project, args=["--move-old-state"],
                    env={"TSUGUMI_ENABLE_FAULTS": "1", "TSUGUMI_FAULT": "old_state_clock"}):
            pass
    assert [(p / "logs/output").read_text() for p in sorted(state.glob("old-*"))] == ["0", "1"]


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
