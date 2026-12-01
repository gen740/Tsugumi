"""The project RPC carries presentation bytes; policy lives in hostd."""
import json

import pytest

from harness.file_events import TIMEOUT
from harness.document import (
    card_document, card_readme, card_table, comments_table, document_fields, project_table,
)
from harness.fixtures import worker_project
from harness.scenario import Gate, run, wait_run
from projects import builtin_project, card
from tsugumi_client import RpcFailure, change, new_id, path, text
from Tsugumi.Data.RunState import RunState


def save(client, changes):
    return client.call("ProjectSaveRequest", baseRev=client.call("ProjectInspectRequest").rev,
                       opId=new_id(), origin="agent", changes=changes)


def test_direct_rpc_does_not_stamp_comments_or_enforce_draft_intent(tmp_path, core_factory):
    root = tmp_path / "p"
    builtin_project(root, extra_cards=[card("plan")])
    (root / "definitions/plan/README.md").write_text(card_readme("Plan", "Original", "Plan"))
    client = core_factory(project_root=root).connect()
    comments = {"comments": [{"text": "Ask", "author": "user"}]}
    save(client, [change("PutDefinition", id="plan", card=card_table(card_document({"type": "code"})), readme=card_readme("Plan", "Updated plan"), comments=comments_table(comments))])
    result = next(d for d in client.call("ProjectInspectRequest").definitions if text(d.id) == "plan")
    assert document_fields(result.comments) == comments
    assert text(result.readme) == card_readme("Plan", "Updated plan")
    revision = client.call("ProjectInspectRequest").rev
    # Who did something is agent or user: any other name is not a comment.
    unknown_actor = '{"comments":[{"text":"Ask","author":"bob"}]}'
    for invalid in ('[]', 'null', '{', unknown_actor):
        (root / "definitions/plan/_comments.json").write_text(invalid)
        with pytest.raises(RpcFailure) as failure:
            client.call("ProjectReloadRequest", baseRev=revision, opId=new_id(), origin="test")
        assert failure.value.kind == "invalid_document"
        if invalid == unknown_actor:
            assert "_comments.json" in str(failure.value) and "bob" in str(failure.value), failure.value
        assert client.call("ProjectInspectRequest").rev == revision


def test_saves_while_busy_keep_the_run_on_its_execution_revision(core_factory, project, tmp_path):
    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    client = daemon.connect()
    gate = Gate(tmp_path, "active")
    worker_project(client, project, tmp_path, [gate.action(), {"op":"output", "port":"out", "type":"string", "value":"done"}])
    before = client.call("ProjectInspectRequest")
    run_id = run(client)
    gate.wait(timeout=TIMEOUT)
    try:
        document = document_fields(before.project)
        document["name"] = "Renamed"
        definition = next(d for d in before.definitions if text(d.id) == "work")
        settings = document_fields(definition.card)
        result = save(client, [change("SetProject", project=project_table(document)),
            change("PutDefinition", id="work", card=card_table(settings), readme=card_readme("Work", "Updated description"))])
        assert result.executionRev == before.executionRev
        presented = client.call("RunHistoryRequest").runs
        settings["maxRuns"] = 2
        # A computational setting is saved too; the active run keeps its own.
        changed = save(client, [change("PutDefinition", id="work", card=card_table(settings), keepReadme=True, keepComments=True)])
        assert changed.executionRev == before.executionRev + 1
    finally:
        gate.release()
    wait_run(client, run_id)
    second = run(client)
    assert wait_run(client, second).executionRev == before.executionRev + 1
    # History keeps the first run's commit, whose definition is no longer the
    # current one.
    assert client.call("RunStatusRequest", runId=run_id).executionRev is None
    assert [text(r.status.runId) for r in presented] == [run_id]
    # Only the run whose definition is the current one shows its batches.
    assert client.call("RunLatestInvocationsRequest", runId=second).batches
    assert not client.call("RunLatestInvocationsRequest", runId=run_id).batches
    assert client.call("RunRecordRequest", runId=run_id, card=path("work")).record
