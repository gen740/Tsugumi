---
name: trace-evidence
description: Trace an existing result or a difference between Runs to its recorded invocation and output.
---

# Trace results through the Run record

Start from the requested Run IDs. Use `runs / history` to list Runs for a Card. If the clue is a change, use `versions / graph` to find commits and their Runs, then `versions / diff` to check the definition. Several Runs can share a commit. Identify the Runs that match the question and explain the choice.

The observed Card may differ from the edited Card. Use `runs / invocations` for repeated calls and `read` with `run:<id>/<card>#<n>` for the relevant invocation in each Run. Read the output value or the saved table or figure at `artifact:<id>/<member>`. Check the Run and invocation outcomes and any recorded checks. Only a successful whole trial can establish a result.

Match subjects, units and conditions. Cite both records and report the observed values and their difference. If a value is missing, check `summary.outputs_sent`. A sent value whose recording is gone is unknown. State any gaps that limit the comparison.

To locate a discrepancy, check the versions, inputs and reuse status of both trials. Follow the same subject from upstream to downstream. Identify the last Card where the values agree and the first where they differ. If an intermediate output was not recorded, report that gap.
