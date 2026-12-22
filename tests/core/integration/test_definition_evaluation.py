"""CORRECTNESS: changed derivation inputs must never run an old definition.

These use the embedded evaluator and real worker. They intentionally do not
require a particular number of evaluations or builds, including on reversion.
"""

import json
import subprocess
import tarfile
from pathlib import Path

import pytest

import flatbuffers

from harness.document import card_readme, card_table, document_fields, lock_table, project_table
from harness.definition_evaluation import (
    EMPTY_OUTPUTS, completed_definition, edit_json, local_plans, reload_project, synthetic_run, synthetic_sources,
)
from harness.host import Host
from harness.nix_path import declarations, test_lock_entries as fixture_locks, write_lock
from harness.real_cards import nix_string
from harness.scenario import Project, run, wait_run
from harness.values import collected_items
from projects import card, card_in_card, conn, write_nix_project as write
from tsugumi_client import RpcFailure, change, new_id, path, text
from Tsugumi.Data.FailureKind import FailureKind
from Tsugumi.Data.RunState import RunState

ARGUMENTS = "{ params, inputs }: let pkgs = import <nixpkgs> { }; in "


def expression(value):
    return ARGUMENTS + "{ run = " + synthetic_run(value) + "; }"


def sources(entry, **extra):
    return {**synthetic_sources(), "default.nix": entry, **extra}


def schema_says(path, word, then, otherwise):
    """A value taken from a port schema file the core generated for the builder."""
    return (f'(if pkgs.lib.hasInfix "{word}" (builtins.readFile ({path})) '
            f'then "{then}" else "{otherwise}")')


def first_table(value):
    builder = flatbuffers.Builder(64)
    string = builder.CreateString(value)
    builder.StartObject(1)
    builder.PrependUOffsetTRelativeSlot(0, string, 0)
    builder.Finish(builder.EndObject())
    return bytes(builder.Output())


def definition(**extra):
    return {"type": "code", "sandbox": {"filesystem": False}, "reuseWorker": True, **extra}


def test_minimal_card_saves_and_runs_with_default_settings(core_factory, project):
    client = core_factory().connect()
    before = client.call("ProjectInspectRequest")
    document = document_fields(before.project)
    document["canvas"]["cards"].append({"id": "work"})
    files = sources(expression('"minimal Card ran"'))
    files["_outputs.fbs"] = EMPTY_OUTPUTS
    saved = client.call("ProjectSaveRequest", baseRev=before.rev, opId=new_id(), origin="ui:test",
                        changes=[change("SetProject", project=project_table(document)),
                                 change("PutDefinition", id="work", card=card_table({"type": "code"}),
                                        readme=card_readme("Work")),
                                 *(change("PutSource", path=f"definitions/work/{name}",
                                          bytes=content.encode()) for name, content in files.items())])
    assert saved.rev == before.rev + 1
    output, plans, _ = completed_definition(client, project)
    assert "minimal Card ran" in output
    dependencies = client.call("CardDependenciesRequest", card=path("work"), atRev=saved.rev)
    plan, = plans
    assert dependencies.built and text(dependencies.output) == str(plan)
    requisites = subprocess.check_output(["nix-store", "--query", "--requisites", plan], text=True)
    assert [text(p) for p in dependencies.paths] == sorted(requisites.splitlines())


def test_null_run_emits_trigger_empty_and_exports_without_a_worker(core_factory, project):
    client = core_factory().connect()
    graph = Project(project).card("start", {"type": "trigger"})
    graph.card("data", {"type": "code", "inputs": [{"name": "go"}], "recordIO": "on"},
               sources={"default.nix": """{ params, inputs }: assert inputs == {}; {
                 run = null;
                 exports.message = "from Nix";
                 exports.unused = throw "unused exports must remain lazy";
                 probe = throw "a null run must skip worker selection";
               }"""})
    graph.card("work", definition(inputs=[{"name": "data"}], recordIO="on"),
               outputs=EMPTY_OUTPUTS, sources=sources(expression(
                   'assert builtins.attrNames inputs == [ "data" ]; inputs.data.message')))
    graph.connect("start", "out", "data", "go").connect("data", "out", "work", "data")
    graph.save(client)

    output, _, invocation = completed_definition(client, project, start="start")
    assert "from Nix" in output
    record = client.call("RunRecordRequest", runId=text(invocation.runId), card=path("data")).record
    before, = record.inputs
    after, = record.outputs
    assert text(after.name) == "out"
    assert text(after.rootType) == text(before.rootType) == "tsugumi.builtin.Empty"
    assert bytes(after.schemaBfbs) == bytes(before.schemaBfbs)
    assert bytes(after.inlineBytes) == bytes(before.inlineBytes) != b""
    assert not record.summary.executionJobId


