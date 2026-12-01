"""Document schemas exercised by saving and inspecting public RPC documents."""

import hashlib
import json

import pytest

from harness.document import (
    card_document, card_readme, card_table, document_fields, layout_bytes, lock_table, project_table,
)
from tsugumi_client import RpcFailure, change, new_id, text


def test_invalid_card_documents_are_rejected_without_a_save(client, project):
    """Invalid card fields are rejected without changing the saved project."""
    before = client.call("ProjectInspectRequest")
    invalid_documents = (
        '{"type":"code","sandbox":true,"sandbox":false}',
        '{"type":"code","params":{"k":1}}',
        '{"type":"input","symbol":"slider.horizontal.3"}',
        b'{"type":"code","symbol":"\xff"}',
        b'{"type":"code","symbol":"\xc3"}',
        '{"type":"code","timeoutSeconds":NaN}',
        '{"type":"code","timeoutSeconds":Infinity}',
        '{"type":"code","sandbox":"true"}',
        '{"type":"code","maxRuns":-1}',
        '{"type":"code","maxRuns":1.5}',
        '{"type":"code","maxRuns":18446744073709551616}',
        '{"type":"code","sandbox":{}} trailing',
        '{"type":"code","sandbox":false}',
        '{"type":"code","unknownCardField":true}',
        '{"type":"code","inputs":[{"name":"old","optional":true}]}',
        '{"type":"code","trigger":"eachInput"}',
        '{}',
        '{"type":"none"}',
    )
    path = project / "definitions/work/_card.json"
    path.parent.mkdir(parents=True)
    for raw in invalid_documents:
        path.write_bytes(raw if isinstance(raw, bytes) else raw.encode())
        with pytest.raises(RpcFailure) as failure:
            client.call("ProjectReloadRequest", baseRev=before.rev, opId=new_id(), origin="ui:test")
        assert failure.value.kind == "invalid_document", raw
    path.unlink()
    path.parent.rmdir()
    after = client.call("ProjectInspectRequest")
    assert after.rev == before.rev
    assert all(text(definition.id) != "work" for definition in after.definitions)

    # A valid document keeps exact integer values and writes canonical text.
    settings = card_document({"type": "code", "symbol": "é", "maxRuns": (1 << 64) - 1})
    project = document_fields(before.project)
    project["canvas"]["cards"].append({"id": "work"})
    card = card_table(settings)
    for invalid in (-1e-15, 256.00000000000006, float("nan"), float("inf")):
        card.sandbox.limits.cpu = invalid
        with pytest.raises(RpcFailure) as failure:
            client.call("ProjectSaveRequest", baseRev=before.rev, opId=new_id(), origin="ui:test",
                        changes=[change("SetProject", project=project_table(project)),
                                 change("PutDefinition", id="work", card=card, readme=card_readme("Work"))])
        assert failure.value.kind == "invalid_document", failure.value
    card = card_table(settings)
    card.symbol = b"bad\xff"
    with pytest.raises(RpcFailure) as failure:
        client.call("ProjectSaveRequest", baseRev=before.rev, opId=new_id(), origin="ui:test",
                    changes=[change("SetProject", project=project_table(project)),
                             change("PutDefinition", id="work", card=card, readme=card_readme("Work"))])
    assert failure.value.kind == "invalid_document", failure.value
    client.call("ProjectSaveRequest", baseRev=before.rev, opId=new_id(), origin="ui:test",
                changes=[change("SetProject", project=project_table(project)),
                         change("PutDefinition", id="work", card=card_table(settings),
                                readme=card_readme("Work"))])
    after = client.call("ProjectInspectRequest")
    saved = next(definition for definition in after.definitions if text(definition.id) == "work")
    parsed = document_fields(saved.card)
    assert parsed["maxRuns"] == (1 << 64) - 1
    assert path.read_text().endswith("\n")


def test_core_stores_opaque_layout_unchanged(client):
    """The core verifies the layout buffer and preserves the exact bytes."""
    before = client.call("ProjectInspectRequest")
    raw = layout_bytes({"cards": {"work": {"x": 1.25, "y": 2.5}}})
    saved = client.call("ProjectSaveRequest", baseRev=before.rev, opId=new_id(), origin="ui:test",
                        changes=[change("SetLayout", layout=raw)])
    assert bytes(saved.delta.layout) == raw
    after = client.call("ProjectInspectRequest")
    assert after.rev == before.rev + 1
    assert bytes(after.layout) == raw


def test_card_settings_round_trip(client):
    """Execution settings survive a save and inspect without a filesystem switch."""
    settings = {
        "type": "code", "inputs": [{"name": "data"}],
        "maxRuns": 3,
        "timeoutSeconds": 120, "buildTimeoutSeconds": 240,
        "recordIO": "on",
        "sandbox": {"pid": False, "identity": False, "limits": {"cpu": 0.5}},
        "grants": {"hostPaths": []},
        "reuseWorker": False,
    }
    before = client.call("ProjectInspectRequest")
    project = document_fields(before.project)
    project["canvas"]["cards"].append({"id": "work"})
    saved = client.call("ProjectSaveRequest", baseRev=before.rev, opId=new_id(), origin="ui:test",
                        changes=[change("SetProject", project=project_table(project)),
                                 change("PutDefinition", id="work", card=card_table(settings),
                                        readme=card_readme("Work"))])
    assert saved.rev == before.rev + 1
    after = client.call("ProjectInspectRequest")
    definition = next(item for item in after.definitions if text(item.id) == "work")
    parsed = document_fields(definition.card)
    assert parsed == {
        **settings,
        "symbol": "none", "recordLogs": "project",
        "systems": ["aarch64-linux", "x86_64-linux", "aarch64-darwin"],
        "sandbox": {**settings["sandbox"], "filesystem": True, "ipc": True,
                    "limits": {"cpu": 0.5, "memoryMiB": 0}},
        "grants": {"network": False, "gui": False, "hostPaths": []},
    }

def test_lock_updates_and_file_copies(client, project):
    from Tsugumi.RPC.LockContent import LockContent
    from Tsugumi.RPC.LockFileCopy import LockFileCopyT

    path = project / "tsugumi.lock"
    revision = client.call("ProjectInspectRequest").rev
    pin = {"entries": [{"name": "sdk", "url": "github:example/sdk", "narHash": "sha256-example"}]}
    file = LockFileCopyT()
    file.bytes = list((json.dumps(pin, indent=4) + "\n\n").encode())
    copied = client.call("ProjectSaveRequest", baseRev=revision, opId=new_id(), origin="test",
                         changes=[change("SetProjectLock", path=path.name, contentType=LockContent.LockFileCopy,
                                         content=file)])
    assert path.read_bytes() == bytes(file.bytes)
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    source = next(source for source in copied.delta.sourcesUpsert if text(source.path) == path.name)
    assert text(source.hash) == digest
    updated = client.call("ProjectSaveRequest", baseRev=copied.rev, opId=new_id(), origin="test",
                          changes=[change("SetProjectLock", path=path.name, baseHash=digest,
                                          contentType=LockContent.Update, content=lock_table(pin))])
    assert json.loads(path.read_bytes()) == pin
    assert path.read_bytes() != bytes(file.bytes)
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    client.call("ProjectSaveRequest", baseRev=updated.rev, opId=new_id(), origin="test",
                changes=[change("SetProjectLock", path=path.name, baseHash=digest)])
    assert not path.exists()
