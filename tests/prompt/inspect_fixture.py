"""Read-only stdio MCP replay for the two project-inspection prompt probes."""
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# Captured from the main model catalog via `tsugumi call ToolCatalogRequest '{}'`.
TOOLS = json.loads((ROOT / "tests/fixtures/agent-tools.json").read_text())
# The one-Card fixture stores its initial value as a Nix literal. project_inspect
# returns the default sections; sections: ["definitions"] the definitions.
SNAPSHOT = json.loads(Path(__file__).with_name("inspect_snapshot.json").read_text())
SUMMARY = json.loads(Path(__file__).with_name("inspect_summary.json").read_text())


PARAM_PATH = "definitions/initial/params.nix"
PARAM_TEXT = "{ value = 43; }\n"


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
        if name == "project_inspect" and arguments == {}:
            result = SUMMARY
        elif name == "project_inspect" and arguments == {"sections": ["definitions"]}:
            snapshot = SNAPSHOT["value"]
            result = {"reply": "ProjectSnapshot", "value": {
                **{key: snapshot[key] for key in ("project_id", "rev", "execution_rev")},
                "definitions": {d["id"]: {"card": json.loads(d["card_json"]), "readme": d.get("readme", "")}
                                for d in snapshot["definitions"]},
            }}
        elif name == "read" and arguments == {"path": PARAM_PATH}:
            # read returns a text file's lines as they are.
            return {"isError": False, "content": [{"type": "text", "text": PARAM_TEXT}]}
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
