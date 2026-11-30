"""Checkpoint Cards: reached, not reached, the expanded text and forwarding."""

import flatbuffers

from harness.scenario import Project
from projects import run_and_wait
from test_rpc_scheduler import add_code, record, records
from tsugumi_client import path, text
from Tsugumi.Data.CardState import CardState
from Tsugumi.Data.RunState import RunState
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
            return {text(d.code): text(d.message) for d in r.diagnostics}
    raise KeyError(card)


def test_a_reached_checkpoint_records_and_announces_the_expanded_text(core_factory, project, tmp_path):
    c = core_factory(mocked_builds=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_code(graph, tmp_path, "train", outputs=METRICS,
             values=[("out", metrics("resnet", 3, 0.25))])
    graph.card("done", checkpoint("${input.name} done",
                                  "loss ${input.metrics.loss} at ${input.epoch}; ${input.missing}|"))
    add_code(graph, tmp_path, "after", inputs=["in"])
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
    add_code(graph, tmp_path, "train", outputs=METRICS, values=[("out", metrics("a", 1, 0.5))])
    graph.card("mark", checkpoint(body="got ${input} ${not.a.field} ${input.}", sound=""))
    graph.connect("train", "out", "mark", "in").save(c)

    run, status = run_and_wait(c, "start")
    assert status.state == RunState.succeeded, status.failure
    point, = reached(c, run)
    assert text(point.title) == "mark"
    assert text(point.body) == 'got {"name": "a","epoch": 1,"metrics": {"loss": 0.5}} ${not.a.field} ${input.}'
    assert text(point.sound) == ""


def test_a_checkpoint_after_a_failure_sends_and_records_nothing(core_factory, project, tmp_path):
    c = core_factory(mocked_builds=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_code(graph, tmp_path, "broken", outputs=METRICS, values=[("unknown", b"bad")])
    graph.card("done", checkpoint("never"))
    graph.connect("broken", "out", "done", "in").save(c)
    c.ensure_subscription()

    run, status = run_and_wait(c, "start")
    assert status.state == RunState.failed
    assert [row.state for row in records(c, run, "done")] == [CardState.blocked]
    assert reached(c, run) == []
    assert not any(n.valueType == NotificationPayload.RunEvent
                   and n.value.valueType == RunEventValue.RunCheckpointReached
                   for n in list(c.notifications))


def test_sound_must_name_a_preset_or_a_project_file(core_factory, project, tmp_path):
    c = core_factory(mocked_builds=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    graph.card("bell", checkpoint(sound="definitions/bell/bell.wav"),
               sources={"bell.wav": "RIFF"})
    graph.card("gone", checkpoint(sound="definitions/gone/none.wav"))
    graph.connect("start", "out", "bell", "in").connect("start", "out", "gone", "in").save(c)

    assert "checkpoint_sound" not in diagnostics(c, "bell")
    assert "checkpoint_sound" in diagnostics(c, "gone")
    run, status = run_and_wait(c, "start")
    assert status.state == RunState.succeeded, status.failure
    assert {text(p.sound) for p in reached(c, run)} == {"definitions/bell/bell.wav",
                                                       "definitions/gone/none.wav"}
