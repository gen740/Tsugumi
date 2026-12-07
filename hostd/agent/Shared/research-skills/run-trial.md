---
name: run-trial
description: Start a Run from the Trigger in the mode that fits the trial.
---

# Run a trial

Read the current revision with `project_inspect`. If the definition just changed, check the diagnostics with `tools` (family `project`, action `validate`). Verify that the Trigger can reach the target Cards and that each required input has a path.

Choose `mode: "workflow"` to run the whole trial from its definition and inputs. Choose `mode: "experiment"` to explore a change by reusing matching recorded outputs. Call `run` with the revision you inspected as `base_rev`.

Follow the returned Run ID with `run_status` as needed. If the Run fails, read the log for the stage that stopped: the build, the Card process, or the Run itself. The paths are in `reference:project-files.md` under Runs.
