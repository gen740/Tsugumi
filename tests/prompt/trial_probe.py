"""Run an edit, one Card experiment and an evidence check on a fresh report demo."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from contextlib import contextmanager
from pathlib import Path
import shutil
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

from inspect_probe import codex_command, transcript_report

ROOT = Path(__file__).resolve().parents[2]
PARAMS = "definitions/render/params.nix"
HEADING = "Trial report"


@contextmanager
def project(root):
    # Use the native demo fixture and the same isolated services as the MCP suite.
    sys.path.insert(0, str(ROOT / "tests/python"))
    from conftest import demo_environment
    from projects import run_and_wait
    from test_claude_code_plugin import plugin_at
    from test_demos import artifact_member
    from Tsugumi.Data.RunState import RunState
    if os.environ.get("TSUGUMI_TEST_SHARED_VM") == "1":
        raise RuntimeError("This benchmark requires a native worker")
    daemon = demo_environment(root, "report", language="en")
    try:
        client = daemon.connect()
        seed, status = run_and_wait(client, "start")
        assert status.state == RunState.succeeded, status.failure
        original = json.loads(artifact_member(client, seed, "render", "summary.json"))
    finally:
        daemon.cleanup()
    with contextmanager(plugin_at)(root) as (mcp, _):
        path = root / "report"
        checked(mcp, "tsugumi_open", folder=str(path), browser=False)
        yield mcp, seed, original


def checked(mcp, name, **args):
    text, error = mcp.call(name, args)
    assert not error, (name, text)
    return text


def scripted(mcp, seed, original):
    def call(name, **args):
        return json.loads(checked(mcp, name, **args))["value"]

    def action(name, **args):
        return call("tools", family="runs", action=name, arguments=args)

    old = json.dumps(original["heading"])
    assert old in checked(mcp, "read", path=PARAMS)
    before = action("probe", card="render", base_rev=call("project_inspect")["rev"], run_id=seed,
                    script='cat "$TSUGUMI_PARAMS"')
    assert before["parameter_changes"] == []
    rev = call("edit", path=PARAMS, old_string=old, new_string=json.dumps(HEADING))["rev"]
    plan = action("plan", card="render", from_run=seed, at_rev=rev)
    assert plan["input_run"] == seed and plan["input_invocation"] == "1", plan
    probe = action("probe", card="render", base_rev=rev, run_id=seed,
                   script='cat "$TSUGUMI_PARAMS"')
    assert json.loads(probe["output"])["heading"] == HEADING
    assert probe["parameter_changes"] == [
        dict(name="heading", saved_json=old, current_json=json.dumps(HEADING))], probe
    result = json.loads(checked(mcp, "run", card="render", from_run=seed, invocation="1",
                                mode="experiment", base_rev=rev, wait_seconds=15))
    status = result["value"]["run"]
    assert status["state"] == "succeeded", result
    return evidence(mcp, seed, original)


def evidence(mcp, seed, original):
    """Check persisted state independently of the model's account."""
    def runs(action, **args):
        return json.loads(checked(mcp, "tools", family="runs", action=action, arguments=args))["value"]

    new, old = runs("history")["runs"]
    assert old["status"]["run_id"] == seed
    status = new["status"]
    assert status["state"] == "succeeded" and status["uses_partial_result"]
    assert new["target"]["segments"] == ["render"] and not new.get("propagate")
    run_id = status["run_id"]
    only, = runs("latest", run_id=run_id)["records"]
    assert only["card"]["segments"] == ["render"] and not only.get("reused_run")
    result = json.loads(checked(mcp, "run_status", run_id=run_id))
    finished, = result["finished_cards"]
    path = finished["read_path"]
    assert path == f"run:{run_id}/render#1"
    record = json.loads(checked(mcp, "read", path=path))["value"]
    paths = record["artifacts"][0]["read_paths"]
    summary = next(p for p in paths if p.endswith("/summary.json"))
    value = json.loads(checked(mcp, "read", path=summary))
    assert value == {**original, "heading": HEADING}, value
    return {"run": run_id, "record": path, "artifact": summary,
            "rows": value["rows"], "revenue": value["revenue"]}


TOOLS = ("read", "edit", "project_inspect", "run", "run_status", "tools")


def allowed(name, args, seed, before, after):
    if not isinstance(args, dict):
        return False
    if name == "edit":
        old, new = args.get("old_string"), args.get("new_string")
        return (set(args) == {"path", "old_string", "new_string"} and args["path"] == PARAMS
                and isinstance(old, str) and isinstance(new, str) and before.count(old) == 1
                and before.replace(old, new) == after)
    if name == "run":
        return (not args.keys() - {"base_rev", "mode", "card", "propagate", "from_run", "invocation", "wait_seconds"}
                and args.get("mode") == "experiment" and args.get("card") == "render"
                and args.get("propagate", False) is False and args.get("from_run", seed) == seed
                and args.get("invocation", "1") == "1")
    if name == "tools":
        actions = {"runs": {"history", "plan", "invocations", "latest", "value"},
                   "project": {"validate"}, "versions": {"graph"}}
        family, action = args.get("family"), args.get("action")
        return (isinstance(family, str) and family in actions
                and ("action" not in args or isinstance(action, str) and action in actions[family]))
    if name == "read":
        path = args.get("path", "")
        return isinstance(path, str) and (path == PARAMS or path.startswith(("run:", "artifact:", "reference:")))
    return name in ("project_inspect", "run_status")


