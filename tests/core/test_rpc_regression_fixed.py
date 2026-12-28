"""Public RPC regressions for run persistence and typed values."""

from __future__ import annotations

from harness.observations import decode_scalar
from harness.real_cards import python_nix
from projects import SINK, card, conn, run_and_wait, write, write_nix_project
from tsugumi_client import RpcFailure, path, text
from Tsugumi.Data.CardState import CardState
from Tsugumi.Data.FailureKind import FailureKind
from Tsugumi.Data.RunState import RunState

def test_history_write_failure_fails_the_run(tmp_path, core_factory):
    """A run cannot succeed when its invocation record could not be saved,
    and the invocation that ran stays in the history as a failure."""
    root = tmp_path / "p"
    write(root, defs={"start": {"type": "trigger"},
                      "sink": {"type": "merge", "inputs": [{"name": "x"}]}},
          cards=[card("src", "start"), card("dst", "sink")],
          conns=[conn("src", "out", "dst", "x")])
    d = core_factory(project_root=root, fault="invocation_record")
    c = d.connect()
    _, st = run_and_wait(c, "src")
    assert st.state == RunState.failed
    assert st.failure.kind == FailureKind.persistence_failed
    rows = c.call("RunLatestInvocationsRequest", runId=text(st.runId)).records
    assert not any(text(row.card.segments[0]) == "dst" and row.startedAt is not None
                   for row in rows)
    page = c.call("RunInvocationsRequest", runId=text(st.runId), card=path("src"))
    record, = page.records
    assert record.state == CardState.failed
    assert record.failure.kind == FailureKind.persistence_failed
    assert "final record could not be written" in text(record.failure.diagnostic)
    assert record.endedAt is not None
    # It is the same after a restart.
    d.restart()
    again, = d.connect().call("RunInvocationsRequest", runId=text(st.runId), card=path("src")).records
    assert again.state == CardState.failed and again.failure.kind == FailureKind.persistence_failed


def test_direct_fanout_preserves_precise_numbers(tmp_path, core_factory):
    """Both branches retain small and precise typed floating-point values."""
    root = tmp_path / "p"
    write_nix_project(root,
          defs={"trigger": {"type": "trigger"},
                "reading": {"type": "code",
                            "_params": '{ rate = 0.042169650342858; tiny = 1.0e-20; }',
                            "_nix": python_nix("""from card import Output, params
from nums.Reading import ReadingT


def run(input):
    return Output(reading=ReadingT(rate=params.rate, tiny=params.tiny))
"""),
                            "_outputs": """
namespace nums;
table Reading { rate:double; tiny:double; }
table Outputs { reading:Reading (required); }
root_type Outputs;
"""},
                "sink": dict(SINK, recordIO="on")},
          cards=[card("src", "reading"), card("a", "sink"), card("b", "sink")],
          conns=[conn("src", "reading", "a", "in"), conn("src", "reading", "b", "in")])
    d = core_factory(project_root=root)
    c = d.connect()
    run_id, st = run_and_wait(c, "src")
    assert st.state == RunState.succeeded, st.failure and text(st.failure.diagnostic)
    for card_id in ("a", "b"):
        record = c.call("RunRecordRequest", runId=run_id, card=path(card_id)).record
        payload = bytes(record.inputs[0].inlineBytes)
        assert decode_scalar(payload, "double", field=0) == 0.042169650342858
        assert decode_scalar(payload, "double", field=1) == 1e-20
