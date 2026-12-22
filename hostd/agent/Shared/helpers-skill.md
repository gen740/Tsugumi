---
name: helpers
description: When to delegate work to helper Agents, how to scope it, and what helpers return
---
Use `delegate` when independent tasks benefit from running in parallel or a task benefits from a separate context. Otherwise, do the work yourself.

Tasks in one `delegate` call run in parallel. Each returns its final reply (≤8 KiB). The full trace stays in chat. Give each helper the question, required inputs, limits and expected evidence in its instruction. It does not inherit the conversation.

Card paths are exact permanent paths (`[a-z][a-z0-9_]{0,63}` per segment; containers do not include inner Cards). Empty arrays permit none; omit sets only when unscoped helpers are enabled.

`read_cards` also allows reading upstream wired Cards. `run_cards` must cover the requested plan. A scoped helper can run one assigned Code Card without propagation or use a saved-input Bash probe with both read and run access. See `reference:run-trial.md`. Leave Worker downloads and full verification outside the assigned scope to the parent.

Wire edits require both ends in scope and at least one writable. A helper implements a Draft only if all incident ends are in scope; otherwise it leaves `type: "draft"` and returns the definition/rebindings.

Cards reserved via `project.card_id` belong to the helper. Project-wide settings, layout, and subgraph definitions stay with the parent (`externals/<id>/` for nested projects).

`depth` and `count` (default 0) cap nested helper spawning; the main Agent has no limit.
