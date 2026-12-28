# Tsugumi 1.0 roadmap

Follow a result back to the exact trial that produced it. The [principles](docs/Philosophy.md#principles) guide these decisions. Work down the list and check an item when the behavior has a regression test. Keep the release decision separate from the implementation work.

## Release checks

### G1. Keep Nix inputs explicit

- [x] Use one root Nix search path and lock for every canvas. Check direct imports and nested exports after changing a root pin. Keep a subgraph copy editable without copying its original pins.
- [x] Keep upstream exports visible along the existing paths. Key warm evaluation on the definitions Nix actually accessed and preserve binding changes, including name queries.
- [x] Remove the evaluator's wall clock from build inputs. Verify cold starts, warm reevaluation, explicit timestamp parameters and the selected target system.

See [Nix evaluation](docs/design/Nix.md) and [exports across Cards](docs/Reference.md#nix-inputs-across-cards).

### G2. Keep references and events local to each trial

- [x] Run a file-producing Card, Merge, Checkpoint, Collect and a reader in fresh, experiment and fresh modes. The reader opens the current file whether the previous Artifact was retained or expired.
- [x] Record and announce each Checkpoint arrival once, including repeated arrivals from reused results. Skip unreached branches. Make preview and execution agree on reuse.
- [x] Define the [Artifact reference checks](docs/design/CardABI.md#artifact-references-in-experiment-mode). Compare a typed reference with the same value inside a `[ubyte]` field after the old Artifact expires. Keep valid reuse of ordinary typed outputs.

### G3. Distinguish exploration from a complete trial

- [x] Start a selected Code Card fresh without reading history when it has no incoming wires. Otherwise require matching saved inputs before accepting the replay and retain the resolved source run and invocation.
- [x] Count a propagating root Trigger run as whole when it used no saved inputs or recorded outputs, including in Experiment Mode. Keep mode, actual reuse and outcome separate.

### G4. Preserve evidence links

- [x] Ensure old links resolve to the original trial or explicitly report missing evidence after archiving history, restoring a backup or copying a repository with notes. Test repeated runs of one commit and runs of different commits.

### G5. Read recorded results for comparison

- [x] Expose version history, definition diffs and individual invocation records over MCP. Leave the choice of Runs and interpretation of values to the person or Agent. Test repeated Runs, identical bytes under different schemas and a sent output whose recording was deleted.
- [x] Decode byte-backed change kinds as enum names in the Agent codec while preserving raw byte buffers.

### G6. Preserve intent at submission

- [x] Use `tsugumi tool` with the published Agent catalog and JSON input. Reject invalid booleans before starting. Verify in CLI and MCP that only `propagate: true` runs downstream Cards on a Card start.
- [x] Block a queued start after a rejected edit or disconnect. Check the accepted revision, trigger and mode on each Web and macOS start path.

## Compatibility decisions

- [ ] Decide whether the workflow mode default belongs in the project. Keep both fresh and experimental runs directly accessible across menu, shortcut, chat, CLI and MCP.
- [x] Use the same eligible systems for dependency inspection and Worker selection.
- [ ] Retain the chosen system when settings alone cannot identify it. Align Draft conversion defaults or show the target choice.
- [ ] Specify which project, lock, layout, history, Card and View ABI versions 1.x will read. Retain an upgrade fixture and verify evidence links. Test the pinned kit and unsupported versions.
- [ ] State the public CLI, MCP and Project RPC surface. Test older and newer host/Worker pairs and expose unsupported capabilities before dispatch.

## Simplifications and client follow-ups

- [x] Limit CLI tool discovery and dispatch to the tools published for the external Agent. Keep user administration commands separate.
- [ ] Check for external users of the old prepared-Card manifest before retiring it. Preserve Pack's native export and the batch-limit tests.
- [x] Remove redundant resident-target ranking while only the local Worker supports residency. Retain per-run process reuse and cleanup.
- [x] Remove the provider forwarding layer and let the Host own provider configuration.
- [ ] Review duplicate model selection during summaries and the secondary account profile. Keep credential choices and consent explicit.
- [ ] Prevent old Web reconnect replies from overwriting live results. Indicate results from earlier definitions and preserve status across layout edits.
- [x] Apply the selected run mode to the Qt run shortcut and document its behavior.
- [ ] Check concurrent binary cache edits and closing during a pending save.

## Release validation

- [ ] Run the [checks](tests/README.md) from a clean checkout. Test a signed candidate on a clean installation and an upgrade with existing history.
- [ ] Run Collatz and a file-producing project locally and remotely. Check a failed save, cancellation, reconnect, retry and reopening the recorded results.
- [ ] Review the support boundary and unresolved findings before following [the release procedure](RELEASING.md).
