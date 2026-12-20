"""Recorded I/O is the sole source for exploratory step reuse."""

import sqlite3

import pytest

from harness.file_events import TIMEOUT
from harness.scenario import Project, run as start
from projects import card, card_in_card, conn, run_and_wait, wait_run, write
from Tsugumi.Data.CardState import CardState
from Tsugumi.RPC.ExperimentReuse import ExperimentReuse
from Tsugumi.RPC.NotificationPayload import NotificationPayload
from Tsugumi.RPC.RunEventValue import RunEventValue
from Tsugumi.RPC.RunRecordCategory import RunRecordCategory
from test_rpc_scheduler import record
from tsugumi_client import RpcFailure, new_id, path, text
from Tsugumi.Data.RunState import RunState


def test_experiment_preview_tracks_available_recordings(core_factory, project):
    write(project, defs={
        "start": {"type": "trigger"},
        "off": {"type": "collect", "recordIO": "off"},
        "saved": {"type": "collect", "recordIO": "on"},
    }, cards=[card("start", "start"), card("off", "off"), card("direct", "saved"), card("next", "saved")],
        conns=[conn("start", "out", "off", "in"), conn("start", "out", "direct", "in"),
               conn("off", "out", "next", "in")])
    client = core_factory().connect()

    def preview():
        plan = client.call("RunPlanRequest", card=path("start"), previewReuse=True)
        return {text(row.card.segments[0]): row.reason for row in plan.experiment}

    reasons = ExperimentReuse
    assert preview() == {"start": reasons.rerun_recording_off, "direct": reasons.rerun_no_recording,
                         "off": reasons.rerun_recording_off,
                         "next": reasons.rerun_no_recording}
    run, status = run_and_wait(client, "start")
    assert status.state == RunState.succeeded
    assert preview() == {"start": reasons.rerun_recording_off, "direct": reasons.candidate,
                         "off": reasons.rerun_recording_off,
                         "next": reasons.pending_upstream}
    client.call("RunCategoryDeleteRequest", runId=run, category=RunRecordCategory.Values, opId=new_id())
    assert preview()["next"] == reasons.rerun_no_recording


def test_nested_recordings_survive_restart(core_factory, project):
    write(
        project,
        defs={
            "start": {"type": "trigger"},
            "collect": {"type": "collect", "recordIO": "on"},
            "merge": {"type": "merge", "recordIO": "on", "maxRuns": 2,
                      "inputs": [{"name": "a"}, {"name": "b"}]},
        },
        cards=[
            card("start", "start"),
            card("collect", "collect"),
            card_in_card("child", [card("merge", "merge")], [],
                         {"inputs": {port: {"card": "merge", "port": port}
                                     for port in ("a", "b")}}),
        ],
        conns=[conn("start", "out", "collect", "in"),
               conn("start", "out", "child", "a"),
               conn("start", "out", "child", "b")],
    )
    daemon = core_factory()
    client = daemon.connect()
    run, status = run_and_wait(client, "start")
    assert status.state == RunState.succeeded, status.failure and text(status.failure.diagnostic)
    with sqlite3.connect(project / ".tsugumi" / "runs.sqlite") as db:
        assert not db.execute("SELECT 1 FROM sqlite_master WHERE name='last_inputs'").fetchall()
    assert not (project / ".tsugumi" / "last-inputs").exists()

    def inputs(run_id, card_path):
        rows = client.call("RunInvocationsRequest", runId=run_id,
                           card=path(*card_path.split("/"))).records or []
        values = {}
        for row in rows:
            retained = record(client, run_id, card_path, row.invocation).inputs
            assert set(row.recordedInputs) == {v.name for v in retained}
            values.update({text(v.name): bytes(v.inlineBytes) for v in retained})
        return values

    collected = inputs(run, "collect")
    merged = inputs(run, "child/merge")
    assert collected.keys() == {"in"}
    assert merged.keys() == {"a", "b"}
    # A Card in Card's own path points to the records of its inner Cards.
    with pytest.raises(RpcFailure) as failure:
        client.call("RunRecordRequest", runId=run, card=path("child"))
    assert failure.value.kind == "not_found"
    assert failure.value.args_map["inner_cards"] == "child/merge"
    assert '"segments": ["child", "merge"]' in failure.value.diagnostic

    daemon.restart()
    client = daemon.connect()
    assert inputs(run, "child/merge") == merged
    replay = start(client, "start", reuseRecorded=True)
    assert wait_run(client, replay).state == RunState.succeeded
    for card_path, expected in (("collect", collected), ("child/merge", merged)):
        assert inputs(replay, card_path) == expected
        assert text(record(client, replay, card_path).summary.reusedRun) == run

