# Shared fixtures

Update fixtures only when the expected public behaviour changes. The suite commands are in [Repository tests](../README.md).

- `model_fixture.py` supplies a deterministic model endpoint for Agent RPC tests; keep its responses aligned with the scenario being tested.
- `delegateSchema` in `agent-contract.json` records the structure of `hostd/agent/Shared/tool-schemas/delegate.json` without description text; `tests/static/test_agent_contract.py` checks it.
- `layout-scenes.json` holds a small set of distinct layout constraints; tests check geometry and scope without coordinate goldens.
- `wire-routes.json`: after changing routing, regenerate with `WIRE_ROUTES_WRITE=1 npm --prefix ui/web test`.
- `port-grid-contract.json` is shared by native and Web UI tests; update both consumers when changing its contract.


- `service-contract.json` contains flatc wire goldens for Host reference demos/version notes, Agent summaries/access and shared replies. C++, Swift and TypeScript read the same vectors; the Agent request list also checks the BFBS-derived external MCP catalog. Regenerate with `python3 tests/tools/generate_service_vectors.py` and review the wire changes.
