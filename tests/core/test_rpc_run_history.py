"""History portability and deletion, checked through public RPC."""

import os
import shutil
import sqlite3
import stat
from contextlib import closing
from pathlib import Path

import pytest

from harness.file_events import TIMEOUT
from harness.fixtures import add_worker, mock_plan, worker_project
from harness.host import Host, HostConnection, HostFailure
from harness.observations import read_output, read_pages
from harness.scenario import FILE_OUTPUT, Project, run, wait_run
from tsugumi_client import RpcFailure, new_id, path, text
from Tsugumi.Data.ArtifactState import ArtifactState
from Tsugumi.Data.CardState import CardState
from Tsugumi.Data.LogStream import LogStream
from Tsugumi.Data.RunState import RunState
from Tsugumi.RPC.NotificationPayload import NotificationPayload
from Tsugumi.RPC.RunEventValue import RunEventValue
from Tsugumi.RPC.RunRecordCategory import RunRecordCategory
from Tsugumi.Service.FailureCode import FailureCode


CONTENTS = "retained history 日本語\n" * 500


def copy_closed_project(source, destination):
    """Model an offline backup that can read the execute-only artifact holders."""
    root = source / ".tsugumi/artifacts"
    modes = {}

    def allow_read(directory):
        mode = stat.S_IMODE(directory.stat().st_mode)
        if not mode & stat.S_IRUSR:
            modes[directory.relative_to(source)] = mode
            directory.chmod(mode | stat.S_IRUSR)

    try:
        if root.is_dir():
            allow_read(root)
            for parent, children, _ in os.walk(root):
                for child in children:
                    directory = Path(parent) / child
                    if not directory.is_symlink():
                        allow_read(directory)
        shutil.copytree(source, destination, symlinks=True)
    finally:
        for relative, mode in reversed(modes.items()):
            (source / relative).chmod(mode)
            copied = destination / relative
            if copied.is_dir():
                copied.chmod(mode)


def listed(client):
    return [text(run.status.runId) for run in client.call("RunHistoryRequest", limit=100).runs]


def history_project(project, directory):
    return add_worker(Project(project), "work", directory / "package", [
        {"op": "log", "stream": "stdout", "text": "a recorded log"},
        {"op": "file", "port": "doc", "path": "report.txt", "text": CONTENTS},
    ], outputs=FILE_OUTPUT, recordIO="on")


def successful_run(client):
    run_id = run(client)
    status = wait_run(client, run_id)
    assert status.state == RunState.succeeded
    return run_id, status


def test_run_pages_bound_encoded_size_for_large_histories(daemon, project):
    # Generate a closed project's history directly. The targets alone exceed
    # 16 MiB in total and a 500-row page would exceed the 1 MiB page budget.
    daemon.stop()
    count = 5000
    target = "/".join(["card" * 16] * 56)
    with closing(sqlite3.connect(project / ".tsugumi/runs.sqlite")) as db, db:
        db.executemany("INSERT INTO runs(run_id,state,target,propagate,partial_run,uses_partial_result) VALUES(?,?,?,1,0,0)",
                       ((str(i), RunState.succeeded, target) for i in range(1, count + 1)))
        db.execute("UPDATE run_counter SET value=?", (count,))
    client = daemon.start().connect()
    cursor = None
    seen = []
    while len(seen) < count:
        page = client.call("RunHistoryRequest", limit=500, **({"cursor": cursor} if cursor else {}))
        assert 0 < len(page.runs) < 500
        assert len(page.runs) * len(target) < 1 << 20
        seen.extend(int(text(entry.status.runId)) for entry in page.runs)
        cursor = text(page.nextCursor)
        assert bool(cursor) == (len(seen) < count)
    assert seen == list(range(count, 0, -1))