@pytest.mark.parametrize("value,outputs,expected", [
    ("null", None, [{}]),
    ("[]", "table Value {} table Outputs { out:Value; } root_type Outputs;", []),
])
def test_collect_distinguishes_null_run_from_empty_list(core_factory, project, tmp_path,
                                                       value, outputs, expected):
    client = core_factory().connect()
    graph = Project(project).card("start", {"type": "trigger"})
    graph.card("work", {"type": "code", "inputs": [{"name": "in"}]}, outputs=outputs,
               sources={"default.nix": "{ params, inputs }: { run = " + value + "; }"})
    graph.card("collect", {"type": "collect", "recordIO": "on"})
    graph.connect("start", "out", "work", "in").connect("work", "out", "collect", "in")
    graph.save(client)
    run_id = run(client, "start", propagate=True)
    status = wait_run(client, run_id)
    assert status.state == RunState.succeeded, status.failure and text(status.failure.diagnostic)
    assert collected_items(client, tmp_path / "decode", run_id) == expected


@pytest.mark.parametrize("body,outputs,diagnostic", [
    ("", None, "a Card needs run"),
    ("run = [];", None, "_outputs.fbs"),
    ("run = null;", EMPTY_OUTPUTS, "_outputs.fbs"),
])
def test_null_run_must_match_the_static_output_contract(core_factory, project, body, outputs, diagnostic):
    client = core_factory().connect()
    Project(project).card("work", {"type": "code"}, outputs=outputs, sources={
        "default.nix": "{ params, inputs }: { " + body + " }",
    }).save(client)
    status = wait_run(client, run(client))
    assert status.state == RunState.failed
    assert diagnostic in text(status.failure.diagnostic)


@pytest.mark.parametrize("probe_body,score,diagnostic", [
    ("printf 'reading complete\\n0\\n'", 0, None),
    ("printf 'reading complete\\n-4.25\\n'", -4.25, None),
    ("printf 'reading complete\\n5\\n'; exit 2", None, "exited with status 2"),
    ("printf 'reading complete\\n5 MHz\\n'", None, "must be a finite number"),
])
def test_local_probe_failure_and_ineligible_scores_explain_rejection(
        core_factory, project, probe_body, score, diagnostic):
    client = core_factory().connect()
    Project(project).card("work", definition(recordLogs="off", recordIO="off"),
                          outputs=EMPTY_OUTPUTS, sources={
        "default.nix": ARGUMENTS + """{
          run = throw "the rejected worker must never evaluate run";
          probe = pkgs.writeShellScriptBin "probe" """ + "''\n" + probe_body + "\n''; }",
    }).save(client)
    run_id = run(client, "work", propagate=False)
    status = wait_run(client, run_id)
    assert status.state == RunState.failed
    assert "the Card was not started" in text(status.failure.diagnostic)
    assert "no worker received a positive probe score" in text(status.failure.diagnostic)
    assert "local:" in text(status.failure.diagnostic)
    args = {text(a.key): text(a.value) for a in status.failure.args}
    assert args == {"stage": "worker_selection",
                    "worker:local": "not_positive" if score is not None else "failed"}
    record = client.call("RunRecordRequest", runId=run_id, card=path("work")).record
    assert not record.recordIo
    if diagnostic:
        assert diagnostic in text(status.failure.diagnostic)


# The evaluation that times out never finishes: about 10^10 additions.
ENDLESS = ("builtins.foldl' (a: i: builtins.foldl' (b: j: b + 1) a "
           "(builtins.genList (x: x) 100000)) 0 (builtins.genList (x: x) 100000)")


@pytest.mark.parametrize("probe,settings,diagnostic", [
    ('throw "the probe cannot be evaluated"', {}, "the probe cannot be evaluated"),
    ("builtins.seq (" + ENDLESS + ") null", {"buildTimeoutSeconds": 1}, "buildTimeoutSeconds"),
], ids=["evaluation-fails", "evaluation-times-out"])
def test_probe_evaluation_failure_leaves_no_worker_eligible(
        core_factory, project, probe, settings, diagnostic):
    client = core_factory().connect()
    Project(project).card("work", definition(recordLogs="off", recordIO="off", **settings),
                          outputs=EMPTY_OUTPUTS, sources={
        "default.nix": ARGUMENTS + """{
          run = throw ("run-was-" + "evaluated");
          probe = """ + probe + "; }",
    }).save(client)
    run_id = run(client, "work", propagate=False)
    status = wait_run(client, run_id)
    assert status.state == RunState.failed
    message = text(status.failure.diagnostic)
    assert "the Card was not started" in message, message
    assert diagnostic in message, message
    assert status.failure.kind == FailureKind.unsupported
    # Nix's trace quotes the definition's source: the marker is only whole when thrown.
    assert "run-was-evaluated" not in message, message


