"""A resident worker keeps a Card's state across the calls of one run, and
ends with that run: the next run starts from a fresh worker."""

from pathlib import Path
import re
import signal

import pytest

from harness.file_events import TIMEOUT, wait_for_file
from harness.observations import decode_scalar, read_output
from harness.real_cards import log
from projects import card, conn, run_and_wait, start_run, wait_invocation, wait_run, write_nix_project as write
from test_worker_loading import DIRECTORY, native_card, pulse_card, run_list_card
from tsugumi_client import path
from Tsugumi.Data.CardState import CardState
from Tsugumi.Data.FailureKind import FailureKind
from Tsugumi.Data.RunState import RunState


def pulsed(root, resident, *, pulses=3):
    """`pulses` calls the resident Card `pulses` times in each run."""
    write(root, {"pulses": pulse_card(pulses), "resident": resident},
          [card("pulses", "pulses"), card("resident", "resident")],
          [conn("pulses", "out", "resident", "pulse")])


def counts(c, run_id, calls):
    return [decode_scalar(read_output(c, run_id, card="resident", invocation=i), "uint64")
            for i in range(1, calls + 1)]


def test_resident_counter_lives_for_one_run(core_factory, tmp_path):
    """A global counter climbs across the calls of a run, with the files of
    its working directory, and starts again in the next run, whose first call
    finds a fresh working directory."""
    pulsed(tmp_path / "p", native_card(r'''
        static unsigned count = 0;
        if (count == 0) {
          if (fs::exists("state")) return 1;
          printf("home=%s\n", std::getenv("HOME"));
          std::ofstream("state") << "kept for this run";
        } else if (!fs::exists("state")) {
          return 2;
        }
        out.number(++count);
    ''', inputs=["pulse"], reuseWorker=True, recordIO="on"))
    c = core_factory(project_root=tmp_path / "p").connect()
    homes = []
    for _ in range(2):
        run_id, state = run_and_wait(c, "pulses")
        assert state.state == RunState.succeeded, log(c, run_id, "resident", 2)
        assert counts(c, run_id, 3) == [1, 2, 3]
        home = re.search(r"home=(\S+)", log(c, run_id, "resident")).group(1)
        # The end of the run ended the worker and erased its working directory.
        assert not Path(home).exists()
        assert "state started fresh" not in log(c, run_id, "resident", 2)
        homes.append(home)
    assert homes[0] != homes[1]


@pytest.mark.parametrize("crashes", [True, False])
def test_failed_resident_is_discarded(core_factory, tmp_path, crashes):
    """A run whose resident fails on its second call leaves nothing to the
    next run: that one counts from 1 again, as a matter of course."""
    failure = 'kill(getpid(), SIGKILL);' if crashes else 'return 19;'
    pulsed(tmp_path / "p", native_card(
        "static unsigned count = 0;\nif (++count == 2) { " + failure + " }\nout.number(count);",
        inputs=["pulse"], reuseWorker=True, recordIO="on"))
    c = core_factory(project_root=tmp_path / "p").connect()
    for _ in range(2):
        run_id, state = run_and_wait(c, "pulses")
        assert state.state == RunState.failed
        assert counts(c, run_id, 1) == [1]
        assert "state started fresh" not in log(c, run_id, "resident", 2)


# Each call reads its own input artifact, checks that the previous call's
# input and output paths are gone, and writes through the descriptor it kept
# on the previous call's output.
RESIDENT_ARTIFACTS = r"""
    static unsigned calls;
    static int writer = -1;
    static fs::path previous_input, previous_output;
    ++calls;
    if (calls > 1) {
      if (fs::exists(previous_input) || fs::exists(previous_output)) return 1;
      if (pwrite(writer, "changed", 7, 0) != 7) return 2;
    }
    const auto input = fs::path(open_artifact(call, in));
    if (input.empty()) return 3;
    std::string contents;
    std::ifstream(input / "report.txt") >> contents;
    if (contents.empty()) return 4;
    tsugumi_artifact_id id;
    const auto directory = fs::path(create_artifact(call, id));
    const auto seen = directory / "seen.txt";
    std::ofstream(seen) << contents << ' ' << calls;
    writer = open(seen.c_str(), O_RDWR);
    if (writer < 0) return 5;
    previous_input = input;
    previous_output = directory;
    out.artifact(id);
"""


def check_resident_artifacts(core_factory, root):
    """A resident Card keeps its state across the calls of a run with
    artifacts. After a call its input and output paths are gone, the next
    call opens its own input, and a descriptor kept on an output cannot change
    the sealed copy. Each source call reports its own artifact's id: a PID
    would not tell the calls apart, since in a Card's own PID namespace every
    worker has the same one."""
    source = run_list_card(r"""
        tsugumi_artifact_id id;
        const auto directory = fs::path(create_artifact(call, id));
        std::ofstream report(directory / "report.txt");
        for (const auto byte : id.bytes) {
          char hex[3];
          std::snprintf(hex, sizeof(hex), "%02x", byte);
          report << hex;
        }
        report.close();
        out.artifact(id);
    """, 3, outputs=DIRECTORY)
    resident = native_card(RESIDENT_ARTIFACTS, inputs=["doc"], outputs=DIRECTORY, reuseWorker=True)
    write(root, {"source": source, "resident": resident},
          [card("source", "source"), card("resident", "resident")],
          [conn("source", "doc", "resident", "doc")])
    c = core_factory(project_root=root).connect()
    store = root / ".tsugumi/artifacts"
    run_id, state = run_and_wait(c, "source")
    assert state.state == RunState.succeeded, log(c, run_id, "resident", 2)
    given = {(store / run_id / f"source/@{i}/0/report.txt").read_text() for i in (1, 2, 3)}
    assert len(given) == 3
    seen = [(store / run_id / f"resident/@{i}/0/seen.txt").read_text().split() for i in (1, 2, 3)]
    assert [calls for _, calls in seen] == ["1", "2", "3"]
    assert {report for report, _ in seen} == given


