---
name: run-trial
description: Run a workflow, try one Code Card, or inspect saved inputs with a temporary Bash script.
---

# Run a trial

Use the latest `rev` returned by a save or `project_inspect` as `base_rev`. A layout change advances `rev` even when `execution_rev` stays the same. After editing, validate with `tools` (family `project`, action `validate`).

- For a full trial, call `run` with `mode: "workflow"`. Use `"experiment"` to reuse matching recorded outputs while exploring. Omit `card` to follow the root Trigger.
- To execute one Code Card fresh, use `mode: "experiment"` and `card: "group/fit"`. With no incoming wires it needs no history. Otherwise supply compatible saved inputs with `from_run: "<run UUID>"` (default latest) and optionally `invocation` (default last). The Run stops there unless `propagate` is true. Use `run_status` to follow it and `reference:project-files.md` for logs.
- To inspect a recorded value, use `read` with `run:<run UUID>/group/fit#1`. To run a script on retained inputs, call `tools` as below. A probe always needs a recording compatible with the current wiring.

```json
{"family":"runs","action":"probe","arguments":{"base_rev":"42","card":"group/fit","run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","script":"input_json events"}}
```

The Worker provides Bash, coreutils and flatc from the project's locked nixpkgs for any Code Card. Add executables with `pkgs`, e.g. `["python3"]` for `input_json events | python3 -c 'import json,sys; print(json.load(sys.stdin).keys())'`. Only the inputs come from the selected Run. `$TSUGUMI_PARAMS` names the current params JSON file.

Each `$TSUGUMI_INPUTS/<port>/` holds `value.bin`, `schema.bfbs` and read-only Artifact links under `artifacts/0`, `artifacts/1`, etc. Line one of `artifact-paths.txt` identifies link 0 by its field path. Print small diagnostics or use `show_png plot.png` (128 KiB maximum). Check the returned failure and truncation flags.

A probe has fresh scratch, no Card grants or secrets, no downstream effects and no Run record. Keep secrets out of tool calls. To establish a result, implement the change in the Card and run the full workflow.