def test_a_probe_that_times_out_is_named_as_the_reason_the_card_did_not_start(
        core_factory, project):
    client = core_factory().connect()
    Project(project).card("work", definition(), outputs=EMPTY_OUTPUTS, sources={
        "default.nix": ARGUMENTS + """{
          run = throw "the timed-out worker must never evaluate run";
          probe = pkgs.writeShellScriptBin "probe" ''
            echo measuring
            ${pkgs.coreutils}/bin/sleep 60
          ''; }""",
    }).save(client)
    run_id = run(client, "work", propagate=False)
    status = wait_run(client, run_id)
    assert status.state == RunState.failed
    diagnostic = text(status.failure.diagnostic)
    assert "the Card was not started" in diagnostic
    assert "local: the probe timed out after 5 s" in diagnostic
    args = {text(a.key): text(a.value) for a in status.failure.args}
    assert args == {"stage": "worker_selection", "worker:local": "timeout", "timeout:local": "5"}


def test_settings_remeasure_local_probes_without_starting_a_card_run(
        core_factory, project, tmp_path):
    identity = "b2c3d4"
    state = project / ".tsugumi"
    state.mkdir(exist_ok=True)
    (state / "project-id").write_text(identity)
    control = tmp_path / "probe-control"
    control.mkdir()
    host = Host(tmp_path / "host")
    try:
        authorization = host.call("ExecutionProjectAuthorizeRequest", projectId=identity,
                                  path=str(project), controlDir=str(control))
        daemon = core_factory(env={
            "TSUGUMI_EXECUTION_BROKER": text(authorization.endpoint),
            "TSUGUMI_EXECUTION_BROKER_CAPABILITY_FILE": text(authorization.capabilityFile),
        })
        client = daemon.connect()
        host.call("RegisterProjectRequest", projectId=identity,
                  endpoint=f"unix:{daemon.unix}",
                  path=str(project))
        graph = Project(project)
        for card_id, body in [("zero", "echo 0"), ("broken", "echo 7; exit 3")]:
            graph.card(card_id, definition(recordLogs="off", recordIO="off"),
                       outputs=EMPTY_OUTPUTS, sources={"default.nix": ARGUMENTS + """{
                run = throw "settings must never call run";
                probe = pkgs.writeShellScriptBin "probe" ''\n""" + body + "\n''; }"})
        graph.save(client)
        for card_id in ("zero", "broken"):
            assert wait_run(client, run(client, card_id, propagate=False)).state == RunState.failed
        initial = host.call("ExecutionServicesRequest").services[0].probes
        refreshed = host.call("ExecutionProbeRemeasureRequest", id="local").services[0].probes
        assert len(initial) == len(refreshed) == 2
        assert min(row.measuredAt for row in refreshed) > max(row.measuredAt for row in initial)
        assert sorted(row.score for row in refreshed if row.score is not None) == [0]
        failure, = [row for row in refreshed if row.score is None]
        assert "exited with status 3" in text(failure.failure)
        assert len(client.call("RunHistoryRequest").runs) == 2
    finally:
        host.close()


def test_missing_params_file_evaluates_to_empty_set(core_factory, project):
    client = core_factory().connect()
    Project(project).card("work", definition(), outputs=EMPTY_OUTPUTS, sources={
        "default.nix": "{ params, inputs }: { run = throw \"unused run\"; }",
    }).save(client)
    assert not (project / "definitions/work/params.nix").exists()
    result = client.call("EvaluateNixRequest", card=path("work"), expression="params")
    assert result.failure is None, result.failure and text(result.failure.diagnostic)
    assert json.loads(text(result.json)) == {}