def test_resident_cards_use_artifacts(core_factory, tmp_path):
    check_resident_artifacts(core_factory, tmp_path / "p")


TEXT = 'table Text { value:string; } table Outputs { data:Text (required); } root_type Outputs;'
LARGE = r'''
        fb::FlatBufferBuilder payload;
        const auto value = payload.CreateString(std::string(4194304, 'x'));
        const auto start = payload.StartTable();
        payload.AddOffset(4, value);
        out.add("data", payload, payload.EndTable(start));
'''


@pytest.mark.parametrize("stop", ["cancel", "deadline", "shutdown"])
def test_stopped_resident_can_interrupt_a_large_send(core_factory, tmp_path, stop):
    """A stopped resident cannot keep its run's next invocation blocked in send.

    The resident's first call leaves a child that stops the worker once the
    test opens `stop`; only then does `holder` let the large value through
    the loop again, so the second call's send meets the stopped worker."""
    go = tmp_path / "go"
    definition = native_card(r'''
        static unsigned calls = 0;
        if (++calls > 1) { out.number(2); return 0; }
        if (mkfifo("stop", 0600)) return 1;
        const auto worker = getpid();
        const auto child = fork();
        if (child < 0) return 1;
        if (!child) {
          const int release = open("stop", O_RDONLY);
          if (release < 0) _exit(4);
          close(release);
          if (kill(worker, SIGSTOP) != 0) _exit(2);
          close(open("stopped", O_WRONLY | O_CREAT, 0600));
          // Observe the second call without draining it so the sender blocks.
          struct pollfd worker_data = {3, POLLIN, 0};
          char byte;
          if (poll(&worker_data, 1, -1) != 1 ||
              recv(3, &byte, sizeof(byte), MSG_PEEK) != 1)
            _exit(3);
          close(open("sending", O_WRONLY | O_CREAT, 0600));
          _exit(0);
        }
        out.number(1);
        out.number(1, "next");
        printf("%s/stop\n", std::getenv("HOME"));
    ''', declarations="#include <sys/socket.h>", inputs=["data"],
        outputs='table Num { value:ulong; } table Outputs { out:Num (required); next:Num; } root_type Outputs;',
        reuseWorker=True, recordIO="on", maxRuns=2)
    if stop == "deadline":
        definition["timeoutSeconds"] = 5
    # `holder` waits for a file the test makes outside the project, so it
    # reads the host's filesystem: under filesystem isolation it never sees it.
    holder = native_card(r'''
        while (!fs::exists(GO)) {
          if (call.effects->cancelled(call.host)) return 1;
          usleep(10000);
        }
    ''' + LARGE, declarations=f"#define GO {str(go)!r}".replace("'", '"'), inputs=["go"], outputs=TEXT,
        sandbox={"filesystem": False})
    root = tmp_path / "p"
    write(root, {"payload": native_card(LARGE, outputs=TEXT), "holder": holder, "resident": definition,
                 "loop": {"type": "merge", "maxRuns": 2, "inputs": [{"name": "seed"}, {"name": "again"}]}},
          [card("source", "payload"), card("loop", "loop"), card("resident", "resident"), card("holder", "holder")],
          [conn("source", "data", "loop", "seed"), conn("loop", "out", "resident", "data"),
           conn("resident", "next", "holder", "go"), conn("holder", "data", "loop", "again")])
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    run_id = start_run(c, "source")
    first = wait_invocation(c, run_id, "resident", lambda row: row.invocation == 1 and row.state != CardState.running)
    assert first.state == CardState.succeeded, log(c, run_id, "resident", 2)
    gate = Path(log(c, run_id, "resident").strip())
    with gate.open("w"):
        pass
    wait_for_file(gate.with_name("stopped"), timeout=TIMEOUT)
    go.touch()
    # The first invocation's child can only see this marker after it has
    # observed the next call on the same resident's socket.
    wait_for_file(gate.with_name("sending"), timeout=TIMEOUT)
    if stop != "shutdown":
        if stop == "cancel":
            c.call("RunCancelRequest", runId=run_id)
        state = wait_run(c, run_id).state
        assert state == (RunState.cancelled if stop == "cancel" else RunState.failed)
        records = c.call("RunInvocationsRequest", runId=run_id, card=path("resident")).records
        inv = next(row for row in records if row.invocation == 2)
        expected = CardState.cancelled if stop == "cancel" else CardState.failed
        assert inv.state == expected, (
            inv.state, vars(inv.failure) if inv.failure else None,
            log(c, run_id, "resident", 2)
        )
        assert inv.failure.kind == (FailureKind.cancelled if stop == "cancel" else FailureKind.timeout)
    daemon.proc.send_signal(signal.SIGTERM)
    assert daemon.proc.wait() == 0
