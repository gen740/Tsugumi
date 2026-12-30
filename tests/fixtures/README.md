# Shared fixtures

Update fixtures only when the expected public behaviour changes. The suite commands are in [Repository tests](../README.md).

- `layout-scenes.json` holds a small set of distinct layout constraints; tests check geometry and scope without coordinate goldens.
- `wire-routes.json`: after changing routing, regenerate with `WIRE_ROUTES_WRITE=1 npm --prefix ui/web test`.
- `port-grid-contract.json` is shared by native and Web UI tests; update both consumers when changing its contract.


- `service-contract.json` contains flatc wire goldens for Host reference demos/version notes, MCP handoffs and approvals and shared replies. C++, Swift and TypeScript read the same vectors; the Agent request list also checks the BFBS-derived Agent schema. Regenerate with `python3 tests/tools/generate_service_vectors.py` and review the wire changes.
