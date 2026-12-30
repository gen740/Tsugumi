"""Recorded I/O is the sole source for exploratory step reuse."""

import sqlite3

import pytest

from harness.file_events import TIMEOUT
from harness.fixtures import add_worker
from harness.observations import decode_scalar
from harness.scenario import FILE_OUTPUT, Project, run as start
from harness.values import reference_json
from projects import card, card_in_card, conn, run_and_wait, wait_run, write
from Tsugumi.Data.CardState import CardState
from Tsugumi.RPC.ExperimentReuse import ExperimentReuse
from Tsugumi.RPC.NotificationPayload import NotificationPayload
from Tsugumi.RPC.RunEventValue import RunEventValue
from Tsugumi.RPC.RunRecordCategory import RunRecordCategory
from test_rpc_scheduler import record
from test_versions import notes
from tsugumi_client import RpcFailure, new_id, path, text
from Tsugumi.Data.RunState import RunState


def run_facts(client, project, status):
    run = text(status.runId)
    rows = notes(client, project, text(status.commit), run_ids=[run])
    return next(row.facts for row in rows if text(row.runId) == run)


def test_experiment_preview_tracks_available_recordings(core_factory, project, tmp_path):
    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    graph.card("merge", {"type": "merge", "recordIO": "on", "inputs": [{"name": "in"}]})
    graph.card("collect", {"type": "collect", "recordIO": "on"})
    graph.connect("start", "out", "merge", "in").connect("merge", "out", "collect", "in")
    for name, upstream in [("direct", "start"), ("next", "collect")]:
        add_worker(graph, name, tmp_path / name, [
            {"op": "output", "port": "out", "type": "string", "value": "same"},
        ], inputs=[{"name": "in"}])
        graph.connect(upstream, "out", name, "in")
    graph.save(client)

    def preview():
        plan = client.call("RunPlanRequest", card=path("start"), previewReuse=True)
        return {text(row.card.segments[0]): row.reason for row in plan.experiment}

    reasons = ExperimentReuse
    fixed = {"start": reasons.rerun_recording_off, "merge": reasons.rerun_routing,
             "collect": reasons.rerun_routing}
    assert preview() == {**fixed, "direct": reasons.rerun_no_recording, "next": reasons.rerun_no_recording}
    run, status = run_and_wait(client, "start")
    assert status.state == RunState.succeeded
    assert preview() == {**fixed, "direct": reasons.candidate, "next": reasons.pending_upstream}
    replay, status = run_and_wait(client, "start", reuse_recorded=True)
    assert status.state == RunState.succeeded
    for name in ("direct", "next"):
        assert text(record(client, replay, name).summary.reusedRun) == run
    client.call("RunCategoryDeleteRequest", runId=replay, category=RunRecordCategory.Values, opId=new_id())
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
            assert not row.reusedRun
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
    assert inputs(replay, "collect") == collected
    assert inputs(replay, "child/merge") == merged


@pytest.mark.parametrize("keep", [False, True])
def test_routing_cards_pass_current_artifact_to_reader(core_factory, project, tmp_path, keep):
    from tsugumi.builtin.Collected import CollectedT

    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_worker(graph, "source", tmp_path / "source", [
        {"op": "file", "port": "doc", "path": "data.txt", "text": "same", "keep": keep},
    ], inputs=[{"name": "go"}], outputs=FILE_OUTPUT, recordIO="off")
    graph.card("merge", {"type": "merge", "recordIO": "on", "inputs": [{"name": "in"}]})
    graph.card("mark", {"type": "checkpoint", "recordIO": "on"})
    graph.card("collect", {"type": "collect", "recordIO": "on"})
    add_worker(graph, "reader", tmp_path / "reader", [
        {"op": "open_artifact", "collected_input": "items", "member": "data.txt", "port": "out"},
    ], inputs=[{"name": "items"}])
    graph.connect("start", "out", "source", "go").connect("source", "doc", "merge", "in")
    graph.connect("merge", "out", "mark", "in").connect("mark", "out", "collect", "in")
    graph.connect("collect", "out", "reader", "items")
    graph.save(client)

    seen = set()
    for experiment in (False, True, False):
        run, status = run_and_wait(client, "start", reuse_recorded=experiment)
        assert status.state == RunState.succeeded, status.failure and text(status.failure.diagnostic)
        merge = record(client, run, "merge")
        mark = record(client, run, "mark")
        collect = record(client, run, "collect")
        reader = record(client, run, "reader")
        current = bytes(merge.inputs[0].inlineBytes)
        assert current not in seen
        seen.add(current)
        assert bytes(merge.outputs[0].inlineBytes) == bytes(mark.inputs[0].inlineBytes) == current
        assert bytes(mark.outputs[0].inlineBytes) == bytes(collect.inputs[0].inlineBytes) == current
        bundle = bytes(collect.outputs[0].inlineBytes)
        item, = CollectedT.InitFromPackedBuf(bundle).items
        assert bytes(item.bytes) == current
        assert bytes(reader.inputs[0].inlineBytes) == bundle
        assert not any(row.summary.reusedRun for row in (merge, mark, collect, reader))
        assert decode_scalar(bytes(reader.outputs[0].inlineBytes)) == "same"


