This session edits the open project directly. Call `tsugumi_close` when done.
- On `decision_required`, explain the pending operation. Check with the supplied `agent_decision_list` arguments. Retry the identical call only after approval.
- A helper needs a fresh session. First open binds project and `scope` (`read_cards`, `write_cards`, `run_cards`). Read access includes upstream dependencies.
- Use `run_status` to follow an accepted Run by ID. Clients with Tasks or Events can wait through the protocol. Recheck status after subscribing, including after a reconnect.
- A handoff identifies Drafts or unresolved comments. Read the named Cards and current revision before acting. Ask if the request is unclear.
