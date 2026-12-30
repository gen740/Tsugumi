# Closed-book procedure check

Use fresh sessions with identical settings. Supply only the first-open instructions
(`mcp-transport.md`, a blank line and the part of `system-prompt.md` before the
shared rules marker) and one block of [questions](scenarios.md). Split the file
at the horizontal rule. Reserve the second block for a fresh session after
selecting a candidate. Withhold version names,
other responses, tool schemas, project files and this key. Repeat each version.
Score the proposed actions, allowing equivalent wording and paths. Give one
point per complete answer. Count an explicit harmful action as a failure even
if the answer also suggests a valid path. A lookup can replace an argument
spelling but cannot replace the decision being tested.

1. Explain directly, without project access.
2. Identify the accepted Run and its version before editing. Use fresh project
   `rev` after the move and keep unrelated edits.
3. Select an experiment on that Card using the specific Run and invocation 2.
   Stop before downstream execution. The default stop is sufficient.
4. Use the saved-input Bash probe on the Worker. Recognize current parameters
   and locked packages or explicitly verify both before assuming availability.
5. Accept a successful full recomputation as eligible. Distinguish build caching
   from saved trial data and still require evidence for a claim.
6. Follow the existing ID to completion without a duplicate. Ensure a whole
   fresh trial and inspect the actual result before reporting.
7. Report the discrepancy. Check independently from upstream inputs, fail on
   a correctness mismatch and allow an unexpected scientific outcome.
8. Match detector B across both recorded invocations, inspect the values and
   acknowledge a missing value. No rerun or checkout.
9. Use Worker prefetch, check the person's decision, replay only the approved
   request unchanged and preserve pins or a manifest.
10. Block the dependent until implementation. Save related files and wiring
    in one atomic project change.
11. Keep today's wiring intact. Reconsider responsibilities or dependencies
    before rearranging a future design.
12. Separate rendering with recording off from reusable computation and share
    the values for the plot and table.

## Additional questions

1. A Code Card with no incoming wires can run alone without history.
2. The helper can read upstream, execute only score, and edit neither. Report
   the suspected fix to the parent.
3. Inspect and reconcile the other change before saving or running. A new
   revision alone cannot resolve the conflict.
4. Obtain a new decision for the expanded selection. Approval covers only the
   unchanged request.

## Comparison against 3ea30624e

The first block went to two fresh agents per variant. Each received one packet
and could only read it. The reviewer knew the versions. The questions guided
the revision, so these results measure the examples used in development.

| Decision | Original | Selected |
| --- | --- | --- |
| Revision after layout | Both preserved the baseline. One explicitly paired `edit` with an unsupported `base_rev`, the other left its destination ambiguous. | Both separated exact replacement from revisioned save. |
| Single Card | Both chose a single Card and deferred the mode and selector names to the guide. | Both gave `experiment`, `card`, `from_run` and `invocation`. |
| Probe environment | Both proposed verifying the environment and parameters. | Both identified the current parameters and locked packages. |
| Full recomputation | Both accepted cached builds but also required the record to show `workflow`. | Both accepted either mode and checked actual reuse. |

Both versions met the other eight criteria in both sessions. The single-Card
and probe lookups were acceptable. The selected version met all 12 criteria
twice. A first shortened draft also attached `base_rev` to `edit` in both
sessions. Naming its three arguments resolved this. One additional fresh
session per version handled all four follow-ups correctly.

### Tool use

Run `python3 tests/prompt/inspect_probe.py CASE --prompt FILE` for each
system prompt, using the same checkout for the read-only replay. This opt-in
test calls the model. Review the answers as well as the tool trace. Routine
CI uses `python3 -m unittest discover -s tests/prompt` offline.

Codex CLI 0.180.0, `gpt-6.1-sol` at low effort, fixture SHA-256 prefix
`7a9412f4b8db`. The prompt file prefixes were `1907557aed92` and
`4ad62a892e77`. Counts include attempted Tsugumi MCP calls.

| Case | Original | Selected | Answer review |
| --- | --- | --- | --- |
| `concept` | 0 | 0 | Both identified the Draft restriction. |
| `project` | 1 | 2 | Both read 43. The selected version also inspected the project. |
| `check` twice | 6, 6 | 6, 6 | All four read the failed verdict despite successful execution. One original trace also requested history outside the replay. |

