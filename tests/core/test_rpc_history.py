"""Recorded values, artifacts and logs observed through public RPC."""

import os
import time
from uuid import UUID, uuid4

import pytest

from harness.artifact_faults import corrupt_retained_file
from harness.fixtures import worker_project
from harness.observations import read_pages
from harness.scenario import FILE_OUTPUT, Gate, run, wait_run
from projects import builtin_project, run_and_wait
from tsugumi_client import RpcFailure, new_id, path, text
from Tsugumi.Data.CardState import CardState
from Tsugumi.Data.LogStream import LogStream
from Tsugumi.Data.RunState import RunState


CONTENTS = "".join(f"line {i:05d} 日本語テキスト\n" for i in range(20000))


def test_failed_cache_clear_omits_reclaimed_size(core_factory, project, tmp_path):
    if os.geteuid() == 0:
        pytest.skip("root can remove files from a read-only directory")
    client = core_factory(args=["--gcroots-dir", str(tmp_path / "gcroots")]).connect()
    retained = project / ".tsugumi" / "cache" / "retained"
    retained.mkdir(parents=True, exist_ok=True)
    payload = retained / "entry"
    payload.write_bytes(b"retained")
    retained.chmod(0o500)
    try:
        result = client.call("ProjectCacheClearRequest", opId=new_id())
        assert "build-cache" in [text(label) for label in result.retained]
        assert payload.is_file()
        assert result.freedBytes is None
    finally:
        retained.chmod(0o700)


@pytest.mark.parametrize("record_io", [False, True], ids=["artifact-only", "recorded-value"])
def test_artifacts_survive_without_value_recording(core_factory, project, tmp_path, record_io):
    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    client = daemon.connect()
    worker_project(client, project, tmp_path, [
        {"op": "file", "port": "doc", "path": "big.txt", "text": CONTENTS},
    ], outputs=FILE_OUTPUT, recordIO="on" if record_io else "off")
    run_id = run(client)
    assert wait_run(client, run_id).state == RunState.succeeded
    client.call("ProjectCacheClearRequest", opId=new_id())
    daemon.restart()
    client = daemon.connect()
    record = client.call("RunRecordRequest", runId=run_id, card=path("work"))
    assert bool(record.recordingDisabled) is not record_io
    assert len(record.record.outputs) == int(record_io)
    artifact, = client.call("ArtifactListRequest", runId=run_id, card=path("work")).artifacts
    artifact_id = text(artifact.artifactId)
    assert UUID(artifact_id).version == 4
    sequence, counter = map(int, text(artifact.label).split("."))
    assert sequence > 0 and counter == 0
    assert artifact.sizeBytes == len(CONTENTS.encode())
    assert text(artifact.treeHash).startswith("tree:")
    directory = project / ".tsugumi" / "artifacts" / run_id / "work" / "@1" / text(artifact.label).split(".")[1]
    assert directory.stat().st_mode & 0o222 == 0
    assert (directory / "big.txt").stat().st_mode & 0o222 == 0
    if record_io:
        value_artifact, = record.record.outputs[0].artifacts
        assert text(value_artifact.id) == artifact_id
        assert value_artifact.sizeBytes == artifact.sizeBytes
    contents = read_pages(client, "ArtifactReadRequest", page_bytes=65536,
                          artifactId=artifact_id, member="big.txt")
    assert contents.decode() == CONTENTS
    assert client.call("RunHistoryDeleteRequest", opId=new_id()).deletedRuns == 1
    assert not directory.exists()


def test_artifact_members_cannot_escape_the_artifact(core_factory, project, tmp_path):
    """An artifact read cannot reach a path outside the selected artifact."""
    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    worker_project(client, project, tmp_path, [
        {"op": "file", "port": "doc", "path": "report.txt", "text": "retained"},
    ], outputs=FILE_OUTPUT)
    run_id = run(client)
    assert wait_run(client, run_id).state == RunState.succeeded
    artifact = client.call("ArtifactListRequest", runId=run_id).artifacts[0]

    with pytest.raises(RpcFailure) as failure:
        client.call("ArtifactReadRequest", artifactId=text(artifact.artifactId), member="../../outside.txt")
    assert failure.value.kind in {"invalid_path", "invalid_request", "not_found"}
    assert read_pages(client, "ArtifactReadRequest", artifactId=text(artifact.artifactId), member="report.txt") == b"retained"