def test_only_typed_artifact_references_participate_in_reuse_checks(core_factory, project, tmp_path):
    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_worker(graph, "source", tmp_path / "source", [
        {"op": "file", "port": "doc", "path": "data.txt", "text": "same", "keep": False},
    ], inputs=[{"name": "go"}], outputs=FILE_OUTPUT, recordIO="off")
    graph.connect("start", "out", "source", "go")
    blob = "table Blob { payload:[ubyte]; } table Outputs { doc:Blob; } root_type Outputs;"
    for name, op, schema in [("typed", "echo", FILE_OUTPUT), ("opaque", "wrap_bytes", blob)]:
        add_worker(graph, name, tmp_path / name, [{"op": op, "input": "in", "port": "doc"}],
                   inputs=[{"name": "in"}], outputs=schema)
        graph.connect("source", "doc", name, "in")
    graph.save(client)

    first, status = run_and_wait(client, "start")
    assert status.state == RunState.succeeded
    assert not client.call("ArtifactListRequest", runId=first).artifacts
    with pytest.raises(RpcFailure) as expired:
        client.call("RunPlanRequest", card=path("typed"), fromRun=first, propagate=False)
    assert expired.value.kind == "input_missing"
    previous = bytes(record(client, first, "typed").outputs[0].inlineBytes)
    replay, status = run_and_wait(client, "start", reuse_recorded=True)
    assert status.state == RunState.succeeded
    typed = record(client, replay, "typed")
    assert not typed.summary.reusedRun
    current = bytes(typed.inputs[0].inlineBytes)
    assert current != previous
    assert bytes(typed.outputs[0].inlineBytes) == current
    opaque = record(client, replay, "opaque")
    assert text(opaque.summary.reusedRun) == first
    assert bytes(opaque.inputs[0].inlineBytes) == current
    output, = opaque.outputs
    assert not output.artifacts
    decoded = reference_json(tmp_path / "decode", blob, bytes(output.inlineBytes), root_type="Blob")
    assert bytes(decoded["payload"]) == previous


def test_unwired_card_starts_fresh_regardless_of_previous_inputs(core_factory, project, tmp_path):
    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_worker(graph, "fit", tmp_path / "fit", [
        {"op": "output", "port": "out", "type": "string", "value": "fresh"},
    ], inputs=[{"name": "go"}])
    graph.card("after", {"type": "collect"}).connect("fit", "out", "after", "in")
    graph.save(client)

    def check_fresh(source):
        plan = client.call("RunPlanRequest", card=path("fit"), propagate=False,
                           previewReuse=True, fromRun=source, invocation=1)
        assert plan.startWithoutInputs
        assert not plan.inputRun and plan.inputInvocation is None
        assert plan.experiment[0].reason == ExperimentReuse.rerun_selected
        run = start(client, "fit", propagate=False, reuseRecorded=True, fromRun=source, invocation=1)
        status = wait_run(client, run)
        assert status.state == RunState.succeeded and status.partialRun and not status.usesPartialResult
        rows = client.call("RunLatestInvocationsRequest", runId=run).records
        assert [row.card.segments for row in rows] == [[b"fit"]]
        fit = record(client, run, "fit")
        assert not fit.inputs and not fit.summary.reusedRun
        assert decode_scalar(bytes(fit.outputs[0].inlineBytes)) == "fresh"
        facts = run_facts(client, project, status)
        assert not facts.whole and not facts.savedInputs
        assert not facts.inputRun and facts.inputInvocation is None
        return run

    first = check_fresh("999")
    check_fresh(first)
    graph.connect("start", "out", "fit", "go").save(client)
    assert not client.call("RunPlanRequest", card=path("fit")).startWithoutInputs
    with pytest.raises(RpcFailure) as changed:
        client.call("RunPlanRequest", card=path("fit"), fromRun=first)
    assert changed.value.kind == "input_missing"
    with pytest.raises(RpcFailure) as missing:
        start(client, "fit", propagate=False, reuseRecorded=True, fromRun=first)
    assert missing.value.kind == "input_missing"
    wired, status = run_and_wait(client, "start")
    assert status.state == RunState.succeeded
    assert record(client, wired, "fit").summary.recordedInputs == [b"go"]
    graph.connections.pop()
    graph.save(client)
    check_fresh(wired)
    client.call("RunCategoryDeleteRequest", runId=wired, category=RunRecordCategory.Values, opId=new_id())
    check_fresh(wired)


