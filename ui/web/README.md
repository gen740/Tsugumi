# Web UI

The browser client keeps document and run state in [src/model](src/model). These TypeScript modules import no views. Each model exposes a subscription and coalesces synchronous changes into one notification.

## Workflow surfaces

[Canvas](src/ui/dom/canvas.ts) and [timeline](src/ui/dom/timeline.ts) mount directly into an HTML element. Each mount returns a cleanup function. Call it when replacing the session, tab or run. It releases the subscriptions, observers, pointer handlers and scheduled work owned by that surface.

- The canvas uses HTML for Cards, notes and controls, and SVG for routes and marks. The scene owns workflow coordinates. Pan and zoom transform the layers, with individual hit targets and label visibility adjusted for zoom. A scene change invalidates routes. The active Draft keeps its textarea while the scene changes.
- The timeline indexes entries by Card. Live notifications update a record in place or append a new invocation. A new run gets a new list and index. The live chart coalesces notifications for 50 ms. Historical pages append to the selected view until its owner closes it.
- The React workbench supplies menus, Markdown, editor dialogs, search and assistant overlays. [useObserve](src/ui/useObserve.ts) adapts model subscriptions for React. The settings and demo previews use the same Card geometry, status, icon and wire definitions as the live canvas.

Styles live in [canvas.css](src/styles/canvas.css) and [shell.css](src/styles/shell.css). The [import check](scripts/check-boundaries.mjs) enforces the model and rendering boundaries. The [browser test](tests/graphBrowser.mjs) bundles both surfaces without React and exercises them in Chromium. Run `tests/check-fast.sh` from the repository root to include these checks.
