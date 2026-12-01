---
name: helpers
description: When and how to delegate work to helper Agents: scope, cost, and return format
---
Prefer doing the work yourself. Delegate via `delegate` only when a sub-task genuinely benefits from parallel execution or an isolated context.

## How helpers work
- Each task in a `delegate` call starts a helper Agent in parallel; the call returns when all finish, with each helper's final reply (at most 8 KiB; full trace stays in the conversation).
- A helper sees only its `instruction` and the Cards in its scope—not this conversation or a project snapshot.
- Token cost counts toward this conversation. Because each helper rereads the project and references it needs, splitting small Drafts across multiple helpers often costs roughly double the tokens with little speedup.

## Call shape and scope rules
```json
{"tasks": [{"name": "<short>", "instruction": "<task and context>", "read_cards": ["<id or outer/id>"], "write_cards": ["<id or outer/id>"], "run_cards": ["<id or outer/id>"]}]}
```
- Card paths are exact permanent paths (`[a-z][a-z0-9_]{0,63}` per segment); a container does not include its inner Cards. Empty arrays permit none; omit sets only when the user enabled unscoped helpers.
- `read_cards` covers inspection, files, records, and logs, plus Cards wired upstream of any Card in scope (read-only).
- `run_cards` must cover the entire run plan.
- Wire edits require both ends readable/writable and at least one end writable. A helper implements a Draft only when all incident endpoints are in scope; otherwise it leaves `type: "draft"` and returns the definition and rebindings.
- Cards reserved by a helper via `project.card_id` belong to its scope. Project-wide settings, layout, and subgraph definitions stay with the parent; nested projects live at `externals/<id>/`.
- `depth` and `count` (both default 0) limit how many nested helpers a helper may spawn, each with a smaller depth and a subset of its Card sets. The main Agent has no limit.