def test_whole_trial_depends_on_actual_reuse_including_leaf_outputs(core_factory, project, tmp_path):
    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_worker(graph, "leaf", tmp_path / "leaf", [
        {"op": "output", "port": "out", "type": "string", "value": "done"},
    ], inputs=[{"name": "go"}])
    graph.connect("start", "out", "leaf", "go").save(client)
    for experiment, reused in [(True, False), (True, True), (False, False)]:
        run, status = run_and_wait(client, "start", reuse_recorded=experiment)
        assert status.state == RunState.succeeded and status.partialRun == experiment
        assert bool(record(client, run, "leaf").summary.reusedRun) == reused
        assert status.usesPartialResult == reused
        facts = run_facts(client, project, status)
        assert facts.whole == (not reused) and facts.savedInputs == reused
        assert not facts.inputRun and facts.inputInvocation is None


def test_only_a_propagating_root_trigger_starts_a_whole_trial(core_factory, project):
    write(project, defs={"start": {"type": "trigger"}, "sink": {"type": "collect"}},
          cards=[card("start", "start"), card("sink", "sink"),
                 card_in_card("child", [card("go", "start"), card("inner", "sink")],
                              [conn("go", "out", "inner", "in")], {})],
          conns=[conn("start", "out", "sink", "in")])
    client = core_factory(mocked_builds=True).connect()
    for target, propagate, whole in [("start", True, True), ("start", False, False),
                                     ("child", True, False), ("child/go", True, False)]:
        _, status = run_and_wait(client, target, propagate=propagate)
        assert status.state == RunState.succeeded
        assert run_facts(client, project, status).whole == whole


def test_card_start_replays_exact_inputs_without_reusing_target_or_running_downstream(core_factory, project, tmp_path):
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

    def preview(**fields):
        return client.call("RunPlanRequest", card=path("fit"), propagate=False, **fields)

    for fields in ({}, {"invocation": 1}):
        plan = preview(fromRun=first, **fields)
        assert text(plan.inputRun) == first and plan.inputInvocation == 1
        assert [row.segments for row in plan.targets] == [[b"fit"]]
    assert text(client.call("RunStatusRequest").runId) == first
    with pytest.raises(RpcFailure) as invalid:
        preview(invocation=1)
    assert invalid.value.kind == "invalid_request"
    with pytest.raises(RpcFailure) as absent:
        preview(fromRun=first, invocation=999)
    assert absent.value.kind == "input_missing"
    single = start(client, "fit", propagate=False, **selected)
    status = wait_run(client, single)
    assert status.state == RunState.succeeded and status.partialRun and status.usesPartialResult
    rows = client.call("RunLatestInvocationsRequest", runId=single).records
    assert [row.card.segments for row in rows] == [[b"fit"]]
    assert not record(client, single, "fit").summary.reusedRun
    assert record(client, single, "fit").summary.recordedInputs == [b"in"]
    continued = start(client, "fit", propagate=True, fromRun=first, reuseRecorded=True)
    status = wait_run(client, continued)
    assert status.state == RunState.succeeded
    facts = run_facts(client, project, status)
    assert not facts.whole and facts.savedInputs
    assert text(facts.inputRun) == first and facts.inputInvocation == 1
    assert record(client, continued, "plot").summary.invocation == 1
    with pytest.raises(RpcFailure):
        start(client, "fit", fromRun=first, reuseRecorded=True, invocation=999)
    client.call("RunCategoryDeleteRequest", runId=first, category=RunRecordCategory.Values, opId=new_id())
    with pytest.raises(RpcFailure) as expired:
        preview(fromRun=first)
    assert expired.value.kind == "input_missing"
    with pytest.raises(RpcFailure) as missing:
        start(client, "fit", propagate=False, **selected)
    assert missing.value.kind == "input_missing"


def test_failed_workflow_reuses_only_matching_recorded_steps(core_factory, project, tmp_path):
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
