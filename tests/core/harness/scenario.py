"""Inputs and controllable dependencies; no inspection of core's private state."""

from __future__ import annotations

import json
import os
import sys
from pathlib import Path

from projects import wait_run as wait_run
from harness.document import card_table, document_fields, project_table
from tsugumi_client import RpcFailure, change, new_id, path, text

from .daemon import BUILD, ROOT
from .document import card_document, card_readme, params_nix
from .file_events import wait_for_file

STRING_OUTPUT = 'table Value { value:string; } table Outputs { out:Value; } root_type Outputs;'
FILE_OUTPUT = 'include "tsugumi/artifact.fbs"; table Outputs { doc:tsugumi.Artifact; } root_type Outputs;'


class Gate:
    def __init__(self, directory: Path, name: str):
        self.entered = directory / (name + ".started")
        self.released = directory / (name + ".release")

    def wait(self, *, timeout):
        wait_for_file(self.entered, timeout=timeout)

    def release(self):
        self.released.touch()

    def action(self):
        return {"op": "gate", "entered": str(self.entered), "release": str(self.released)}


def worker_launcher(directory: Path) -> Path:
    launcher = directory / "worker"
    bindings = Path(os.environ.get("TSUGUMI_PY_BINDINGS", BUILD / "generated/python")).resolve()
    launcher.write_text(f"#!{sys.executable}\nimport sys, runpy\nsys.path.insert(0, {str(bindings)!r})\n"
                        f"runpy.run_path({str(ROOT / 'tests/core/doubles/worker.py')!r}, run_name='__main__')\n")
    launcher.chmod(0o700)
    return launcher


class Project:
    def __init__(self, directory: Path):
        self.directory = directory
        self.cards = {}
        self.connections = []

    def card(self, name, definition, *, outputs=None, plan=None, sources=None):
        files = dict(sources or {})
        definition = dict(definition)
        if "_params" in definition:
            files["params.nix"] = definition.pop("_params")
        if values := definition.pop("params", {}):
            files["params.nix"] = params_nix(values)
        if outputs is not None:
            files["_outputs.fbs"] = outputs
        if plan is not None:
            # This source is interpreted only by the test build adapter.
            files["default.nix"] = "{ params, inputs }: { }"
            files["mock-build.json"] = json.dumps(plan)
        self.cards[name] = (definition, files)
        return self

    def connect(self, source, output, target, input):
        self.connections.append({"from": {"card": source, "port": output},
                                 "to": {"card": target, "port": input}})
        return self

    def save(self, client):
        snap = client.call("ProjectInspectRequest")
        doc = document_fields(snap.project)
        doc["canvas"] = {"cards": [{"id": name} for name in self.cards], "connections": self.connections}
        changes = [change("SetProject", project=project_table(doc))]
        for name, (definition, files) in self.cards.items():
            readme = files.get("README.md", card_readme(name))
            changes.append(change("PutDefinition", id=name, card=card_table(card_document(definition)),
                                  readme=readme, keepComments=True))
            for filename, content in files.items():
                if filename == "README.md":
                    continue
                relative = f"definitions/{name}/{filename}"
                fields = {}
                try:
                    info = client.call("ProjectFileStatRequest", path=relative, atRev=snap.rev)
                    fields["baseHash"] = text(info.hash)
                except RpcFailure as failure:
                    if failure.kind != "not_found":
                        raise
                changes.append(change("PutSource", path=relative, bytes=content.encode(), **fields))
        return client.call("ProjectSaveRequest", baseRev=snap.rev, opId=new_id(), origin="ui:test", changes=changes)


def run(client, card="work", **fields):
    client.ensure_subscription()
    accepted = client.call("RunRequest", baseRev=client.call("ProjectInspectRequest").rev,
                           opId=new_id(), origin="ui:test", card=path(*card.split("/")), **fields)
    return text(accepted.run.runId)
