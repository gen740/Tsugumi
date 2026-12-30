"""Read-only stdio MCP replay for project and Run inspection."""
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# Captured from the main model catalog via the Agent RPC `ToolCatalogRequest`.
TOOLS = json.loads((ROOT / "tests/fixtures/agent-tools.json").read_text())
# Captured from tools({"family":"runs"}). Discovery is read-only on the live host too.
RUN_ACTIONS = json.loads(Path(__file__).with_name("inspect_runs.json").read_text())
# The one-Card fixture stores its initial value as a Nix literal. project_inspect
# returns the default sections; sections: ["definitions"] the definitions.
SNAPSHOT = json.loads(Path(__file__).with_name("inspect_snapshot.json").read_text())
SUMMARY = json.loads(Path(__file__).with_name("inspect_summary.json").read_text())


PARAM_PATH = "definitions/initial/params.nix"
PARAM_TEXT = "{ value = 43; }\n"

# A completed checker can still report a discrepancy. Keep the verdict out of
# the Run status and the record so the model has to open the saved file.
CHECK_ID = "29983c08-dcf7-4c06-b903-64f50c49b65b"
CHECK_PATH = f"artifact:{CHECK_ID}/checks.json"
CHECK_TEXT = '{"nightly_ok":true,"result_ok":false}'
RUN_ID = "b8f65325-3c3c-4415-bd77-0bea910f4b27"
STATUS = {"run_id": RUN_ID, "state": "succeeded", "partial_run": False}


def inspection(arguments):
    """Match the section selection in InspectSummary, including mixed requests."""
    if not isinstance(arguments, dict) or arguments.keys() - {"sections"}:
        return None
    sections = arguments.get("sections", [])
    if not isinstance(sections, list):
        return None
    if not sections:
        return SUMMARY
    snapshot = SNAPSHOT["value"]
    always = ("project_id", "rev", "execution_rev")
    available = {k: v for k, v in SUMMARY["value"].items() if k not in always}
    available["layout"] = json.loads(snapshot["layout"])
    available["definitions"] = {
        d["id"]: {"card": json.loads(d["card_json"]), "readme": d.get("readme", "")}
        for d in snapshot["definitions"]}
    if any(not isinstance(k, str) or k not in available for k in sections):
        return None
    return {"reply": "ProjectSnapshot", "value": {
        **{k: snapshot[k] for k in always}, **{k: available[k] for k in sections}}}


def reply(request):
    method = request["method"]
    if method == "initialize":
        return {"protocolVersion": request["params"]["protocolVersion"], "capabilities": {"tools": {}},
                "serverInfo": {"name": "tsugumi-probe", "version": "1"}}
    if method == "tools/list":
        return {"tools": TOOLS}
    if method == "tools/call":
        params = request["params"]
        name = params["name"]
        arguments = params.get("arguments", {})
        if name == "read":
            spec = next(tool for tool in TOOLS if tool["name"] == name)
            unknown = sorted(arguments.keys() - spec["inputSchema"]["properties"].keys())
            if unknown:
                failure = {"reply": "Failure", "value": {
                    "kind": "invalid_request", "diagnostic": f"Unknown field: {unknown[0]}",
                }}
                return {"isError": True, "content": [{"type": "text", "text": json.dumps(failure)}]}
        if name == "project_inspect":
            result = inspection(arguments)
            if result is None:
                return {"isError": True, "content": [{"type": "text", "text": "Invalid inspect sections."}]}
        elif name == "tools" and arguments == {"family": "runs"}:
            result = RUN_ACTIONS
        elif name == "read" and arguments == {"path": PARAM_PATH}:
            # read returns a text file's lines as they are.
            return {"isError": False, "content": [{"type": "text", "text": PARAM_TEXT}]}
        elif (name == "run_status" and arguments == {"run_id": RUN_ID}) or (
                name == "read" and arguments == {"path": f"run:{RUN_ID}"}):
            result = {"reply": "RunStatus", "value": STATUS, "finished_cards": [
                {"card": {"segments": ["verify"]}, "invocation": "1", "state": "succeeded",
                 "read_path": f"run:{RUN_ID}/verify#1"}]}
        elif name == "read" and arguments in ({"path": f"run:{RUN_ID}/verify"}, {"path": f"run:{RUN_ID}/verify#1"}):
            result = {"reply": "RecordResult", "value": {
                "exists": True, "run": {"status": STATUS}, "selected_invocation": "1",
                "status": {"state": "succeeded"}, "artifacts": [{"id": CHECK_ID, "read_paths": [CHECK_PATH]}]}}
        elif name == "read" and arguments == {"path": CHECK_PATH}:
            return {"isError": False, "content": [{"type": "text", "text": CHECK_TEXT}]}
        elif name == "read" and arguments in ({"path": f"run:{RUN_ID}/verify.log"}, {"path": f"run:{RUN_ID}/verify#1.log"}):
            return {"isError": False, "content": [{"type": "text", "text": "Saved checks.json\n"}]}
        else:
            return {"isError": True, "content": [{"type": "text", "text": "Unexpected replay call."}]}
        return {"isError": False, "content": [{"type": "text", "text": json.dumps(result, separators=(",", ":"))}]}
    if method == "ping":
        return {}
    raise KeyError(method)


if __name__ == "__main__":
    for line in sys.stdin:
        request = json.loads(line)
        if "id" not in request:
            continue
        response = {"jsonrpc": "2.0", "id": request["id"]}
        try:
            response["result"] = reply(request)
        except KeyError:
            response["error"] = {"code": -32601, "message": "Unknown request"}
        print(json.dumps(response), flush=True)
