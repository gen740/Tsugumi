"""Draft plans, wires and Markdown intent saved through the real core RPC."""


from harness.document import (
    card_document, card_readme, card_table, document_fields, layout_bytes, project_table,
)
from tsugumi_client import change, enum_name, new_id, text
from Tsugumi.Data.DiagnosticCode import DiagnosticCode


def test_wired_drafts_can_be_saved_written(client, daemon):
    """Saving a wired Draft, editing its plan keeps the core and exact addresses alive."""
    before = client.call("ProjectInspectRequest")
    project = document_fields(before.project)
    project["canvas"] = {
        "cards": [{"id": id_} for id_ in ("p", "q", "r")],
        "connections": [
            {"from": {"card": "p"}, "to": {"card": "q"}},
            {"from": {"card": "p"}, "to": {"card": "r"}},
            {"from": {"card": "r"}, "to": {"card": "q"}},
        ],
    }
    cards = {
        "p": {"type": "draft"},
        "q": {"type": "draft"},
        "r": {"type": "draft"},
    }
    cards = {id_: card_document(body) for id_, body in cards.items()}
    layout = layout_bytes({"cards": {"p": {"x": 0, "y": 0}, "q": {"x": 300, "y": 0},
                                      "r": {"x": 600, "y": 0}}})
    changes = [change("SetLayout", layout=layout), change("SetProject", project=project_table(project))]
    changes += [change("PutDefinition", id=id_, card=card_table(card), readme=card_readme(id_))
                for id_, card in cards.items()]
    op = new_id()
    saved = client.call("ProjectSaveRequest", baseRev=before.rev, opId=op, origin="ui:test", changes=changes)
    assert saved.rev == before.rev + 1
    assert bytes(saved.delta.layout) == layout
    resolved = {text(card.card.segments[0]): card for card in saved.delta.resolution}
    assert set(resolved) == {"p", "q", "r"}
    assert all(not card.inputs and not card.outputs for card in resolved.values())
    assert document_fields(saved.delta.project) == project
    assert not any(enum_name(DiagnosticCode, d.code) == "unknown_port" for card in resolved.values() for d in (card.diagnostics or []))
    # Replaying copies the same saved resolution into a fresh RPC response.
    replayed = client.call("ProjectSaveRequest", baseRev=before.rev, opId=op, origin="ui:test", changes=changes)
    assert replayed.replayed and replayed.rev == saved.rev
    assert document_fields(replayed.delta.project) == project
    assert {text(card.card.segments[0]) for card in replayed.delta.resolution} == {"p", "q", "r"}
    assert all(not card.inputs and not card.outputs for card in replayed.delta.resolution)

    # Match the canvas: remove two wires, then write the plan. Drafts stay portless.
    project["canvas"]["connections"] = project["canvas"]["connections"][1:2]
    saved = client.call("ProjectSaveRequest", baseRev=saved.rev, opId=new_id(), origin="ui:test", changes=[
        change("SetProject", project=project_table(project)),
        *[change("PutDefinition", id=id_, card=card_table(card), readme=card_readme(id_))
          for id_, card in cards.items()],
    ])
    readmes = {"p": card_readme("P", body="Count words."), "q": card_readme("Q", "日本語")}
    saved = client.call("ProjectSaveRequest", baseRev=saved.rev, opId=new_id(), origin="ui:test", changes=[
        change("PutDefinition", id=id_, card=card_table(cards[id_]), readme=readme)
        for id_, readme in readmes.items()
    ])
    assert daemon.proc.poll() is None, daemon.diagnostics()
    # Another connection sees the saved plan and unchanged layout/addresses.
    after = daemon.connect().call("ProjectInspectRequest")
    assert after.rev == saved.rev
    assert bytes(after.layout) == layout
    assert document_fields(after.project) == project
    definitions = {text(d.id): d for d in after.definitions}
    for id_ in cards:
        assert document_fields(definitions[id_].card) == cards[id_]
        assert text(definitions[id_].readme) == readmes.get(id_, card_readme(id_))
    assert {text(card.card.segments[0]) for card in after.resolution} == {"p", "q", "r"}
    assert all(not card.inputs and not card.outputs for card in after.resolution)
