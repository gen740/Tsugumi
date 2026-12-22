---
name: continue-trials
description: Repeat, revise or branch from an earlier trial in the same project.
---

# Continue from an earlier trial

Read the requested Run. If its ID is missing, use `runs / history` to list Runs for the Card and inspect the relevant records as in `trace-evidence`. Identify the baseline Run ID, its starting commit and what should change. If the latest version differs from the previously accepted version and either could fit the request, explain the difference and ask which to use.

For an independent repeat, check the current definition and inputs against the baseline. If they match, start a Workflow run from that definition. Several Runs may share a commit. When randomness matters, distinguish repeating the same seed from taking another sample with a different seed.

To revise the current definition, edit the affected Cards in the same project. Save the changes and start the next Run so both trials remain in the history.

To try an alternative based on an older version, use the baseline commit with `versions / checkout` and inspect the returned definition before editing. Changing and running a version before the tip creates a branch in the version history. Reading historical values alone requires no checkout.

Identify the version to use, the conditions to change and the inputs to keep. Use the mode selection in `run-trial` when starting the trial.