@pytest.mark.parametrize("changed_input", [
    "entry", "import", "read-file", "file-added", "file-removed", "nix-param",
    "param-name", "output-schema",
])
def test_changed_input_runs_the_new_definition(core_factory, project, changed_input):
    """An input edit changes output and identity, and drops the old resident."""
    settings = definition()
    outputs = EMPTY_OUTPUTS
    files = {"default.nix": expression('"first"')}
    changed_file, replacement = "default.nix", expression('"second"')
    first, second = "first\n", "second\n"
    if changed_input == "import":
        files = {"default.nix": expression("import ./message.nix"), "message.nix": '"first"'}
        changed_file, replacement = "message.nix", '"second"'
    elif changed_input == "read-file":
        files = {"default.nix": expression("builtins.readFile ./message.txt"), "message.txt": "first"}
        changed_file, replacement = "message.txt", "second"
    elif changed_input in ("file-added", "file-removed"):
        # Directory enumeration and pathExists observe additions/removals even
        # when no pre-existing file has changed.
        present = ('builtins.hasAttr "optional.txt" (builtins.readDir ./.)'
                   if changed_input == "file-added" else 'builtins.pathExists ./optional.txt')
        files = {"default.nix": expression(
            'if ' + present + ' then builtins.readFile ./optional.txt else "first"')}
        changed_file, replacement = "optional.txt", "second" if changed_input == "file-added" else None
        if changed_input == "file-removed":
            files[changed_file] = "second"
            first, second = second, first
    elif changed_input == "nix-param":
        files = {"default.nix": expression("params.message"),
                 "params.nix": '{ message = "first"; }'}
        changed_file = "params.nix"
        replacement = '{ message = "second"; }'
    elif changed_input == "param-name":
        files = {"default.nix": expression(schema_says("./params.nix", "second", "second", "first")),
                 "params.nix": '{ first = "value"; }'}
        changed_file, replacement = "params.nix", '{ second = "value"; }'
    elif changed_input == "output-schema":
        files = {"default.nix": expression(
            schema_says("./_outputs.fbs", "Second", "outputs.out.Second", "outputs.out.First"))}
        outputs = 'table First { value:string; } table Outputs { out:First; } root_type Outputs;'
        changed_file, replacement = "_outputs.fbs", outputs.replace("First", "Second")
        first, second = "outputs.out.First\n", "outputs.out.Second\n"
    client = core_factory().connect()
    Project(project).card("work", settings, outputs=outputs, sources={**synthetic_sources(), **files}).save(client)
    before = completed_definition(client, project)
    assert before[0] == first

    target = project / "definitions/work" / changed_file
    original = target.read_bytes() if changed_input == "entry" else None
    if replacement is None:
        target.unlink()
    else:
        target.write_text(replacement)
    reload_project(client)
    after = completed_definition(client, project)
    assert after[0] == second
    assert after[1] - before[1]
    if original is not None:
        target.write_bytes(original)
        reload_project(client)
        output, plans, _ = completed_definition(client, project)
        assert output == first and plans == after[1]


@pytest.mark.parametrize("case", ["missing", "changed", "unlocked"])
def test_project_requires_a_lock_for_each_declared_name(core_factory, project, case):
    entries = fixture_locks()
    if case == "missing":
        write_lock(project, [entry for entry in entries if entry["name"] != "nixpkgs"])
    elif case == "changed":
        edit_json(project / "tsugumi.json", lambda doc: doc["nixPath"][0].update(url=entries[0]["url"] + "-changed"))
    else:
        # A pin with only a NAR hash names content its URL may no longer serve.
        write_lock(project, [{k: v for k, v in entry.items() if k != "rev"} for entry in entries])
    client = core_factory().connect()
    Project(project).card("work", definition(), outputs=EMPTY_OUTPUTS, sources=sources(
        expression('"unused"'))).save(client)
    status = wait_run(client, run(client))
    assert status.state == RunState.failed
    assert status.failure.kind == FailureKind.nix_failed
    if case == "unlocked":
        nixpkgs = next(entry for entry in entries if entry["name"] == "nixpkgs")
        assert (f'nixPath "nixpkgs" in tsugumi.lock has no revision or immutable URL for {nixpkgs["url"]}'
                in text(status.failure.diagnostic))
    else:
        assert 'nixPath "nixpkgs" needs an update' in text(status.failure.diagnostic)
        assert '"action":"lock_update","arguments":{"name":"nixpkgs"}' in text(status.failure.diagnostic)


def test_lock_refuses_a_tarball_without_a_locked_reference(core_factory, tmp_path):
    contents = tmp_path / "library"
    contents.mkdir()
    (contents / "default.nix").write_text('"unused"')
    archive = tmp_path / "library.tar.gz"
    with tarfile.open(archive, "w:gz") as tar:
        tar.add(contents, arcname="library")
    url = "tarball+" + archive.resolve().as_uri()
    client = core_factory().connect()
    with pytest.raises(RpcFailure) as failure:
        client.call("NixPathLockSourceRequest", url=url)
    assert f"Nix reports no revision or immutable URL for {url}" in str(failure.value)