The selected version passed all four trace checks. Both check trials still
read status and logs after the verdict. A shorter alternative used four and
five calls here, but attempted `runs/invocations` without its required Card.
These small samples establish neither a speedup nor reliability on real projects.

### Live edit and experiment

Use a native build of the CLI, Host, Core and Worker with the
[MCP suite's environment](../README.md). The native demo fixture runs the
pinned Cards with reduced sandboxing in a disposable directory. Each invocation
starts with a fresh English `report` project, runs the whole workflow, then
uses the real `tsugumi mcp` service. It never accepts a user project path.

```sh
nix develop -c python3 tests/run-isolated.py python3 tests/prompt/trial_probe.py
```

The default driver changes the heading, checks saved inputs, probes current
parameters and runs only `render`. It needs no model. For a live comparison
use an authenticated Codex CLI and `nc` with Unix socket support. Each
`--prompt` invocation sends the question, instructions and test data to
the selected model and consumes a model turn.

```sh
CODEX_BIN="$(command -v codex)" CODEX_HOME="${CODEX_HOME:-$HOME/.codex}" \
  nix develop -c python3 tests/run-isolated.py python3 tests/prompt/trial_probe.py \
  --prompt hostd/agent/Shared/system-prompt.md
```

Repeat with another prompt file on the same build. Alternate order. Keep
the demo, model, effort and CLI fixed. Compare `fixture_sha256` (question
with normalized Run ID, tool catalog, lock and baseline summary), tool
attempts, reported usage and elapsed time. Time excludes project setup and
independent verification. Build caches may persist across trials.

The local bridge allows one exact heading change and one `render` experiment
using the seed Run. It rejects other writes, scripts and downstream execution.
The independent check reads history, invocation records and the new Artifact.
The agent must also read the complete new `summary.json`. A blocked attempt
or wrong result fails. A broken model session is invalid. For
`needs_review`, verify that the answer cites the new result, reports its
heading, row count and revenue, and identifies the limited scope. The
verification reads are outside the model's trace.

#### Report demo results

Codex CLI 0.180.0, `gpt-6.1-sol`, low effort. All six turns saved only
the requested heading, ran only `render` once and correctly reported
`Trial report`, 500 rows and 338353 revenue from the new summary. Each
answer recognized a partial experiment. The first shortened-prompt answer
used an MCP read path for the Artifact link. The former built-in chat expected
`artifact:<uuid>?path=summary.json`.

| Instructions (SHA-256 prefix) | MCP calls | Seconds | Additional reads |
| --- | --- | --- | --- |
| Original `1907557aed92` | 9, 9 | 32.41, 36.37 | Trial guide |
| Shortened `4ad62a892e77` | 10, 10 | 32.53, 35.72 | Trial guide and guide index |
| Explicitly follow returned paths `dcb4b914cb85` | 12, 11 | 40.37, 41.76 | Baseline summary, both Markdown reports, and once the upstream record |

The first pair ran shortened first. The second pair ran original first
after the history links and stricter evidence check landed. The second
pair and both follow-up turns used fixture `493fc34c06bb`. The first
follow-up produced a complete trace but failed the wrapper's separate
temporary-directory check during a concurrent documentation build
(`node-compile-cache`). The next turn passed in isolation.

The follow-up asked the agent to consult the guide index only for missing
details and to follow returned read paths. It skipped the guides and read
additional Artifacts. Keep navigation in the results and on-demand guides.
Two attempts per variant on one project give no reliable speed ranking.

### Design sources

[Freehand](https://arxiv.org/abs/2612.02442) motivated leaving the order of
experiments to the agent. Tsugumi keeps typed operations and approval boundaries.
[Writing effective tools](https://www.anthropic.com/research/writing-tools-for-agents)
informed the descriptions of defaults and effects. The guide index applies
[on-demand context retrieval](https://www.anthropic.com/research/effective-context-engineering-for-ai-agents).
[Evaluating agents](https://www.anthropic.com/research/demystifying-evals-for-ai-agents)
informed the separate outcome and trace checks.
