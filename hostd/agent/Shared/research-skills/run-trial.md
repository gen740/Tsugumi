---
name: run-trial
description: Run a workflow, try one Code Card, or inspect saved inputs with a temporary Bash script.
---

# Run a trial

Use `read` at `run:<uuid>/group/fit#1` for an existing value. To change a trial, identify the original Run and its version first. Use `project/validate` to check edits and `runs/plan` to preview downstream work when useful. Call `tools` with just the family for schemas.

For `run` and `runs/probe`, take `base_rev` from the latest save or `project_inspect` (`rev`, including layout changes). On conflict, inspect the changes before retrying.

## Execute a Card or workflow

To test one Code Card, call `run` with compatible saved inputs. Replace the IDs and revision with those from this project.

```json
{"base_rev":"42","mode":"experiment","card":"group/fit","from_run":"b8f65325-3c3c-4415-bd77-0bea910f4b27","invocation":"2"}
```

The Card runs fresh and stops unless `propagate` is true. With no incoming wires, omit both input selectors. Otherwise the defaults are the latest Run for this Card and its last completed invocation. For a specific subject, find the matching invocation with `runs/invocations` before choosing it.

If input availability is uncertain, preview that start without executing it.

```json
{"family":"runs","action":"plan","arguments":{"at_rev":"42","card":"group/fit","from_run":"b8f65325-3c3c-4415-bd77-0bea910f4b27","invocation":"2","propagate":false}}
```

`input_run` and `input_invocation` identify the checked inputs. `start_without_inputs` means this Card starts fresh. A plan reserves nothing. Check diagnostics separately.

If recorded inputs are missing, report the gap. For future iterations, `"recordIO": "on"` on the target Card keeps its inputs and outputs. This takes effect on the next execution. Keep retention and any upstream rerun within the requested scope.

Omit `card` and its selectors to follow the root Trigger. Use `workflow` to recompute every reached step or `experiment` to allow matching recorded outputs. When `still_running`, follow the returned `continue` call to `run_status` with the same full Run UUID. See `reference:project-files.md` for logs and `reference:trace-evidence.md` for interpreting results.

## Inspect retained inputs without a Run

Call `tools` with the recorded invocation to inspect. A probe always needs retained inputs compatible with the current wiring.

```json
{"family":"runs","action":"probe","arguments":{"base_rev":"42","card":"group/fit","run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","invocation":"2","script":"input_json events | jq 'keys'","pkgs":["jq"]}}
```

The Worker provides Bash, coreutils and flatc from the project's locked nixpkgs for any Code Card. Add executables with `pkgs`. Only the inputs come from the selected Run. `$TSUGUMI_PARAMS` names the current params JSON file. `parameter_changes` compares saved and current JSON literals. An empty list means they match. An absent list means the comparison is unavailable. For a large Artifact, process the linked file on the Worker and return a small summary.

Each `$TSUGUMI_INPUTS/<port>/` holds `value.bin`, `schema.bfbs` and read-only Artifact links under `artifacts/0`, `artifacts/1`, etc. Line one of `artifact-paths.txt` identifies link 0 by its field path. Print small diagnostics or use `show_png plot.png` (128 KiB maximum). Check the returned failure and truncation flags.

A probe has fresh scratch, no Card grants or secrets, no downstream effects and no Run record. Keep secrets out of tool calls. To establish a result, implement the change in the Card and run the full workflow.
