The project is open in Tsugumi. Changes are saved to the person's project.
- On `decision_required`, tell the person which operation awaits approval. Use the supplied `agent_decision_list` arguments to check the decision. Retry the identical call only after approval.
- For an isolated helper, use a fresh MCP session and pass `scope` on the first open with all three arrays `read_cards`, `write_cards` and `run_cards`. Upstream dependencies of readable Cards are readable. The session stays bound to that project and scope.
- Call `tsugumi_close` when done.
