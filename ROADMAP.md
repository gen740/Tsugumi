# Tsugumi 1.0 roadmap

Follow a result back to the exact trial that produced it. The [principles](docs/Philosophy.md#principles) guide these decisions. Work down the list and check an item when the behavior has a regression test. Keep the release decision separate from the implementation work.

## Release checks

### G1. Keep Nix inputs explicit

- [x] Use one root Nix search path and lock for every canvas. Check direct imports and nested exports after changing a root pin. Keep a subgraph copy editable without copying its original pins.
- [x] Keep upstream exports visible along the existing paths. Key warm evaluation on the definitions Nix actually accessed and preserve binding changes, including name queries.
- [x] Remove the evaluator's wall clock from build inputs. Verify cold starts, warm reevaluation, explicit timestamp parameters and the selected target system.

See [Nix evaluation](docs/design/Nix.md) and [exports across Cards](docs/Reference.md#nix-inputs-across-cards).

### G2. Keep references and events local to each trial

- [ ] Run a file-producing Card, Collect and a reader in fresh, experiment and fresh modes. The reader must open the current file every time, including when the old Artifact expired.
- [ ] Record each reached Checkpoint exactly once. Exercise skipped branches and repeated arrivals. Make preview and execution agree on reuse.
- [ ] Define when an opaque output containing an Artifact reference is reusable. Keep valid reuse of ordinary typed outputs.

### G3. Distinguish exploration from a complete trial

- [ ] Distinguish deleted, unrecorded and genuinely empty inputs. Reject unavailable saved inputs before accepting a run, including after a wire is removed. Retain the resolved source run and invocation.
- [ ] Apply one whole-trial rule to root, nested, non-propagating and experimental starts. Preserve request mode, actual reuse and outcome as distinct facts.

### G4. Preserve evidence links

- [ ] Ensure old links resolve to the original trial or explicitly report missing evidence after archiving history, restoring a backup or copying a repository with notes. Test repeated runs of one commit and runs of different commits.

### G5. Compare results only with sufficient evidence

- [ ] Round-trip byte-backed enum vectors through the real Agent codec. Exercise `versions/find` with a changed Card and a separate observed Card through external MCP.
- [ ] Require a successful whole trial and successful observation for the baseline. Compare schema identity as well as content. Distinguish a genuinely unsent port from missing evidence and handle equal completion timestamps deterministically.

### G6. Preserve intent at submission

- [ ] Reject invalid CLI booleans before starting. Check that only explicit propagation reaches downstream Cards.
- [ ] Block a queued start after a rejected edit or disconnect. Check the accepted revision, trigger and mode on each Web and macOS start path.

## Compatibility decisions

- [ ] Decide whether the workflow mode default belongs in the project. Keep both fresh and experimental runs directly accessible across menu, shortcut, chat, CLI and MCP.
- [ ] Use the same eligible systems for dependency inspection and Worker selection. Retain the chosen system when settings alone cannot identify it. Align Draft conversion defaults or show the target choice.
- [ ] Specify which project, lock, layout, history, Card and View ABI versions 1.x will read. Retain an upgrade fixture and verify evidence links. Test the pinned kit and unsupported versions.
- [ ] State the public CLI, MCP and Project RPC surface. Test older and newer host/Worker pairs and expose unsupported capabilities before dispatch.

## Simplifications and client follow-ups

- [ ] Filter CLI help by the caller's actual role. Check for external users of the old prepared-Card manifest before retiring it. Preserve Pack's native export and the batch-limit tests.
- [ ] Remove redundant resident-target ranking while only the local Worker supports residency. Retain per-run process reuse and cleanup.
- [ ] Review the provider forwarding layer, duplicate model selection during summaries and the secondary account profile. Keep credential choices and consent explicit.
- [ ] Prevent old Web reconnect replies from overwriting live results. Indicate results from earlier definitions and preserve status across layout edits.
- [ ] Check concurrent binary cache edits and closing during a pending save. Align Qt shortcuts with its selected mode and document its supported scope.

## Release validation

- [ ] Run the [checks](tests/README.md) from a clean checkout. Test a signed candidate on a clean installation and an upgrade with existing history.
- [ ] Run Collatz and a file-producing project locally and remotely. Check a failed save, cancellation, reconnect, retry and reopening the recorded results.
- [ ] Review the support boundary and unresolved findings before following [the release procedure](RELEASING.md).
