"""Checkpoint Cards: reached, not reached, the expanded text and forwarding."""

import flatbuffers
import pytest

from harness.fixtures import add_worker
from harness.scenario import Project
from projects import run_and_wait, start_run, wait_run_notification
from test_rpc_scheduler import add_code, record, records
from tsugumi_client import enum_name, path, text
from Tsugumi.Data.DiagnosticCode import DiagnosticCode
from Tsugumi.Data.CardState import CardState
from Tsugumi.Data.RunState import RunState
from Tsugumi.RPC.ExperimentReuse import ExperimentReuse
from Tsugumi.RPC.NotificationPayload import NotificationPayload
from Tsugumi.RPC.RunEventValue import RunEventValue

METRICS = """
table Inner { loss:double; }
table Metrics { name:string; epoch:int; metrics:Inner; }
table Outputs { out:Metrics; }
root_type Outputs;
"""


def metrics(name: str, epoch: int, loss: float) -> bytes:
    b = flatbuffers.Builder(64)
    b.StartObject(1)
    b.PrependFloat64Slot(0, loss, 0.0)
    inner = b.EndObject()
    label = b.CreateString(name)
    b.StartObject(3)
    b.PrependUOffsetTRelativeSlot(0, label, 0)
    b.PrependInt32Slot(1, epoch, 0)
    b.PrependUOffsetTRelativeSlot(2, inner, 0)
    b.Finish(b.EndObject())
    return bytes(b.Output())


def checkpoint(title="", body="", sound="dekita"):
    return {"type": "checkpoint", "recordIO": "on",
            "notification": {"title": title, "body": body, "sound": sound}}


def reached(c, run):
    return c.call("RunCheckpointsRequest", runId=run).checkpoints or []


def diagnostics(c, card):
    for r in c.call("ProjectInspectRequest").resolution:
        if [text(s) for s in r.card.segments] == [card]:
            return {enum_name(DiagnosticCode, d.code): text(d.message) for d in r.diagnostics}
    raise KeyError(card)


