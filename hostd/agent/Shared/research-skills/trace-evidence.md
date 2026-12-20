---
name: trace-evidence
description: Trace an existing result or a difference between Runs to its recorded invocation and output.
---

# Trace results through the Run record

Start with the Run ID and Card path. If either is unclear, use `runs / history` to narrow the candidates by conditions or starting version. For a Card invoked several times, find the relevant invocation with `runs / invocations` and read `run:<id>/<card>#<n>`.

Read the record that answers the question. Use recorded structured output for values, `artifact:<id>/<member>` for a saved table or figure, and the relevant stage's log for a failure. Inspect any recorded checks for that same Run. If they disagree with a result, give the observed values and explain which conclusion remains unverified.

Match subject keys, units and conditions before comparing results. To determine whether two complete outputs are identical, compare their schemas, content hashes and, when needed, complete inline bytes as in `rerun-compare`.

To locate a discrepancy, check the versions, inputs and reuse status of both trials. Follow the same subject from upstream to downstream. Identify the last Card where the values agree and the first where they differ. If an intermediate output was not recorded, report that gap.