def test_card_start_replays_exact_inputs_without_reusing_target_or_running_downstream(core_factory, project, tmp_path):
    from harness.fixtures import add_worker

    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_worker(graph, "source", tmp_path / "source", [
        {"op": "output", "port": "out", "type": "string", "value": "sample"},
    ], inputs=[{"name": "go"}])
    graph.connect("start", "out", "source", "go")
    for node, upstream in [("fit", "source"), ("plot", "fit")]:
        add_worker(graph, node, tmp_path / node, [
            {"op": "echo", "input": "in", "port": "out"},
        ], inputs=[{"name": "in"}])
        graph.connect(upstream, "out", node, "in")
    graph.save(client)
    first, status = run_and_wait(client, "start")
    assert status.state == RunState.succeeded
    selected = dict(fromRun=first, invocation=1, reuseRecorded=True)
    single = start(client, "fit", propagate=False, **selected)
    status = wait_run(client, single)
    assert status.state == RunState.succeeded and status.partialRun and status.usesPartialResult
    rows = client.call("RunLatestInvocationsRequest", runId=single).records
    assert [row.card.segments for row in rows] == [[b"fit"]]
    assert not record(client, single, "fit").summary.reusedRun
    assert record(client, single, "fit").summary.recordedInputs == [b"in"]
    continued = start(client, "fit", propagate=True, **selected)
    assert wait_run(client, continued).state == RunState.succeeded
    assert record(client, continued, "plot").summary.invocation == 1
    with pytest.raises(RpcFailure):
        start(client, "fit", fromRun=first, reuseRecorded=True, invocation=999)
    client.call("RunCategoryDeleteRequest", runId=first, category=RunRecordCategory.Values, opId=new_id())
    with pytest.raises(RpcFailure):
        start(client, "fit", propagate=False, **selected)


def test_failed_workflow_reuses_only_matching_recorded_steps(core_factory, project, tmp_path):
    from harness.fixtures import add_worker

    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_worker(graph, "producer", tmp_path / "producer", [
        {"op": "output", "port": "out", "type": "string", "value": "one"},
    ], inputs=[{"name": "go"}])
    graph.connect("start", "out", "producer", "go")
    add_worker(graph, "consumer", tmp_path / "consumer", [
        {"op": "failure", "message": "unfinished step"},
    ], inputs=[{"name": "in"}])
    graph.connect("producer", "out", "consumer", "in").save(client)
    first, status = run_and_wait(client, "start")
    assert status.state == RunState.failed
    note = client.wait_notification(
        lambda n: n.valueType == NotificationPayload.RunEvent and text(n.value.runId) == first
        and n.value.valueType == RunEventValue.RunCardChanged
        and n.value.value.invocation.card.segments == [b"consumer"]
        and n.value.value.invocation.state == CardState.failed, timeout=TIMEOUT)
    assert note.value.value.invocation.recordedInputs == [b"in"]
    assert not note.value.value.invocation.recordedOutputs
    assert record(client, first, "consumer").summary.recordedInputs == [b"in"]

    graph.cards["consumer"][0]["maxRuns"] = 2
    graph.save(client)
    again = start(client, "start", reuseRecorded=True)
    status = wait_run(client, again)
    assert status.state == RunState.failed and status.partialRun
    producer = record(client, again, "producer").summary
    assert text(producer.reusedRun) == first
    assert producer.recordedOutputs == [b"out"]
    assert not record(client, again, "consumer").summary.reusedRun

    client.call("RunCategoryDeleteRequest", runId=again, category=RunRecordCategory.Values, opId=new_id())
    latest = client.call("RunLatestInvocationsRequest", runId=again).records
    assert latest and all(not row.recordedInputs and not row.recordedOutputs for row in latest)
    third = start(client, "start", reuseRecorded=True)
    assert wait_run(client, third).state == RunState.failed
    assert not record(client, third, "producer").summary.reusedRun
    normal, status = run_and_wait(client, "start")
    assert status.state == RunState.failed and not status.partialRun
    assert not record(client, normal, "producer").summary.reusedRun


