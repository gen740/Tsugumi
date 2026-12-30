---
name: helpers
description: Split independent Card work across scoped MCP sessions.
---
Use a separate MCP connection for each helper if your client supports delegation and the person authorizes it. Keep shared wiring, permission decisions and the final whole trial with the coordinator.

On the helper's first `tsugumi_open`, pass the project folder and a `scope` with all three lists. For example:

```json
{"folder":"/work/project","scope":{"read_cards":["events"],"write_cards":["fit"],"run_cards":["fit"]}}
```

Use full Card paths. Give helpers disjoint writes. A helper can read upstream dependencies. Its project and scope stay bound for that connection. Never reconnect without the scope to get around a refusal.

Read the current revision before saving. If another save intervenes, re-read and reconcile it. Test the assigned Card with `run`, `mode: "experiment"`, `card` and `propagate: false`. Report the changed paths, revision, Run ID, evidence and any untested assumptions. Close the project when done.