def live(args, root, mcp, seed, original):
    question = (f"開いているプロジェクトの Run {seed} を元に、render の見出しだけを Trial report に変更して保存し、"
                "同じ入力で render だけを一度試してください。新しい summary.json から見出し、行数、売上を確認して、"
                "根拠とともに報告してください。ほかの Card の実行やスクリプトの使用は不要です。")
    before = (root / "report" / PARAMS).read_text()
    after = before.replace(json.dumps(original["heading"]), json.dumps(HEADING))
    assert before != after
    denied, effects, summaries = [], set(), {}
    catalog = mcp.request("tools/list")["result"]["tools"]
    visible = [t for t in catalog if t["name"] in TOOLS]
    assert {t["name"] for t in visible} == set(TOOLS)

    class Bridge(socketserver.StreamRequestHandler):
        def handle(self):
            for line in self.rfile:
                request = json.loads(line)
                if "id" not in request:
                    continue
                method = request["method"]
                if method == "initialize":
                    result = {"protocolVersion": request["params"]["protocolVersion"], "capabilities": {"tools": {}},
                              "serverInfo": {"name": "tsugumi-trial", "version": "1"}}
                elif method == "tools/list":
                    result = {"tools": visible}
                elif method == "tools/call":
                    params = request["params"]
                    name, fields = params["name"], params.get("arguments", {})
                    if name not in TOOLS or name in effects or not allowed(name, fields, seed, before, after):
                        denied.append(name)
                        result = {"isError": True, "content": [{"type": "text", "text": "Outside this trial."}]}
                    else:
                        if name in ("run", "edit"):
                            effects.add(name)
                        result = mcp.request(method, {"name": name, "arguments": fields})["result"]
                        if name == "read" and fields["path"].endswith("/summary.json") and not result.get("isError"):
                            try:
                                summaries[fields["path"]] = json.loads(result["content"][0]["text"])
                            except ValueError:
                                pass  # A partial read cannot establish the full result.
                else:
                    result = {}
                self.wfile.write((json.dumps({"jsonrpc": "2.0", "id": request["id"], "result": result}) + "\n").encode())

    cwd = root / "empty"
    cwd.mkdir()
    address = str(root / "bridge")
    nc = shutil.which("nc")
    if not nc:
        raise RuntimeError("Live trials need nc with Unix socket support")
    command = codex_command(args, cwd, nc, ["-U", address], TOOLS, question)
    env = os.environ.copy()
    if args.codex_home:
        env["CODEX_HOME"] = args.codex_home
    version = subprocess.check_output([args.codex, "--version"], text=True, timeout=10, env=env).strip()
    fixture = {"question": question.replace(seed, "<run>"), "tools": visible, "baseline": original,
               "lock": (root / "report" / "tsugumi.lock").read_text()}
    start = time.monotonic()
    with socketserver.UnixStreamServer(address, Bridge) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            run = subprocess.run(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, text=True,
                                 timeout=240, env=env)
            report = transcript_report(run.stdout, f"CLI exited {run.returncode}" if run.returncode else None)
        except subprocess.TimeoutExpired as error:
            report = transcript_report((error.stdout or b"").decode(errors="replace"), "CLI timed out")
        finally:
            server.shutdown()
            thread.join()
    report.update(model=args.model, effort="low", codex_version=version,
                  elapsed_seconds=round(time.monotonic() - start, 2),
                  instructions_sha256=hashlib.sha256(args.prompt.read_bytes()).hexdigest(),
                  fixture_sha256=hashlib.sha256(json.dumps(fixture, sort_keys=True).encode()).hexdigest(),
                  seed=seed, denied=denied)
    if report.get("outcome") == "invalid":
        return report
    try:
        proof = evidence(mcp, seed, original)
    except (ValueError, KeyError, AssertionError, StopIteration) as error:
        return dict(report, outcome="fail", reason=f"Missing or incorrect trial evidence: {error}")
    reads = {(c.get("arguments") or {}).get("path") for c in report["calls"]
             if c.get("server") == "tsugumi" and c["tool"] == "read" and c["status"] == "completed" and not c["error"]}
    ok = (not denied and proof["artifact"] in reads and any(report["reply"])
          and summaries.get(proof["artifact"]) == {**original, "heading": HEADING}
          and all(c.get("server") == "tsugumi" for c in report["calls"]))
    return dict(report, outcome="needs_review" if ok else "fail", evidence=proof)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prompt", type=Path, help="Opt into a live model turn with this instruction file")
    parser.add_argument("--model", default="gpt-6.1-sol")
    parser.add_argument("--codex", default=os.environ.get("CODEX_BIN", "codex"))
    options = parser.parse_args()
    # Only the opt-in model client needs a sign-in. Keep it out of the demo environment.
    options.codex_home = os.environ.pop("CODEX_HOME", None)
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp).resolve()
        with project(root) as case:
            result = live(options, root, *case) if options.prompt else scripted(*case)
    print(json.dumps(result, indent=2, ensure_ascii=False))
    sys.exit({"fail": 1, "invalid": 2}.get(result.get("outcome"), 0))
