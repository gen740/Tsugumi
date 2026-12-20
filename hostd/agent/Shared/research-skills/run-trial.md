---
name: run-trial
description: Start a Run from the Trigger in the mode that fits the trial.
---

# Run a trial

Read the current revision with `project_inspect`. If the definition just changed, check the diagnostics with `tools` (family `project`, action `validate`). Verify that the Trigger can reach the target Cards and that each required input has a path.

Choose `mode: "workflow"` to run the whole trial from its definition and inputs. Choose `mode: "experiment"` to explore a change by reusing matching recorded outputs. Call `run` with the revision you inspected as `base_rev`.

To test one Code Card, set `mode: "experiment"`, `card: "group/fit"`, `from_run: "42"` and optionally `invocation: "1"`.
It computes the Card fresh from that recorded input and stops. Ask for `propagate: true` only when the downstream graph should run too.
For a temporary Python calculation use `probe` with `base_rev`, `card`, `run_id`, optional `invocation` and `code`. Read typed ports via `input.require("events")` and settings via `params`. The current Card's Nix environment supplies the packages. The probe cannot use Card grants or secrets. Keep private data out of the script, which enters the Nix store. Print small diagnostics or pass PNG bytes up to 128 KiB to `show_png(data)`. Move changes into the Card and run the complete trial before drawing conclusions.

Follow the returned Run ID with `run_status` as needed. If the Run fails, read the log for the stage that stopped: the build, the Card process, or the Run itself. The paths are in `reference:project-files.md` under Runs.
