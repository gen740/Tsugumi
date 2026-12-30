---
name: trace-evidence
description: Trace an existing result or a difference between Runs to its recorded invocation and output.
---

# Trace results through the Run record

Start from the requested Run IDs. Use `runs / history` to list Runs for a Card. If the clue is a change, use `versions / graph` to find commits and their Runs, then `versions / diff` to check the definition. Several Runs can share a commit. Identify the Runs that match the question and explain the choice.

The observed Card may differ from the edited Card. Pass a finished Card's `read_path` to `read`. For repeated calls use `runs/invocations` and select `run:<id>/<card>#<n>`. Read the output value or follow the record's `artifacts[].read_paths` to the saved table or figure. Check both outcomes and any recorded checks.

Quote the exact Run ID and tool read paths so another client can inspect the evidence.

A result requires a successful whole trial from the root Trigger. `partial_run` indicates that Experiment Mode was requested. `uses_partial_result` indicates actual reuse of saved inputs or outputs, making the trial exploratory. An experiment that recomputed everything qualifies even with cached builds. A successful checker can still contain a discrepancy in its report.

Match subjects, units and conditions. Cite both records and report the observed values and their difference. If a value is missing, check `summary.outputs_sent`. A sent value whose recording is gone is unknown. State any gaps that limit the comparison.

To locate a discrepancy, check the versions, inputs and reuse status of both trials. Follow the same subject from upstream to downstream. Identify the last Card where the values agree and the first where they differ. If an intermediate output was not recorded, report that gap.