def test_explicit_lock_returns_a_revision_and_hash(core_factory, project):
    target = project / "tsugumi.lock"
    pin = next(entry for entry in fixture_locks() if entry["name"] == "nixpkgs")
    url = f"github:NixOS/nixpkgs/{pin['rev']}"
    target.write_text('{"entries":[]}')
    edit_json(project / "tsugumi.json", lambda doc: doc.update(nixPath=[
        {"name": "nixpkgs", "url": url},
    ]))
    client = core_factory().connect()
    Project(project).card("work", definition(), outputs=EMPTY_OUTPUTS, sources=sources(
        expression('"from locked source"'))).save(client)
    snapshot = client.call("ProjectInspectRequest")
    result = client.call("NixPathLockSourceRequest", url=url)
    assert text(result.rev) == pin["rev"]
    assert text(result.narHash) == pin["narHash"]
    assert json.loads(target.read_text()) == {"entries": []}

    locked = {"entries": [dict(pin, url=url)]}
    old = next(info for info in snapshot.sources if info.path == b"tsugumi.lock")
    client.call("ProjectSaveRequest", baseRev=snapshot.rev, opId=new_id(), origin="ui:test",
                changes=[change("SetProjectLock", path="tsugumi.lock", content=lock_table(locked), baseHash=text(old.hash))])
    assert json.loads(target.read_text()) == locked
    evaluated = client.call("EvaluateNixRequest", card=path("work"),
                            expression="builtins.baseNameOf <nixpkgs/flake.nix>")
    assert evaluated.failure is None, evaluated.failure and text(evaluated.failure.diagnostic)
    assert json.loads(text(evaluated.json)) == "flake.nix"


def test_kit_derivation_is_independent_of_unused_parameter_values(core_factory, project):
    client = core_factory().connect()
    Project(project).card("work", definition(), outputs=EMPTY_OUTPUTS, sources={
        "params.nix": "{ used = 1; unused = 7; }",
        "default.nix": ARGUMENTS + """
          let sdk = import <tsugumi-kit/sdk/python> { inherit pkgs; };
          in {
            run = sdk.pythonCard {
              params = { inherit (params) used; };
              inputs = ./_inputs.fbs;
              outputs = ./_outputs.fbs;
              src = ./src;
            };
          }
        """,
        "src/main.py": "",
    }).save(client)

    def drv():
        result = client.call("EvaluateNixRequest", card=path("work"),
                             expression="(import ./. { inherit params inputs; }).run.drvPath")
        assert result.failure is None, result.failure and text(result.failure.diagnostic)
        return json.loads(text(result.json))

    before = drv()
    (project / "definitions/work/params.nix").write_text("{ used = 1; unused = 42; }")
    reload_project(client)
    assert drv() == before
    (project / "definitions/work/params.nix").write_text("{ used = 2; unused = 42; }")
    reload_project(client)
    assert drv() != before


def test_undeclared_search_path_reports_the_project_names(core_factory, project, monkeypatch):
    monkeypatch.setenv("NIX_PATH", f"missing={project}")
    client = core_factory().connect()
    Project(project).card("work", definition(), outputs=EMPTY_OUTPUTS, sources=sources(
        expression("toString <missing>"))).save(client)
    status = wait_run(client, run(client))
    assert status.state == RunState.failed
    assert status.failure.kind == FailureKind.nix_failed
    assert "undeclared nixPath name 'missing' (declared: nixpkgs, tsugumi-kit)" in text(status.failure.diagnostic)


@pytest.mark.parametrize("dependency_input", ["export", "schema"])
def test_connected_input_change_replaces_downstream_definition(core_factory, project, dependency_input):
    """A producer's export or type is an input even with unchanged consumer files."""
    outputs = 'table First { value:string; } table Outputs { out:First; } root_type Outputs;'
    producer = (ARGUMENTS + '{ exports.message = "first";'
                ' exports.unused = throw "exports must be lazy"; run = ' + synthetic_run('"producer"') + '; }')
    value = "inputs.producer.message" if dependency_input == "export" else (
        schema_says("./_inputs.fbs", "Second", "inputs.data.Second", "inputs.data.First"))
    files = {f"definitions/{name}/{file}": content for name, outputs_ in
             (("producer", [("out", first_table("token"))]), ("work", []))
             for file, content in synthetic_sources(outputs_).items()}
    write(project, {
        "producer": {**definition(), "_outputs": outputs, "_nix": producer},
        "work": {**definition(inputs=[{"name": "data"}]),
                 "_outputs": EMPTY_OUTPUTS, "_nix": expression(value)},
    }, [card("producer", "producer"), card("work", "work")], [conn("producer", "out", "work", "data")], files)
    client = core_factory().connect()
    before = completed_definition(client, project, start="producer")
    target = project / "definitions/producer" / ("default.nix" if dependency_input == "export" else "_outputs.fbs")
    original = target.read_text()
    target.write_text(original.replace('"first"', '"second"') if dependency_input == "export"
                      else original.replace("First", "Second"))
    reload_project(client)
    after = completed_definition(client, project, start="producer")
    expected = ("first\n", "second\n") if dependency_input == "export" else (
        "inputs.data.First\n", "inputs.data.Second\n")
    assert (before[0], after[0]) == expected
    assert after[1] - before[1]