def test_run_pages_leave_large_failures_in_their_records(core_factory, project, tmp_path):
    """Eight detailed failures alone exceed the transport frame limit."""
    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    diagnostic = "worker diagnostic\n" * 125000
    worker_project(client, project, tmp_path, [{"op": "failure", "message": diagnostic}])
    run_ids = []
    for _ in range(9):
        run_id = run(client)
        status = wait_run(client, run_id)
        assert status.state == RunState.failed
        assert diagnostic in text(status.failure.diagnostic)
        run_ids.append(run_id)

    first = client.call("RunHistoryRequest", limit=8)
    second = client.call("RunHistoryRequest", limit=8, cursor=text(first.nextCursor))
    assert len(first.runs) == 8 and len(second.runs) == 1 and not second.nextCursor
    entries = [*first.runs, *second.runs]
    assert [text(r.status.runId) for r in entries] == run_ids[::-1]
    assert all(r.status.failure is None and not r.status.active for r in entries)
    status = client.call("RunStatusRequest", runId=run_ids[0])
    record = client.call("RunRecordRequest", runId=run_ids[0], card=path("work"))
    assert diagnostic in text(status.failure.diagnostic)
    assert diagnostic in text(record.record.summary.failure.diagnostic)


def test_project_copy_restores_history_and_merges_new_runs(core_factory, project, tmp_path):
    """Copying a project preserves its runs, values, logs and retained artifacts.

    Given a project with completed runs stored on a separate history disk,
    when its project directory is copied and opened with an empty history disk,
    then the public history is restored and runs added by the copy can return with it.
    """
    original = core_factory(mocked_builds=True, mocked_worker=True)
    client = original.connect()
    history_project(project, tmp_path).save(client)
    run_ids = [successful_run(client)[0] for _ in range(2)]
    original_value = read_output(client, run_ids[0], port="doc")
    original.stop()

    copied_project = tmp_path / "copy"
    copy_closed_project(project, copied_project)
    copied = core_factory(project_root=copied_project, mocked_builds=True, mocked_worker=True)
    client = copied.connect()
    assert listed(client) == list(reversed(run_ids))
    assert read_output(client, run_ids[0], port="doc") == original_value
    assert text(client.call("LogRangeRequest", runId=run_ids[0], card=path("work"),
                            invocation=1, stream=1).text) == "a recorded log\n"
    artifact = client.call("ArtifactListRequest", runId=run_ids[0], card=path("work")).artifacts[0]
    assert read_pages(client, "ArtifactReadRequest", page_bytes=4096, verify_integrity=True,
                      artifactId=text(artifact.artifactId), member="report.txt").decode() == CONTENTS
    new_run, _ = successful_run(client)
    copied.stop()

    # This models moving the user's complete project back, without depending
    # on the names, schema, or layout of core's private history files.
    project.rename(tmp_path / "previous-project")
    copy_closed_project(copied_project, project)
    original.start()
    assert set(listed(original.connect())) == set(run_ids + [new_run])