def test_broken_artifact_stays_listed_and_requires_explicit_open(core_factory, project, tmp_path):
    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    original = f"unique retained output {new_id()}\n".encode()
    worker_project(client, project, tmp_path, [
        {"op": "file", "port": "doc", "path": "report.txt", "text": original.decode()},
        {"op": "file", "port": "doc", "path": "other.txt", "text": "healthy"},
    ], outputs=FILE_OUTPUT)
    run_id = run(client)
    status = wait_run(client, run_id)
    assert status.state == RunState.succeeded, vars(status.failure) if status.failure else None
    artifact, sibling = client.call("ArtifactListRequest", runId=run_id).artifacts
    assert artifact.broken is False and sibling.broken is False
    artifact_id = text(artifact.artifactId)
    client.call("ProjectCacheClearRequest", opId=new_id())
    assert read_pages(client, "ArtifactReadRequest", artifactId=artifact_id, member="report.txt",
                      verify_integrity=True) == original

    corrupt_retained_file(project / ".tsugumi/artifacts" / run_id / "work/@1" / text(artifact.label).split(".")[1],
                          original)

    with pytest.raises(RpcFailure) as failure:
        client.call("ArtifactReadRequest", artifactId=artifact_id, member="report.txt")
    assert failure.value.kind == "integrity_error"
    broken, healthy = client.call("ArtifactListRequest", runId=run_id).artifacts
    assert broken.broken is True and healthy.broken is False
    assert text(broken.artifactId) == artifact_id and broken.treeHash == artifact.treeHash
    assert broken.members[0].hash != artifact.members[0].hash
    page = client.call("ArtifactReadRequest", artifactId=artifact_id, member="report.txt",
                       openAnyway=True, limitBytes=5)
    assert page.broken is True and page.hash == broken.members[0].hash
    assert read_pages(client, "ArtifactReadRequest", artifactId=artifact_id, member="report.txt",
                      openAnyway=True, verify_integrity=True) == original + b"\ncorrupted after retention\n"
    with pytest.raises(RpcFailure) as denied:
        client.call("ArtifactReadRequest", artifactId=artifact_id, member="report.txt")
    assert denied.value.kind == "integrity_error"
    listed, = client.call("ArtifactListRequest", artifactIds=[artifact_id]).artifacts
    assert listed.broken is True

    directory = project / text(artifact.relativeLocation)
    member = directory / "report.txt"
    member.chmod(0o600)
    member.write_bytes(original)
    restored, = client.call("ArtifactListRequest", artifactIds=[artifact_id]).artifacts
    assert restored.broken is False
    assert client.call("ArtifactReadRequest", artifactId=artifact_id, member="report.txt").broken is False

    directory.rename(directory.with_name("removed"))
    missing, healthy = client.call("ArtifactListRequest", runId=run_id).artifacts
    assert missing.broken is True and not missing.members and healthy.broken is False


def test_log_paging_keeps_utf8_boundaries(core_factory, project, tmp_path):
    """Paged logs preserve every multibyte character exactly once."""
    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    expected = "日本語🌱 café\n" * 200
    worker_project(client, project, tmp_path, [
        {"op": "log", "stream": "stdout", "text": expected[:-1]},
        {"op": "output", "port": "out", "type": "string", "value": "done"},
    ])
    run_id = run(client)
    assert wait_run(client, run_id).state == RunState.succeeded

    pages = []
    offset = 0
    while True:
        page = client.call("LogRangeRequest", runId=run_id, card=path("work"), invocation=1,
                           stream=1, offset=offset, limitBytes=97)
        content = text(page.text)
        assert page.nextOffset == offset + len(content.encode())
        pages.append(content)
        if page.nextOffset >= page.sizeBytes:
            break
        assert page.nextOffset > offset
        offset = page.nextOffset
    assert "".join(pages) == expected



def test_live_log_is_bounded_when_recording_is_disabled(core_factory, project, tmp_path):
    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    gate = Gate(tmp_path, "worker-gate")
    limit = 8 << 20
    worker_project(
        client, project, tmp_path,
        [{"op": "log", "text": "a" * 4095}] * ((9 << 20) // 4096)
        + [gate.action(), {"op": "output", "port": "out", "type": "string", "value": "done"}],
        recordLogs="off",
    )
    run_id = run(client)
    try:
        deadline = time.monotonic() + 40
        location = dict(runId=run_id, card=path("work"), invocation=1,
                        stream=LogStream.output, limitBytes=1024)
        while True:
            live = client.call("LogRangeRequest", live=True, **location)
            assert (live.sizeBytes or 0) <= limit
            if live.logTruncatedAtBytes:
                break
            assert time.monotonic() < deadline
            time.sleep(0.05)
        assert live.sizeBytes == live.logTruncatedAtBytes == limit
        assert not client.call("LogRangeRequest", **location).sizeBytes
    finally:
        gate.release()
    assert wait_run(client, run_id).state == RunState.succeeded


def test_a_client_opening_later_gets_each_cards_latest_invocation(core_factory, project):
    """A newly connected client restores one latest invocation for every card."""
    builtin_project(project)
    daemon = core_factory()
    client = daemon.connect()
    run_id, status = run_and_wait(client, "start")
    assert status.state == RunState.succeeded

    later = daemon.connect()
    page = later.call("RunLatestInvocationsRequest", runId=run_id)
    records = {"/".join(text(segment) for segment in record.card.segments): record for record in page.records}
    assert len(records) == len(page.records)
    assert {"src", "out"} <= records.keys()
    assert all(records[name].state == CardState.succeeded and records[name].invocation == 1
               for name in ("src", "out"))
    for invalid in ("12", run_id[:8], "A" + run_id[1:]):
        with pytest.raises(RpcFailure) as failure:
            later.call("RunLatestInvocationsRequest", runId=invalid)
        assert failure.value.kind == "invalid_request"
    with pytest.raises(RpcFailure) as failure:
        later.call("RunLatestInvocationsRequest", runId=str(uuid4()))
    assert failure.value.kind == "not_found"