@pytest.mark.parametrize("list_run", [False, True])
def test_run_and_explicit_views_are_in_the_plan_closure(core_factory, project, list_run):
    """Keep declaration order and build references, including a standalone HTML file."""
    client = core_factory().connect()
    library = synthetic_run('"views"')
    # A passthru entry would fail if the evaluator tried to read or merge it.
    library = "(" + library + ').overrideAttrs (_: { passthru.views = throw "implicit views"; })'
    body = ('[ { label = "first"; run = library; } { label = "second"; run = library; } ]'
            if list_run else 'library')
    views = """[
      { name = "second"; type = "html"; blob = ./notes.html; }
      { name = "first"; type = "dawn"; blob = pkgs.writeText "view.wasm" "opaque"; }
    ]""" if list_run else '[ ]'
    entry = (ARGUMENTS + "let library = " + library + "; in { run = " + body
             + '; api = throw "api must stay lazy"; views = ' + views + "; }")
    Project(project).card("work", definition(), outputs=EMPTY_OUTPUTS, sources=sources(
        entry, **{"notes.html": "<!doctype html><p>View</p>"})).save(client)
    run_id = run(client)
    assert wait_run(client, run_id).state == RunState.succeeded
    plan_path, = local_plans(project)
    plan = json.loads(plan_path.read_text())
    assert set(plan) == {"runs", "views"}
    assert len(plan["runs"]) == (2 if list_run else 1)
    assert all((Path(package) / "lib/card.so").is_file() for package in plan["runs"])
    assert [(view["name"], view["type"]) for view in plan["views"]] == (
        [("second", "html"), ("first", "dawn")] if list_run else [])
    if list_run:
        assert Path(plan["views"][0]["blob"]).read_text() == "<!doctype html><p>View</p>"
        records = client.call("RunInvocationsRequest", runId=run_id, card=path("work")).records
        assert [text(row.implementationLabel) or "" for row in records] == ["first", "second"]
    paths = subprocess.check_output(["nix-store", "--query", "--requisites", plan_path], text=True).splitlines()
    assert {str(plan_path), *plan["runs"], *(v["blob"] for v in plan["views"])} <= set(paths)


@pytest.mark.parametrize("body, message", [
    ('run = "echo legacy";', "must be a derivation"),
    ('run = [ (pkgs.writeText "bare" "run") ];', "each run list entry"),
    ('run = "legacy"; preRun = "true";', "unknown Card attributes: preRun"),
    ('run = []; views = {};', "Card views must be a list"),
    ('run = []; views = throw "views are broken";', "views are broken"),
    ('run = []; views = [{ name = "x"; type = "js"; blob = ./default.nix; }];',
     "a Card view must declare"),
])
def test_legacy_definition_forms_are_rejected(core_factory, project, body, message):
    client = core_factory().connect()
    Project(project).card("work", definition(), outputs=EMPTY_OUTPUTS, sources={
        "default.nix": ARGUMENTS + "{ " + body + " }",
    }).save(client)
    status = wait_run(client, run(client))
    assert status.state == RunState.failed
    assert status.failure.kind == FailureKind.nix_failed
    assert message in text(status.failure.diagnostic)


