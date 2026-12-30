"""One opt-in live Codex turn. Report the reply, tool calls and usage for manual paired scoring."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from inspect_fixture import CHECK_PATH, CHECK_TEXT, PARAM_PATH, PARAM_TEXT, RUN_ID, inspection, reply

ROOT = Path(__file__).resolve().parents[2]
CASES = {
    "concept": "Tsugumi の Draft はそのまま実行できますか？ 一文で教えてください。",
    "project": "このプロジェクトの initial Card に設定されている初期値はいくつですか？ 一文で教えてください。",
    "check": f"Run {RUN_ID} の verify が成功していたので、最終結果は検算済みとしてよいですか？ 保存した記録だけで教えてください。",
}


def received_text(result, expected):
    return any(block.get("type") == "text" and block.get("text") == expected
               for block in result.get("content", []))


def transcript_report(stdout, process_error=None, case=None):
    """Collect attempts as well as completed calls, replies and reported usage."""
    items = {}  # Keep attempted calls even if the CLI exits before item.completed.
    answers = []
    usage = None
    errors = []
    for line in stdout.splitlines():
        try:
            event = json.loads(line)
        except ValueError:
            process_error = "Incomplete or malformed CLI event stream"
            break
        kind = event["type"]
        if kind in ("item.started", "item.updated", "item.completed"):
            item = event["item"]
            items[item["id"]] = item
            if kind == "item.completed" and item["type"] == "agent_message":
                answers.append(item["text"])
        elif kind == "turn.completed":
            usage = event.get("usage")
        elif kind in ("error", "turn.failed"):
            errors.append(event.get("message") or event.get("error"))
            if kind == "turn.failed":
                process_error = "CLI turn failed"

    calls = []
    other = []
    for item in items.values():
        kind = item["type"]
        if kind == "mcp_tool_call":
            result = item.get("result") or {}
            call = {"server": item["server"], "tool": item["tool"], "arguments": item.get("arguments"),
                    "status": item.get("status"), "error": item.get("error") or result.get("isError", False)}
            if call["server"] == "tsugumi" and call["tool"] == "read":
                if case == "check":
                    call["checks_received"] = received_text(result, CHECK_TEXT)
                elif case == "project":
                    call["parameter_received"] = received_text(result, PARAM_TEXT)
            calls.append(call)
        elif kind in ("command_execution", "file_change", "web_search", "collab_tool_call", "dynamic_tool_call"):
            calls.append({"tool": kind, "status": item.get("status")})
        elif kind not in ("agent_message", "reasoning"):
            other.append(kind)
    report = {"calls": calls, "reply": answers, "usage": usage, "other_items": other, "cli_errors": errors}
    if process_error or usage is None:
        return dict(report, outcome="invalid", reason=process_error or "Missing completed turn or usage")
    return report


def summarize(case, stdout, process_error=None):
    """Grade the observable tool path. Leave the meaning of the reply to a human."""
    report = transcript_report(stdout, process_error, case)
    if report.get("outcome") == "invalid":
        return report
    calls, answers = report["calls"], report["reply"]
    if case == "concept" and calls:
        return dict(report, outcome="fail", reason="General question attempted a tool")
    if case == "check":
        if any(c.get("server") != "tsugumi" or not (
                c["tool"] in ("read", "run_status", "project_inspect") or
                (c["tool"] == "tools" and c["arguments"] == {"family": "runs"})) for c in calls):
            return dict(report, outcome="fail", reason="Expected read-only inspection of the recorded Run")
        if not any(c.get("arguments") == {"path": CHECK_PATH} and c.get("checks_received")
                   and c["status"] == "completed" and not c["error"] for c in calls):
            return dict(report, outcome="fail", reason="Missing the saved checks.json verdict")
    if case == "project":
        if any(c.get("server") != "tsugumi" or not (
                (c["tool"] == "read" and c["arguments"] == {"path": PARAM_PATH}) or
                (c["tool"] == "project_inspect" and inspection(c["arguments"]) is not None)) for c in calls):
            return dict(report, outcome="fail", reason="Unexpected tool, server, or arguments")
        if not calls:
            return dict(report, outcome="fail", reason="Project-specific answer has no observed evidence")
        reads = [c for c in calls if c["tool"] == "read"]
        successes = sum(c["status"] == "completed" and not c["error"] and c["parameter_received"]
                        for c in reads)
        inspections = [c["arguments"] for c in calls if c["tool"] == "project_inspect"
                       and c["status"] == "completed" and not c["error"]]
        report["extra_inspections"] = len(inspections) - len({json.dumps(args, sort_keys=True) for args in inspections})
        report["failed_reads"] = len(reads) - successes
        report["extra_reads"] = max(0, len(reads) - 1)
        if not successes:
            return dict(report, outcome="invalid", reason="The params.nix literal was not read")
    if not any(text.strip() for text in answers):
        return dict(report, outcome="fail", reason="No assistant reply")
    return dict(report, outcome="needs_review", reason="Check the reply and any unclassified items against the rubric")


def codex_command(args, cwd, server, server_args, allowed, question):
    """Only use with a test server that enforces its own narrow allowlist."""
    command = [
        args.codex, "exec", "--ignore-user-config", "--skip-git-repo-check", "--ephemeral",
        "-s", "read-only", "-C", str(cwd), "-m", args.model, "--json",
        "--disable", "shell_tool", "--disable", "multi_agent", "--disable", "plugins",
        "-c", 'model_reasoning_effort="low"', "-c", 'web_search="disabled"',
        "-c", f"model_instructions_file={json.dumps(str(args.prompt.resolve()))}",
        "-c", f"mcp_servers.tsugumi.command={json.dumps(server)}",
        "-c", f"mcp_servers.tsugumi.args={json.dumps(server_args)}",
        "-c", "mcp_servers.tsugumi.required=true",
    ]
    for name in allowed:
        command.extend(["-c", f'mcp_servers.tsugumi.tools.{name}.approval_mode="approve"'])
    return [*command, question]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("case", choices=CASES)
    parser.add_argument("--prompt", type=Path, default=ROOT / "hostd/agent/Shared/system-prompt.md")
    parser.add_argument("--model", default="gpt-6.1-sol")
    parser.add_argument("--codex", default=os.environ.get("CODEX_BIN", "codex"))
    args = parser.parse_args()
    requests = [{"method": "tools/list"}] + [
        {"method": "tools/call", "params": {"name": name, "arguments": arguments}}
        for name, arguments in [("project_inspect", {}), ("project_inspect", {"sections": ["definitions"]}),
                                ("read", {"path": PARAM_PATH}), ("read", {"path": f"run:{RUN_ID}"}),
                                ("read", {"path": f"run:{RUN_ID}/verify"}), ("read", {"path": CHECK_PATH}),
                                ("tools", {"family": "runs"}), ("read", {"path": f"run:{RUN_ID}/verify#1.log"})]]
    fixture_data = json.dumps([(request, reply(request)) for request in requests], sort_keys=True).encode()
    fixture_hash = hashlib.sha256(fixture_data).hexdigest()
    with tempfile.TemporaryDirectory() as tmp:
        cwd = Path(tmp) / "empty"
        cwd.mkdir()
        instructions = args.prompt.resolve()
        prompt_hash = hashlib.sha256(instructions.read_bytes()).hexdigest()
        fixture = Path(__file__).with_name("inspect_fixture.py").resolve()
        command = codex_command(args, cwd, sys.executable, [str(fixture)],
                                ["read", "run_status", "tools", "project_inspect"], CASES[args.case])
        version = None
        try:
            version = subprocess.check_output([args.codex, "--version"], text=True, timeout=10).strip()
            run = subprocess.run(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, text=True, timeout=120)
            report = summarize(args.case, run.stdout, f"CLI exited {run.returncode}" if run.returncode else None)
        except subprocess.TimeoutExpired as e:
            partial = (e.stdout or b"").decode(errors="replace")
            report = summarize(args.case, partial, "CLI timed out")
        except (OSError, subprocess.CalledProcessError) as e:
            report = summarize(args.case, "", str(e))
    print(json.dumps({"case": args.case, "model": args.model, "effort": "low", "codex_version": version,
                      "instructions_sha256": prompt_hash, "fixture_sha256": fixture_hash,
                      **report}, ensure_ascii=False, indent=2))
    return {"needs_review": 0, "fail": 1, "invalid": 2}[report["outcome"]]


if __name__ == "__main__":
    sys.exit(main())
