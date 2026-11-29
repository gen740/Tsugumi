"""A database-open failure preserves the existing history and artifacts."""

import pytest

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