def test_reuse_matches_arriving_artifacts_by_content_and_checks_retained_outputs(core_factory, project, tmp_path):
    from harness.fixtures import add_worker
    from harness.scenario import FILE_OUTPUT

    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})

    def producer(contents):
        add_worker(graph, "source", tmp_path / "source", [
            {"op": "file", "port": "doc", "path": "in.txt", "text": contents},
        ], inputs=[{"name": "go"}], outputs=FILE_OUTPUT, recordIO="off")

    producer("original")
    graph.connect("start", "out", "source", "go")
    add_worker(graph, "work", tmp_path / "work", [
        {"op": "file", "port": "doc", "path": "out.txt", "text": "result"},
    ], inputs=[{"name": "in"}], outputs=FILE_OUTPUT)
    graph.connect("source", "doc", "work", "in").save(client)

    def execute():
        run_id = start(client, "start", reuseRecorded=True)
        status = wait_run(client, run_id)
        assert status.state == RunState.succeeded, text(status.failure.diagnostic)
        source = record(client, run_id, "source").summary
        assert not source.reusedRun and not source.recordedOutputs
        return run_id, record(client, run_id, "work").summary.reusedRun

    first, previous = execute()
    assert not previous
    again, previous = execute()
    assert text(previous) == first
    ids = [text(client.call("ArtifactListRequest", runId=r, card=path("source")).artifacts[0].artifactId)
           for r in (first, again)]
    assert ids[0] != ids[1]

    producer("changed")
    graph.save(client)
    changed, previous = execute()
    assert not previous
    client.call("RunCategoryDeleteRequest", runId=changed, category=RunRecordCategory.Artifacts, opId=new_id())
    _, previous = execute()
    assert not previous


def test_changed_definition_executes_and_equal_outputs_still_match_downstream(core_factory, project, tmp_path):
    from harness.fixtures import add_worker

    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_worker(graph, "source", tmp_path / "source", [
        {"op": "output", "port": "out", "type": "string", "value": "same"},
    ], inputs=[{"name": "go"}])
    graph.connect("start", "out", "source", "go")
    add_worker(graph, "sink", tmp_path / "sink", [
        {"op": "echo", "input": "in", "port": "out"},
    ], inputs=[{"name": "in"}])
    graph.connect("source", "out", "sink", "in").save(client)
    first, status = run_and_wait(client, "start")
    assert status.state == RunState.succeeded
    graph.cards["source"][0]["maxRuns"] = 2
    graph.save(client)
    second, status = run_and_wait(client, "start", reuse_recorded=True)
    assert status.state == RunState.succeeded
    assert not record(client, second, "source").summary.reusedRun
    assert text(record(client, second, "sink").summary.reusedRun) == first

    # A connected Code Card can import the producer's Nix exports. A change
    # to those sources also changes the downstream evaluation definition.
    graph.cards["source"][1]["revision.txt"] = "updated source"
    graph.save(client)
    third, status = run_and_wait(client, "start", reuse_recorded=True)
    assert status.state == RunState.succeeded
    assert not record(client, third, "source").summary.reusedRun
    assert not record(client, third, "sink").summary.reusedRun
