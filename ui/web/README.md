# Web UI

The browser client keeps document and run state in [src/model](src/model). These TypeScript modules import no views. Each model exposes a subscription and coalesces synchronous changes into one notification.

## Workflow surfaces

[Canvas](src/ui/dom/canvas.ts), [sidebar](src/ui/dom/sidebar.ts) and [timeline](src/ui/dom/timeline.ts) mount directly into an HTML element. Each mount returns a cleanup function. Call it when replacing the session, tab or run. It releases the subscriptions, observers, pointer handlers and scheduled work owned by that surface.

- The canvas uses HTML for Cards, notes and controls, and SVG for routes and marks. The scene owns workflow coordinates. Pan and zoom transform the layers, with individual hit targets and label visibility adjusted for zoom. A scene change invalidates routes. The active Draft keeps its textarea while the scene changes. Card search retains its input during composition. Moving within a hover target repositions its details without redrawing the workbench.
- The sidebar keeps its hierarchy and definition search across run events. It replaces the visible Card list on document or scope changes, and updates selections and status marks in place.
- The timeline indexes entries by Card. Live notifications update a record in place or append a new invocation. A new run gets a new list and index. The live chart coalesces notifications for 50 ms. Historical pages append to the selected view until its owner closes it.
- The React workbench supplies menus, Markdown, editor dialogs, the scripted demo guide and the MCP activity panel. Draft and comment actions prepare a prompt for an external client. The user can copy it or register the request for clients listening through MCP. Pending approvals are read per project even when the panel is closed. [useObserve](src/ui/useObserve.ts) adapts model subscriptions for React. The settings and demo previews use the same Card geometry, status, icon and wire definitions as the live canvas.

Styles live in [canvas.css](src/styles/canvas.css) and [shell.css](src/styles/shell.css). The [import check](scripts/check-boundaries.mjs) enforces the model and rendering boundaries. The [browser test](tests/graphBrowser.mjs) bundles all three surfaces without React and exercises them in Chromium. Run `tests/check-fast.sh` from the repository root to include these checks.
