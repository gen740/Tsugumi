---
name: helpers
description: When and how to delegate work to helper Agents: scope, cost, and return format
---
Prefer doing the work yourself; use `delegate` only when parallel work or an isolated context pays off (each helper rereads what it needs, so splitting small Drafts often costs ~2x tokens with little speedup).

- Tasks in one `delegate` call run in parallel and return each helper's final reply (≤8 KiB; full trace stays in the chat). A helper sees only its `instruction` and scoped Cards.
- Card paths are exact permanent paths (`[a-z][a-z0-9_]{0,63}` per segment; containers do not include inner Cards). Empty arrays permit none; omit sets only when unscoped helpers are enabled.
- `read_cards` also allows reading upstream wired Cards; `run_cards` must cover the full run plan.
- Wire edits require both ends in scope and at least one writable. A helper implements a Draft only if all incident ends are in scope; otherwise it leaves `type: "draft"` and returns the definition/rebindings.
- Cards reserved via `project.card_id` belong to the helper. Project-wide settings, layout, and subgraph definitions stay with the parent (`externals/<id>/` for nested projects).
- `depth` and `count` (default 0) cap nested helper spawning; the main Agent has no limit.
