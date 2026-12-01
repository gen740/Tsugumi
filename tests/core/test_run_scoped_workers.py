"""A resident worker serves one Card within one run, and ends with the run.

The work Card keeps a call counter in its process, outputs it, and leaves a
file in its working directory. It loops through a Merge for three calls in a
fresh worker; a worker that carried state from an earlier run would count on
and stop the loop early."""

import json
from pathlib import Path

import pytest

from harness.file_events import TIMEOUT, wait_for_exit
from harness.fixtures import SCRIPTED_WORKER_SANDBOX, mock_plan
from harness.observations import decode_scalar, read_output
from harness.scenario import Gate, Project, run, wait_run
from projects import wait_invocation
from tsugumi_client import RpcFailure, path
from Tsugumi.Data.CardState import CardState
from Tsugumi.Data.FailureKind import FailureKind
from Tsugumi.Data.RunState import RunState


NUMBER = 'table Number { value:ulong; } table Outputs { out:Number (required); } root_type Outputs;'
COUNTER = ('table Number { value:ulong; } '
           'table Outputs { count:Number (required); pid:Number (required); call:Number (required); '
           'next:Number; } '
           'root_type Outputs;')


def counter_project(client, project, home_record, *, extra=(), blocker=None):
    """seed -> merge -> work, with work.next fed back to the merge on its
    first two calls. `blocker` adds a Card fed by work that runs its gate."""
    graph = Project(project)
    graph.card("seed", {"type": "code", "sandbox": SCRIPTED_WORKER_SANDBOX}, outputs=NUMBER,
               plan=mock_plan([str(project / "definitions/seed")]),
               sources={"scenario.json": json.dumps({"actions": [
                   {"op": "output", "port": "out", "type": "uint64", "value": 0}]})})
    graph.card("merge", {"type": "merge", "maxRuns": 10, "inputs": [{"name": "seed"}, {"name": "feedback"}]})
    # The host waits for the resident's PID to end, so it shares the host's PID
    # namespace: inside its own, every resident would be PID 2.
    graph.card("work", {"type": "code", "sandbox": {**SCRIPTED_WORKER_SANDBOX, "pid": False}, "reuseWorker": True,
                        "maxRuns": 10, "recordIO": "on", "inputs": [{"name": "in"}]},
               outputs=COUNTER, plan=mock_plan([str(project / "definitions/work")]),
               sources={"scenario.json": json.dumps({"actions": [
                   *extra,
                   {"op": "home_file", "name": "state", "record": str(home_record)},
                   {"op": "output", "port": "count", "type": "uint64", "source": "calls"},
                   {"op": "output", "port": "pid", "type": "uint64", "source": "pid"},
                   {"op": "output", "port": "call", "type": "uint64", "source": "call_id"},
                   {"op": "output", "port": "next", "type": "uint64", "value": 1, "call": 1},
                   {"op": "output", "port": "next", "type": "uint64", "value": 2, "call": 2},
               ]})})
    graph.connect("seed", "out", "merge", "seed").connect("merge", "out", "work", "in")
    graph.connect("work", "next", "merge", "feedback")
    if blocker:
        graph.card("blocker", {"type": "code", "sandbox": SCRIPTED_WORKER_SANDBOX, "maxRuns": 10,
                               "inputs": [{"name": "in"}]},
                   outputs="table Outputs {} root_type Outputs;",
                   plan=mock_plan([str(project / "definitions/blocker")]),
                   sources={"scenario.json": json.dumps({"actions": [{**blocker.action(), "call": 1}]})})
        graph.connect("work", "count", "blocker", "in")
    graph.save(client)


def observed(client, run_id, port):
    rows = client.call("RunInvocationsRequest", runId=run_id, card=path("work")).records or []
    return [decode_scalar(read_output(client, run_id, card="work", port=port, invocation=row.invocation),
                          "uint64")
            for row in rows if row.state == CardState.succeeded]


def assert_gone(home_record):
    home = json.loads(home_record.read_text())
    wait_for_exit(home["pid"], timeout=TIMEOUT)
    assert not Path(home["path"]).exists()
    return home["pid"]


def test_resident_state_lives_for_one_run(core_factory, project, tmp_path):
    """The counter climbs across the calls of a run and starts again in the next."""
    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    home = tmp_path / "home.json"
    counter_project(client, project, home)
    workers = []
    for _ in range(2):
        run_id = run(client, "seed", propagate=True)
        assert wait_run(client, run_id).state == RunState.succeeded
        assert observed(client, run_id, "count") == [1, 2, 3]
        # The resident's connection returns to it with its ordered call IDs.
        assert observed(client, run_id, "call") == [1, 2, 3]
        pids = set(observed(client, run_id, "pid"))
        assert len(pids) == 1
        # The run's end has already ended its resident and its working directory.
        assert assert_gone(home) in pids
        workers.append(pids.pop())
    assert workers[0] != workers[1]


def test_failed_run_leaves_no_resident(core_factory, project, tmp_path):
    """A run that fails on the second call leaves nothing to the next run."""
    client = core_factory(mocked_builds=True, mocked_worker=True).connect()
    home = tmp_path / "home.json"
    counter_project(client, project, home, extra=[{"op": "failure", "call": 2, "message": "second call"}])
    for _ in range(2):
        run_id = run(client, "seed", propagate=True)
        assert wait_run(client, run_id).state == RunState.failed
        assert observed(client, run_id, "count") == [1]
        assert_gone(home)


@pytest.mark.parametrize("end", ["cancel", "restart"])
def test_an_interrupted_run_ends_its_idle_resident(core_factory, project, tmp_path, end):
    """Cancelling a run, or a core restart that records it as interrupted,
    ends the resident that sits idle while another Card of the run waits."""
    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    client = daemon.connect()
    home = tmp_path / "home.json"
    gate = Gate(tmp_path, "blocker")
    counter_project(client, project, home, blocker=gate)
    run_id = run(client, "seed", propagate=True)
    gate.wait(timeout=TIMEOUT)
    wait_invocation(client, run_id, "work", lambda row: row.invocation == 3 and row.state == CardState.succeeded)
    # The core runs one run at a time, so no other run can reach this resident.
    with pytest.raises(RpcFailure) as refused:
        run(client, "seed", propagate=True)
    assert refused.value.kind == "busy"
    pid = json.loads(home.read_text())["pid"]
    if end == "cancel":
        client.call("RunCancelRequest", runId=run_id)
        assert wait_run(client, run_id).state == RunState.cancelled
    else:
        daemon.stop(crash=True)
        daemon.start()
        client = daemon.connect()
        status = client.call("RunStatusRequest", runId=run_id)
        assert status.state == RunState.failed and status.failure.kind == FailureKind.interrupted
    assert assert_gone(home) == pid
    gate.release()
    next_run = run(client, "seed", propagate=True)
    assert wait_run(client, next_run).state == RunState.succeeded
    assert observed(client, next_run, "count") == [1, 2, 3]
    assert pid not in observed(client, next_run, "pid")