def test_deleting_history_removes_records_and_artifacts_without_resurrection(core_factory, project, tmp_path):
    """Deleting runs removes their public records and artifacts, including after restart."""
    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    client = daemon.connect()
    history_project(project, tmp_path).save(client)
    runs = [successful_run(client) for _ in range(3)]
    run_ids = [run_id for run_id, _ in runs]
    artifacts = [client.call("ArtifactListRequest", runId=run_id).artifacts[0] for run_id in run_ids]
    # Object APIs can encode an empty ID vector alongside a run filter.
    by_run = client.call("ArtifactListRequest", runId=run_ids[0], artifactIds=[])
    assert [text(artifact.artifactId) for artifact in by_run.artifacts] == [text(artifacts[0].artifactId)]
    artifact_ids = [text(artifact.artifactId) for artifact in artifacts]
    assert len(set(artifact_ids)) == len(run_ids)
    words = [tuple(map(int, text(artifact.label).split("."))) for artifact in artifacts]
    assert words == sorted(words)
    assert all(sequence > 0 and counter == 0 for sequence, counter in words)
    assert all(text(artifact.members[0].path) == "report.txt" for artifact in artifacts)

    operation = new_id()
    cutoff = runs[1][1].endedAt + 1
    bodies = project / ".tsugumi/runs"
    removed_bytes = sum(f.stat().st_size for run_id in run_ids[:2]
                        for f in (bodies / run_id).rglob("*") if f.is_file())
    observer = daemon.connect()
    observer.ensure_subscription()
    deleted = client.call("RunHistoryDeleteRequest", opId=operation, endedBefore=cutoff)
    notification = observer.wait_notification(
        lambda n: n.valueType == NotificationPayload.RunHistoryDeleted, timeout=TIMEOUT)
    assert {text(run_id) for run_id in notification.value.runIds} == set(run_ids[:2])
    assert deleted.deletedRuns == 2 and deleted.freedBytes > 0
    assert listed(client) == [run_ids[2]]
    assert deleted.freedBytes >= removed_bytes > 0
    assert all(not (bodies / removed).exists() for removed in run_ids[:2])
    assert (bodies / run_ids[2]).is_dir()
    for run_id, artifact_id in zip(run_ids[:2], artifact_ids[:2]):
        with pytest.raises(RpcFailure) as failure:
            client.call("RunRecordRequest", runId=run_id, card=path("work"))
        assert failure.value.kind == "not_found"
        with pytest.raises(RpcFailure) as failure:
            client.call("ArtifactReadRequest", artifactId=artifact_id)
        assert failure.value.kind == "not_found"
    assert read_pages(client, "ArtifactReadRequest", page_bytes=4096,
                      artifactId=artifact_ids[2], member="report.txt").decode() == CONTENTS

    replay = client.call("RunHistoryDeleteRequest", opId=operation, endedBefore=cutoff)
    assert replay.deletedRuns == 2
    assert client.call("RunHistoryDeleteRequest", opId=new_id()).deletedRuns == 1
    daemon.restart()
    assert listed(daemon.connect()) == []
    daemon.stop()
    copied_project = tmp_path / "copy"
    copy_closed_project(project, copied_project)
    restored = core_factory(project_root=copied_project)
    client = restored.connect()
    assert listed(client) == []


def test_retry_all_run_deletion_after_restart_keeps_later_runs(core_factory, project, tmp_path):
    daemon = core_factory(mocked_builds=True, mocked_worker=True, fault="history_deletion")
    client = daemon.connect()
    history_project(project, tmp_path).save(client)
    first, _ = successful_run(client)
    operation = new_id()
    with pytest.raises((ConnectionError, TimeoutError)):
        client.call("RunHistoryDeleteRequest", opId=operation)
    daemon.restart()
    client = daemon.connect()
    later, _ = successful_run(client)
    result = client.call("RunHistoryDeleteRequest", opId=operation)
    assert result.deletedRuns == 1 and result.freedBytes > 0
    assert listed(client) == [later]
    assert not (project / ".tsugumi/artifacts" / first).exists()
    assert client.call("RunHistoryDeleteRequest", opId=operation).freedBytes == result.freedBytes


def test_immediate_reruns_after_finished_keep_accepting(core_factory, project, tmp_path):
    """A new run can be accepted immediately after each finished notification."""
    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    worker_project(client, project, tmp_path, [
        {"op": "output", "port": "out", "type": "string", "value": "finished"},
    ], recordIO="on")
    rev = client.open().snapshot.rev

    for _ in range(2):
        # RunFinished is sent just before the scheduler releases the active
        # run. The active-slot release has no separate notification, so a
        # brief busy reply is valid; a blocked acceptance is not.
        while True:
            try:
                accepted = client.call("RunRequest", baseRev=rev, opId=new_id(), origin="ui:test",
                                       card=path("work"))
                break
            except RpcFailure as failure:
                assert failure.kind == "busy"
        run_id = text(accepted.run.runId)
        note = client.wait_notification(
            lambda n: n.valueType == NotificationPayload.RunEvent
            and text(n.value.runId) == run_id and n.value.valueType == RunEventValue.RunFinished,
        )
        assert note.value.value.summary.status.state == RunState.succeeded


