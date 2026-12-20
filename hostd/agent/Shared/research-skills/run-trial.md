---
name: run-trial
description: Run a workflow, try one Code Card, or inspect saved inputs with a temporary Bash script.
---

# Run a trial

Use the latest `rev` returned by a save or `project_inspect` as `base_rev`. A layout change advances `rev` even when `execution_rev` stays the same. After editing, validate with `tools` (family `project`, action `validate`).

- For a full trial, call `run` with `mode: "workflow"`. Use `"experiment"` to reuse matching recorded outputs while exploring. Omit `card` to follow the root Trigger.
- To execute one Code Card fresh, use `mode: "experiment"`, `card: "group/fit"` and `from_run: "17"`. This creates a Run and stops at that Card unless `propagate` is true. Use `run_status` to follow a Run and `reference:project-files.md` for logs.
- To inspect a previously recorded value, use `read` with `run:17/group/fit#1`. For a calculation on the saved inputs, call `tools` as below. Both single-Card execution and scripting require retained inputs with compatible wiring. Specify `invocation` to select a particular iteration.

```json
{"family":"runs","action":"probe","arguments":{"base_rev":"42","card":"group/fit","run_id":"17","script":"input_json events"}}
```

The Worker provides Bash, coreutils and flatc from the project's locked nixpkgs for any Code Card. Add executables with `pkgs`, e.g. `["python3"]` for `input_json events | python3 -c 'import json,sys; print(json.load(sys.stdin).keys())'`. Only the inputs come from Run 17. `$TSUGUMI_PARAMS` names the current params JSON file.

Each `$TSUGUMI_INPUTS/<port>/` holds `value.bin`, `schema.bfbs` and read-only Artifact links under `artifacts/0`, `artifacts/1`, etc. Line one of `artifact-paths.txt` identifies link 0 by its field path. Print small diagnostics or use `show_png plot.png` (128 KiB maximum). Check the returned failure and truncation flags.

A probe has fresh scratch, no Card grants or secrets, no downstream effects and no Run record. Keep secrets out of tool calls. To establish a result, implement the change in the Card and run the full workflow.