def test_subgraph_shares_root_pins_but_not_parent_exports(core_factory, project):
    pins = {entry["name"]: entry for entry in fixture_locks()}
    root_lock = [pins["nixpkgs"], dict(pins["nixpkgs"], name="shared"),
                 dict(pins["nixpkgs"], name="root-only")]
    external_lock = [pins["nixpkgs"], dict(pins["tsugumi-kit"], name="shared"),
                     dict(pins["tsugumi-kit"], name="external-only")]
    outputs = 'table First { value:string; } table Outputs { out:First; } root_type Outputs;'
    lookup = 'builtins.hashFile "sha256" <shared/flake.nix>'
    producer = (ARGUMENTS + "{ exports.marker = import ./nested/lookup.nix; run = "
                + synthetic_run('"producer"') + "; }")
    consumer = expression(
        'if inputs ? producer then throw "external Card received root exports" '
        'else if (builtins.tryEval <external-only>).success then throw "nested pin leaked" '
        'else if import ./nested/lookup.nix == builtins.hashFile "sha256" <root-only/flake.nix> '
        'then "shared" else throw "different root pins"')
    defs = {
        "producer": {**definition(), "_nix": producer, "_outputs": outputs},
        "work": {**definition(inputs=[{"name": "data"}]), "_nix": consumer, "_outputs": EMPTY_OUTPUTS},
    }
    files = {
        f"definitions/{name}/{file}": content
        for name, ports in (("producer", [("out", first_table("token"))]), ("work", []))
        for file, content in {**synthetic_sources(ports), "nested/lookup.nix": lookup}.items()
    }
    outer = card_in_card("outer", [card("work", "work")], [],
                        {"inputs": {"data": {"card": "work", "port": "data"}}, "outputs": {}})
    write(project, defs, [card("producer", "producer"), outer],
          [conn("producer", "out", "outer", "data")], files, locked=root_lock)
    external = project / "externals/outer"
    edit_json(external / "tsugumi.json", lambda doc: doc.update(nixPath=declarations(external_lock)))
    write_lock(external, external_lock)
    client = core_factory().connect()
    assert completed_definition(client, project, card="outer/work", start="producer")[0] == "shared\n"


def test_nested_lock_cannot_supply_missing_root_pins(core_factory, project):
    outer = card_in_card("outer", [card("work", "work")], [], {
        "outputs": {"data": {"card": "work", "port": "out"}},
    })
    write(project, {"work": {"type": "code", "_nix": "{ params, inputs }: { run = null; }"}},
          [outer], [], {}, locked=fixture_locks())
    # An old copy may still have a complete lock beside its own document.
    nested = project / "externals/outer"
    edit_json(nested / "tsugumi.json", lambda doc: doc.update(nixPath=declarations(fixture_locks())))
    root_lock = project / "tsugumi.lock"
    root_lock.rename(nested / "tsugumi.lock")
    client = core_factory().connect()

    def lookup():
        return client.call("EvaluateNixRequest", card=path("outer", "work"), expression="toString <nixpkgs>")

    result = lookup()
    assert result.failure and "needs an update to tsugumi.lock" in text(result.failure.diagnostic)
    (nested / "tsugumi.lock").rename(root_lock)
    reload_project(client)
    assert not lookup().failure


def test_root_lock_change_refreshes_nested_exports_and_their_consumers(core_factory, project):
    pins = {entry["name"]: entry for entry in fixture_locks()}

    def entries(name):
        return [pins["nixpkgs"], dict(pins[name], name="shared")]

    outer = card_in_card("outer", [card("data", "data")], [], {
        "outputs": {"data": {"card": "data", "port": "out"}},
    })
    defs = {
        "data": {"type": "code", "_nix":
                 "{ params, inputs }: { run = null; exports.marker = import ./nested/lookup.nix; }"},
        "work": {**definition(inputs=[{"name": "data"}]), "_outputs": EMPTY_OUTPUTS,
                 "_nix": expression("inputs.outer.marker")},
    }
    write(project, defs, [outer, card("work", "work")], [conn("outer", "data", "work", "data")],
          {"definitions/data/nested/lookup.nix": 'builtins.hashFile "sha256" <shared/flake.nix>',
           **{f"definitions/work/{k}": v for k, v in synthetic_sources().items()}},
          locked=entries("nixpkgs"))
    client = core_factory().connect()

    def marker(card, expr):
        result = client.call("EvaluateNixRequest", card=path(*card), expression=expr)
        assert not result.failure, result.failure and text(result.failure.diagnostic)
        return json.loads(text(result.json))

    def snapshot():
        direct = marker(["outer", "data"], "import ./nested/lookup.nix")
        assert marker(["work"], "inputs.outer.marker") == direct
        plan = client.call("CardDependenciesRequest", card=path("work"))
        return direct, text(plan.derivation)

    first, plan = snapshot()
    assert snapshot() == (first, plan)
    # Only the root lock changes. The declaration's URL remains the same.
    updated = entries("tsugumi-kit")
    updated[1]["url"] = pins["nixpkgs"]["url"]
    write_lock(project, updated)
    reload_project(client)
    second, new_plan = snapshot()
    assert first != second
    assert plan != new_plan
    assert not (project / "externals/outer/tsugumi.lock").exists()