def test_a_reached_checkpoint_records_and_announces_the_expanded_text(core_factory, project, tmp_path):
    c = core_factory(mocked_builds=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_code(graph, tmp_path, "train", inputs=["go"], outputs=METRICS,
             values=[("out", metrics("resnet", 3, 0.25))])
    graph.card("done", checkpoint("${input.name} done",
                                  "loss ${input.metrics.loss} at ${input.epoch}; ${input.missing}|"))
    add_code(graph, tmp_path, "after", inputs=["in"])
    graph.connect("start", "out", "train", "go")
    graph.connect("train", "out", "done", "in").connect("done", "out", "after", "in").save(c)
    c.ensure_subscription()

    assert diagnostics(c, "done") == {"checkpoint_field": "${input.missing}: the input has no such field"}
    run, status = run_and_wait(c, "start")
    assert status.state == RunState.succeeded, status.failure

    note = c.wait_notification(
        lambda n: n.valueType == NotificationPayload.RunEvent and text(n.value.runId) == run
        and n.value.valueType == RunEventValue.RunCheckpointReached, timeout=30)
    event = note.value.value.checkpoint
    point, = reached(c, run)
    for got in (event, point, record(c, run, "done").checkpoint):
        assert [text(s) for s in got.card.segments] == ["done"]
        assert got.invocation == 1
        assert got.reachedAt > 0
        assert text(got.title) == "resnet done"
        assert text(got.body) == "loss 0.25 at 3; |"
        assert text(got.sound) == "dekita"

    # It passes on what reached it unchanged, so the Card after it runs.
    incoming, = record(c, run, "done").inputs
    outgoing, = record(c, run, "done").outputs
    assert bytes(incoming.inlineBytes) == bytes(outgoing.inlineBytes)
    passed, = record(c, run, "after").inputs
    assert bytes(passed.inlineBytes) == bytes(outgoing.inlineBytes)


def test_whole_input_and_title_fallback(core_factory, project, tmp_path):
    c = core_factory(mocked_builds=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_code(graph, tmp_path, "train", inputs=["go"], outputs=METRICS, values=[("out", metrics("a", 1, 0.5))])
    graph.card("mark", checkpoint(body="got ${input} ${not.a.field} ${input.}", sound=""))
    graph.connect("start", "out", "train", "go")
    graph.connect("train", "out", "mark", "in").save(c)

    run, status = run_and_wait(c, "start")
    assert status.state == RunState.succeeded, status.failure
    point, = reached(c, run)
    assert text(point.title) == "mark"
    assert text(point.body) == 'got {"name": "a","epoch": 1,"metrics": {"loss": 0.5}} ${not.a.field} ${input.}'
    assert text(point.sound) == ""


@pytest.mark.parametrize("record_io", ["on", "off"])
def test_experiment_notifies_once_per_arrival_with_a_reused_source(core_factory, project, tmp_path, record_io):
    c = core_factory(mocked_builds=True, mocked_worker=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_worker(graph, "source", tmp_path / "source", [
        {"op": "output", "port": "out", "type": "string", "value": "same"},
    ], inputs=[{"name": "go"}], outputs="""
        table Value { value:string; }
        table Outputs { out:Value; unused:Value; }
        root_type Outputs;
    """)
    graph.card("merge", {"type": "merge", "maxRuns": 2, "inputs": [{"name": "a"}, {"name": "b"}]})
    graph.card("mark", dict(checkpoint("got ${input.value}"), maxRuns=2, recordIO=record_io))
    graph.card("skipped", checkpoint("never"))
    graph.connect("start", "out", "source", "go")
    for port in ("a", "b"):
        graph.connect("source", "out", "merge", port)
    graph.connect("merge", "out", "mark", "in")
    graph.connect("source", "unused", "skipped", "in").save(c)

    def check_run(experiment):
        run = start_run(c, "start", reuse_recorded=experiment)
        assert wait_run_notification(c, run, timeout=30).state == RunState.succeeded
        assert [r.state for r in records(c, run, "skipped")] == [CardState.skipped]
        events = [n.value.value.checkpoint for n in list(c.notifications)
                  if n.valueType == NotificationPayload.RunEvent and text(n.value.runId) == run
                  and n.value.valueType == RunEventValue.RunCheckpointReached]
        for points in (reached(c, run), events):
            assert sorted((text(p.card.segments[0]), p.invocation, text(p.title)) for p in points) == [
                ("mark", 1, "got same"), ("mark", 2, "got same")]
        for invocation in (1, 2):
            saved = record(c, run, "mark", invocation)
            assert not saved.summary.reusedRun
            assert saved.checkpoint.invocation == invocation
            if record_io == "on":
                assert bytes(saved.inputs[0].inlineBytes) == bytes(saved.outputs[0].inlineBytes)
            else:
                assert not saved.inputs and not saved.outputs
        return run

    first = check_run(False)
    plan = c.call("RunPlanRequest", card=path("start"), previewReuse=True)
    reasons = {text(row.card.segments[0]): row.reason for row in plan.experiment}
    assert reasons["mark"] == reasons["skipped"] == ExperimentReuse.rerun_routing
    replay = check_run(True)
    assert text(record(c, replay, "source").summary.reusedRun) == first


def test_a_checkpoint_after_a_failure_sends_and_records_nothing(core_factory, project, tmp_path):
    c = core_factory(mocked_builds=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_code(graph, tmp_path, "broken", inputs=["go"], outputs=METRICS, values=[("unknown", b"bad")])
    graph.card("done", checkpoint("never"))
    graph.connect("start", "out", "broken", "go")
    graph.connect("broken", "out", "done", "in").save(c)
    c.ensure_subscription()

    run, status = run_and_wait(c, "start")
    assert status.state == RunState.failed
    assert [row.state for row in records(c, run, "done")] == [CardState.blocked]
    assert reached(c, run) == []
    assert not any(n.valueType == NotificationPayload.RunEvent
                   and n.value.valueType == RunEventValue.RunCheckpointReached
                   for n in list(c.notifications))


def test_project_sounds_are_the_sound_files_under_sounds(core_factory, project):
    """sounds/ is part of the project: every file under it is listed, at any
    depth; sound files elsewhere in the project are not."""
    for rel in ("sounds/bell.wav", "sounds/alarms/deep/Gong.AIFF", "sounds/README.md",
                "data/other.wav", "results/sounds/bell.wav"):
        (project / rel).parent.mkdir(parents=True, exist_ok=True)
        (project / rel).write_bytes(b"RIFF")
    c = core_factory().connect()
    listed = {text(s.path) for s in c.call("ProjectInspectRequest").sources}
    assert {"sounds/bell.wav", "sounds/alarms/deep/Gong.AIFF", "sounds/README.md"} <= listed
    assert not {"data/other.wav", "results/sounds/bell.wav"} & listed


def test_sound_must_name_a_preset_or_a_file_under_sounds(core_factory, project, tmp_path):
    for rel in ("sounds/bell.wav", "sounds/alarms/gong.aiff"):
        (project / rel).parent.mkdir(parents=True, exist_ok=True)
        (project / rel).write_bytes(b"RIFF")
    c = core_factory(mocked_builds=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    sounds = {"bell": "sounds/bell.wav", "gong": "sounds/alarms/gong.aiff",
              "preset": "kirari", "gone": "sounds/none.wav",
              # A sound file outside sounds/ is not a project sound.
              "card": "definitions/card/bell.wav"}
    for name, sound in sounds.items():
        graph.card(name, checkpoint(sound=sound),
                   sources={"bell.wav": "RIFF"} if name == "card" else None)
        graph.connect("start", "out", name, "in")
    graph.save(c)

    for name in ("bell", "gong", "preset"):
        assert "checkpoint_sound" not in diagnostics(c, name), name
    for name in ("gone", "card"):
        assert diagnostics(c, name)["checkpoint_sound"] == sounds[name] + ": no such sound in sounds/"
    # A warning: the run still reaches every checkpoint with its sound as written.
    run, status = run_and_wait(c, "start")
    assert status.state == RunState.succeeded, status.failure
    assert {text(p.sound) for p in reached(c, run)} == set(sounds.values())