def test_category_deletion_preserves_other_categories_and_summary(core_factory, project, tmp_path):
    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    client = daemon.connect()
    graph = history_project(project, tmp_path)
    diagnostic = "no implementation selected"
    graph.card("batch", {"type": "code", "inputs": [{"name": "in"}]},
               outputs="table Outputs {} root_type Outputs;",
               plan=mock_plan([], execution_list=True, log=diagnostic))
    graph.connect("work", "doc", "batch", "in").save(client)
    source, _ = successful_run(client)
    before = client.call("RunRecordRequest", runId=source, card=path("work")).record
    assert before.outputs and before.outputs[0].artifacts
    project_id = daemon.ready["project_id"]

    with closing(Host(tmp_path / "host")) as host:
        with pytest.raises(HostFailure) as denied:
            HostConnection(dict(host.ready, user_token=host.ready["external_token"]))
        assert denied.value.code == FailureCode.permission_denied
        host.call("RegisterProjectRequest", projectId=project_id, endpoint=f"unix:{daemon.unix}")
        args = dict(projectId=project_id, runId=source)
        bodies = project / ".tsugumi/runs" / source
        output = bodies / "logs/output.log"
        assert output.stat().st_size > 0
        host.call("RunCategoryDeleteRequest", **args, category=RunRecordCategory.Logs, opId=new_id())
        assert not output.exists()
        assert not client.call("LogRangeRequest", runId=source, stream=LogStream.output).exists
        journal = client.call("LogRangeRequest", runId=source, stream=LogStream.journal)
        assert diagnostic in text(journal.text)
        artifact, = client.call("ArtifactListRequest", runId=source).artifacts
        artifact_id = text(artifact.artifactId)
        assert read_pages(client, "ArtifactReadRequest", artifactId=artifact_id,
                          member="report.txt").decode() == CONTENTS
        assert client.call("RunHistoryRequest", artifactsOnly=True).runs

        host.call("RunCategoryDeleteRequest", **args, category=RunRecordCategory.Artifacts, opId=new_id())
        assert not (project / ".tsugumi/artifacts" / source).exists()
        assert not client.call("ArtifactListRequest", artifactIds=[artifact_id]).artifacts
        assert not client.call("RunHistoryRequest", artifactsOnly=True).runs
        value, = client.call("RunRecordRequest", runId=source, card=path("work")).record.outputs
        unavailable, = value.artifacts
        assert text(unavailable.id) == artifact_id
        assert unavailable.state == ArtifactState.unavailable
        assert unavailable.label is None and unavailable.sizeBytes is None
        with pytest.raises(RpcFailure) as gone:
            client.call("ArtifactReadRequest", artifactId=artifact_id, member="report.txt")
        assert gone.value.kind == "not_found"
        host.call("RunCategoryDeleteRequest", **args, category=RunRecordCategory.Values, opId=new_id())

    assert not (bodies / "values").exists()
    after = client.call("RunRecordRequest", runId=source, card=path("work")).record
    assert not after.outputs
    assert after.summary.state == before.summary.state
    assert after.summary.durationMs == before.summary.durationMs


def test_crash_recovery_marks_the_started_local_invocation_failed(core_factory, project, tmp_path):
    from harness.scenario import Gate

    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    client = daemon.connect()
    gate = Gate(tmp_path, "worker")
    worker_project(client, project, tmp_path, [gate.action()])
    run_id = run(client)
    gate.wait(timeout=TIMEOUT)

    daemon.stop(crash=True)
    daemon.start()
    client = daemon.connect()
    assert client.call("RunStatusRequest", runId=run_id).state == RunState.failed
    record = client.call("RunRecordRequest", runId=run_id, card=path("work")).record
    assert text(record.summary.executionService) == "local"
    assert record.summary.state == CardState.failed