def test_target_system_change_selects_new_packages_and_definition(core_factory, project):
    """Changing an available execution system changes the package set and worker."""
    client = core_factory().connect()
    service, = client.call("ProjectInspectRequest").executionServices
    native = text(service.nativeSystem)
    foreign = next((text(s) for s in service.systems if text(s) != native), None)
    if foreign is None:
        pytest.skip("requires a second local system with binfmt_misc and Nix extra-platforms (shared VM)")
    Project(project).card("work", definition(), outputs=EMPTY_OUTPUTS,
                          sources=sources(expression("builtins.currentSystem"))).save(client)
    before = completed_definition(client, project)
    assert before[0] == native + "\n"
    edit_json(project / "definitions/work/_card.json", lambda card: card.update(systems=[foreign]))
    reload_project(client)
    after = completed_definition(client, project)
    assert after[0] == foreign + "\n"
    foreign_plan, = after[1] - before[1]
    plan = json.loads(foreign_plan.read_text())
    assert plan["worker"].endswith("/bin/tsugumi-worker")
    assert Path(plan["worker"]).is_file()


def test_only_explicit_timestamp_changes_the_plan_across_restarts(daemon, project):
    client = daemon.connect()
    entry = expression("toString (builtins.currentTime or params.timestamp)")
    Project(project).card("work", definition(params={"timestamp": 1700000000}),
                          outputs=EMPTY_OUTPUTS, sources=sources(entry)).save(client)

    def snapshot():
        output, _, _ = completed_definition(client, project)
        plan = client.call("CardDependenciesRequest", card=path("work"))
        return output, text(plan.derivation)

    first = snapshot()
    assert first[0] == "1700000000\n"
    assert snapshot() == first
    daemon.restart()
    client = daemon.connect()
    assert snapshot() == first

    (project / "definitions/work/params.nix").write_text("{ timestamp = 1700000001; }")
    reload_project(client)
    output, plan = snapshot()
    assert output == "1700000001\n"
    assert plan != first[1]


def test_process_environment_is_not_an_implicit_definition_input(core_factory, project, monkeypatch):
    """Restricted evaluation masks the process environment from getEnv."""
    write(project, {"work": {**definition(), "_outputs": EMPTY_OUTPUTS,
                            "_nix": expression('"masked:" + builtins.getEnv "TSUGUMI_EVALUATION_SECRET"')}},
          [card("work", "work")], [], {"definitions/work/" + name: content
                                       for name, content in synthetic_sources().items()})
    monkeypatch.setenv("TSUGUMI_EVALUATION_SECRET", "first")
    assert completed_definition(core_factory().connect(), project)[0] == "masked:\n"


def test_impure_file_read_cannot_fall_back_to_an_old_definition(core_factory, project, tmp_path):
    """Restricted evaluation rejects a new absolute file input outside the confirmed sources."""
    client = core_factory().connect()
    Project(project).card("work", definition(), outputs=EMPTY_OUTPUTS,
                          sources=sources(expression('"first"'))).save(client)
    assert completed_definition(client, project)[0] == "first\n"
    outside = tmp_path / "outside.txt"
    outside.write_text("must not reach Nix")
    (project / "definitions/work/default.nix").write_text(expression(
        "builtins.readFile (/. + " + nix_string(str(outside.resolve())) + ")"))
    reload_project(client)
    run_id = run(client)
    status = wait_run(client, run_id)
    assert status.state == RunState.failed
    assert status.failure.kind == FailureKind.nix_failed


def test_local_tools_come_from_the_definition(core_factory, project):
    """A Card runs the tools it declared to its builder, including on cached runs."""
    from harness.real_cards import DEFINITION_TOOLS_NIX, TXT
    from harness.observations import decode_scalar, read_output

    client = core_factory().connect()
    Project(project).card("work", {"type": "code", "sandbox": {"filesystem": False}, "recordIO": "on"},
                          outputs=TXT, sources={"default.nix": DEFINITION_TOOLS_NIX}).save(client)
    observed = []
    for _ in range(2):
        run_id = run(client)
        status = wait_run(client, run_id)
        assert status.state == RunState.succeeded, status.failure and text(status.failure.diagnostic)
        search, tool = decode_scalar(read_output(client, run_id)).split(";")
        assert ":" not in search and search.endswith("/bin")
        assert Path(tool).name == "jq"
        observed.append((search, tool))
    assert observed[0] == observed[1]
