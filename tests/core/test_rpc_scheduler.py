"""Graph scheduling, opaque routing and terminal states through public RPC."""

import pytest

from harness.native_card import static_result_card
from harness.scenario import Project
from harness.values import reference_json
from projects import run_and_wait, wait_run, wait_run_notification
from tsugumi_client import RpcFailure, make, new_id, path, text
from Tsugumi.Data.CardState import CardState
from Tsugumi.Data.DiagnosticCode import DiagnosticCode
from Tsugumi.Data.Severity import Severity
from Tsugumi.Data.FailureKind import FailureKind
from Tsugumi.Data.RunState import RunState

NUMBER = "table Number { value:long; } table Outputs { out:Number; } root_type Outputs;"
EMPTY = "table Outputs {} root_type Outputs;"
TEXT = "table Text { value:string; } table Outputs { out:Text; } root_type Outputs;"


def add_code(graph, directory, name, *, inputs=(), outputs=None, values=(), runs=None):
    packages = [static_result_card(directory / name, values)] if runs is None else runs
    return graph.card(name, {"type": "code", "recordIO": "on",
                            "sandbox": {"filesystem": False},
                            "inputs": [{"name": name} for name in inputs]},
                      outputs=outputs or EMPTY,
                      plan={"product": {"runs": packages, "views": []},
                            "executionList": runs is not None})


def records(client, run, card):
    return client.call("RunInvocationsRequest", runId=run, card=path(card)).records or []


def record(client, run, card, invocation=1):
    return client.call("RunRecordRequest", runId=run, card=path(*card.split("/")), invocation=invocation).record


def collected(client, directory, run, card):
    value, = record(client, run, card).outputs
    return reference_json(directory, bytes(value.schemaBfbs), bytes(value.inlineBytes),
                          root_type="tsugumi.builtin.Collected")["items"]


def test_run_can_start_on_terminal_status_notification(core_factory, project):
    c = core_factory().connect()
    Project(project).card("start", {"type": "trigger"}).save(c)
    c.ensure_subscription()
    rev = c.call("ProjectInspectRequest").rev

    def start():
        result = c.call("RunRequest", baseRev=rev, opId=new_id(), origin="test",
                        card=path("start"), propagate=True)
        return text(result.run.runId)

    first = start()
    status = wait_run_notification(c, first)
    second = start()
    assert second != first
    assert status.state == RunState.succeeded
    assert wait_run(c, second).state == RunState.succeeded



def test_single_output_fans_out_and_only_connected_inputs_are_passed(core_factory, project, tmp_path):
    c = core_factory(mocked_builds=True).connect()
    payload = b"\xffopaque\0"
    graph = Project(project).card("start", {"type": "trigger"})
    add_code(graph, tmp_path, "src", inputs=["go"], outputs=NUMBER, values=[("out", payload)])
    add_code(graph, tmp_path, "left", inputs=["a", "unwired"])
    add_code(graph, tmp_path, "right", inputs=["b"])
    add_code(graph, tmp_path, "join", inputs=["a", "b"])
    graph.connect("start", "out", "src", "go")
    graph.connect("src", "out", "left", "a").connect("src", "out", "right", "b")
    graph.connect("src", "out", "join", "a").connect("src", "out", "join", "b").save(c)

    run, status = run_and_wait(c, "start")
    assert status.state == RunState.succeeded, status.failure
    for card, port in [("left", "a"), ("right", "b")]:
        value, = record(c, run, card).inputs
        assert text(value.name) == port
        assert bytes(value.inlineBytes) == payload
    assert {text(v.name): bytes(v.inlineBytes) for v in record(c, run, "join").inputs} == {
        "a": payload, "b": payload,
    }


@pytest.mark.parametrize("absent", ["optional", "empty-list", "failed", "disconnected"])
def test_missing_output_skips_join_and_propagates(core_factory, project, tmp_path, absent):
    daemon = core_factory(mocked_builds=True)
    c = daemon.connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_code(graph, tmp_path, "arrives", inputs=["go"], outputs=NUMBER, values=[("out", b"arrived")])
    add_code(graph, tmp_path, "absent", inputs=["go"], outputs=NUMBER, runs=[] if absent == "empty-list" else None,
             values=[("unknown", b"bad")] if absent == "failed" else [])
    add_code(graph, tmp_path, "join", inputs=["left", "right"], outputs=NUMBER)
    add_code(graph, tmp_path, "downstream", inputs=["in"])
    graph.card("merge", {"type": "merge", "inputs": [{"name": "in"}]})
    graph.card("collect", {"type": "collect", "recordIO": "on"})
    graph.connect("start", "out", "arrives", "go")
    if absent != "disconnected":
        graph.connect("start", "out", "absent", "go")
    graph.connect("arrives", "out", "join", "left").connect("absent", "out", "join", "right")
    graph.connect("join", "out", "merge", "in").connect("merge", "out", "downstream", "in")
    graph.connect("merge", "out", "collect", "in").save(c)

    run, status = run_and_wait(c, "start")
    failed = absent == "failed"
    assert status.state == (RunState.failed if failed else RunState.succeeded), status.failure
    if failed:
        assert status.failure.kind == FailureKind.output_invalid
    expected = CardState.blocked if failed else CardState.skipped
    for card in ("join", "merge", "downstream"):
        assert [row.state for row in records(c, run, card)] == [expected]
    if failed:
        assert [row.state for row in records(c, run, "collect")] == [CardState.blocked]
    else:
        assert collected(c, tmp_path / "decoded", run, "collect") == []
        daemon.restart()
        c = daemon.connect()
        assert [row.state for row in records(c, run, "downstream")] == [CardState.skipped]
        replay, status = run_and_wait(c, "start", reuse_recorded=True)
        assert status.state == RunState.succeeded, status.failure
        assert collected(c, tmp_path / "replayed", replay, "collect") == []


def test_failed_input_blocks_a_feedback_loop_and_keeps_each_missing_wire(core_factory, project, tmp_path):
    c = core_factory(mocked_builds=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    graph.card("back", {"type": "merge", "inputs": [{"name": "in"}]})
    graph.card("join", {"type": "merge", "inputs": [{"name": "loop"}, {"name": "entry"}]})
    add_code(graph, tmp_path, "bad", inputs=["go"], outputs=NUMBER, values=[("unknown", b"bad")])
    graph.connect("back", "out", "join", "loop").connect("join", "out", "back", "in")
    graph.connect("start", "out", "bad", "go").connect("bad", "out", "join", "entry").save(c)

    run, status = run_and_wait(c, "start")
    assert status.state == RunState.failed
    assert status.failure.kind == FailureKind.output_invalid
    for card, missing in (("join", [("entry", "bad"), ("loop", "back")]), ("back", [("in", "join")])):
        row, = records(c, run, card)
        assert row.state == CardState.blocked
        assert [(text(item.port), text(source.card.segments[0]), text(source.port))
                for item in row.waitingInputs for source in item.upstream] == [
                    (port, name, "out") for port, name in missing]


def test_draft_wait_only_blocks_merges_without_another_source(core_factory, project):
    c = core_factory().connect()
    graph = Project(project).card("start", {"type": "trigger"})
    graph.card("later", {"type": "draft"})
    for name in ("all_wait", "ready"):
        graph.card(name, {"type": "merge", "inputs": [{"name": "a"}, {"name": "b"}]})
    graph.card("collect", {"type": "collect"})
    graph.connect("start", "out", "later", None)
    graph.connect("later", None, "all_wait", "a").connect("later", None, "all_wait", "b")
    graph.connect("later", None, "ready", "a").connect("start", "out", "ready", "b")
    graph.connect("all_wait", "out", "collect", "in").save(c)

    plan = c.call("RunPlanRequest", card=path("start"))
    assert [text(p.segments[0]) for p in plan.targets] == ["start", "ready", "collect"]
    single = c.call("RunPlanRequest", card=path("all_wait"), propagate=False)
    assert [text(p.segments[0]) for p in single.targets] == ["all_wait"]
    with pytest.raises(RpcFailure) as failure:
        c.call("RunPlanRequest", card=path("later"), propagate=False)
    assert failure.value.kind == "invalid_request"


def test_merge_forwards_heterogeneous_arrivals_unchanged(core_factory, project, tmp_path):
    c = core_factory(mocked_builds=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    add_code(graph, tmp_path, "first", inputs=["go"], outputs=NUMBER, values=[("out", b"opaque number")])
    add_code(graph, tmp_path, "second", inputs=["go"], outputs=TEXT, values=[("out", b"opaque text")])
    add_code(graph, tmp_path, "absent", inputs=["go"], outputs=NUMBER)
    graph.card("merge", {"type": "merge", "recordIO": "on", "maxRuns": 3,
                         "inputs": [{"name": n} for n in ("a", "b", "c", "unwired")]})
    graph.connect("start", "out", "first", "go")
    graph.connect("start", "out", "second", "go")
    graph.connect("start", "out", "absent", "go")
    graph.connect("first", "out", "merge", "a").connect("second", "out", "merge", "b")
    graph.connect("absent", "out", "merge", "c").save(c)

    run, status = run_and_wait(c, "start")
    assert status.state == RunState.succeeded, status.failure and text(status.failure.diagnostic)
    arrivals = set()
    for row in records(c, run, "merge"):
        assert row.state == CardState.succeeded
        invocation = record(c, run, "merge", row.invocation)
        incoming, = invocation.inputs
        outgoing, = invocation.outputs
        assert text(outgoing.name) == "out"
        assert bytes(incoming.schemaBfbs) == bytes(outgoing.schemaBfbs)
        assert bytes(incoming.inlineBytes) == bytes(outgoing.inlineBytes)
        arrivals.add((text(outgoing.rootType), bytes(outgoing.inlineBytes)))
    assert arrivals == {("Number", b"opaque number"), ("Text", b"opaque text")}


def test_collect_keeps_only_members_that_emit_the_port(core_factory, project, tmp_path):
    c = core_factory(mocked_builds=True).connect()
    graph = Project(project)
    packages = [
        static_result_card(tmp_path / "present", [("out", b"member")]),
        static_result_card(tmp_path / "empty"),
    ]
    graph.card("start", {"type": "trigger"})
    add_code(graph, tmp_path, "batch", inputs=["go"], outputs=NUMBER, runs=packages)
    graph.card("collect", {"type": "collect", "recordIO": "on"})
    graph.connect("start", "out", "batch", "go")
    graph.connect("batch", "out", "collect", "in").save(c)

    run, status = run_and_wait(c, "start")
    assert status.state == RunState.succeeded, status.failure
    item, = collected(c, tmp_path / "decoded", run, "collect")
    assert bytes(item["bytes"]) == b"member"
    assert len(item["schema"]) == 64


def test_merge_still_enforces_max_runs(core_factory, project):
    c = core_factory().connect()
    graph = Project(project).card("source", {"type": "trigger"})
    graph.card("merge", {"type": "merge", "maxRuns": 1,
                         "inputs": [{"name": "a"}, {"name": "b"}]})
    graph.connect("source", "out", "merge", "a")
    graph.connect("source", "out", "merge", "b").save(c)

    rev = c.open().snapshot.rev
    request = make("RunRequest", baseRev=rev, opId=new_id(), origin="test",
                   card=path("source"), propagate=True)
    run = text(c.wait_reply(c.send("RunRequest", request), timeout=30).run.runId)
    status = wait_run_notification(c, run, timeout=30)
    assert status.state == RunState.failed
    assert status.failure.kind == FailureKind.execution_limit
    assert [row.state for row in records(c, run, "merge")] == [CardState.succeeded, CardState.failed]


@pytest.mark.parametrize("feedback", [False, True])
def test_full_queue_waits_for_a_skipped_join_or_reports_a_stall(core_factory, project, tmp_path, feedback):
    c = core_factory(mocked_builds=True).connect()
    graph = Project(project).card("start", {"type": "trigger"})
    # With one slot, the earlier Merge fills the join's queue before the
    # later source gets its turn. It must then resume when the join closes.
    ports = [f"p{i}" for i in range(24)]
    graph.card("burst", {"type": "merge", "maxRuns": len(ports),
                         "inputs": [{"name": p} for p in ports]})
    for port in ports:
        graph.connect("start", "out", "burst", port)
    add_code(graph, tmp_path, "join", inputs=["stream", "other"], outputs=NUMBER)
    graph.connect("burst", "out", "join", "stream")
    if feedback:
        graph.connect("join", "out", "join", "other")
    else:
        add_code(graph, tmp_path, "absent", inputs=["go"], outputs=NUMBER)
        graph.connect("start", "out", "absent", "go").connect("absent", "out", "join", "other")
    graph.save(c)

    run, status = run_and_wait(c, "start", concurrency=1)
    burst = records(c, run, "burst")
    if feedback:
        assert status.state == RunState.failed
        assert status.failure.kind == FailureKind.execution_limit
        assert "join.stream" in text(status.failure.diagnostic)
        assert 0 < len(burst) < len(ports)
    else:
        assert status.state == RunState.succeeded
        assert len(burst) == len(ports)
    assert [row.state for row in records(c, run, "join")] == [CardState.skipped]


@pytest.mark.parametrize("reuse", [False, True])
def test_disconnected_branch_never_runs_from_the_trigger(core_factory, project, reuse):
    c = core_factory().connect()
    graph = Project(project).card("start", {"type": "trigger"})
    graph.card("merge", {"type": "merge", "inputs": [{"name": "unused"}]})
    graph.card("collect", {"type": "collect", "recordIO": "on"})
    graph.connect("merge", "out", "collect", "in").save(c)

    plan = c.call("RunPlanRequest", card=path("start"))
    warnings = [d for d in plan.diagnostics if d.code == DiagnosticCode.unreachable_card]
    assert {tuple(d.card.segments) for d in warnings} == {(b"merge",), (b"collect",)}
    assert all(d.severity == Severity.warning for d in warnings)
    assert [card.segments for card in plan.starts] == [[b"start"]]
    assert [card.segments for card in plan.targets] == [[b"start"]]
    run, status = run_and_wait(c, "start", reuse_recorded=reuse)
    assert status.state == RunState.succeeded, status.failure
    for card in ("merge", "collect"):
        with pytest.raises(RpcFailure) as failure:
            records(c, run, card)
        assert failure.value.kind == "not_found"
