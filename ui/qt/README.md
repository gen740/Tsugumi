# Tsugumi Qt

The experimental Qt Quick client follows the SwiftUI desktop interface in [ui/macos](../macos). Use it on macOS or Linux with Qt 6.9 or later. On macOS, the canvas extends under the native window buttons and the system owns the menus. On Linux and Windows, Qt removes the title bar. Drag the free space beside the menus, double-click it to maximize or restore, and resize from an edge or corner. The three controls on the right minimize, maximize or restore, and close the window.

## Open a project

Run from the repository root with Nix.

```sh
nix run .#qt
nix run .#qt -- --language ja /path/to/project
```

Home opens a project folder, creates a project through the host or copies a bundled demo into Documents/Tsugumi. Set `TSUGUMI_PROJECTS_DIR` to choose another destination. Qt keeps its own recent folders. Removing an entry leaves the project intact.

Opening a folder reads its definitions and layout locally. It does not start a host or write to the project. Missing layouts get a temporary grid. Notes show plain text. The host owns changes, including **Arrange**. That command saves the new layout.

- Open the sidebar with the top-left toggle or the project name at the root. It starts closed. Use the sidebar or double-click a nested workflow to enter it. The breadcrumb returns to any parent. Drag the divider to resize the sidebar.
- Use Find in the Edit menu to search by Card name or description. Return selects the first match.
- Drag the background to pan, pinch or scroll to zoom, and double-click the background to fit. The zoom percentage appears briefly. Press 1 to return to 100%.
- Right-click a Card to inspect its details, add a note, duplicate it from a clean version or request deletion. Right-click the canvas or press E to add a Draft in the current workflow.
- Shift-click or Ctrl-click Cards to extend the selection. Use G to group them or dissolve an exact match. Double-click a group frame to change its name, color, member Cards and exposed outputs. Removing the frame keeps its Cards and wires.
- Press Shift+D to preview an implementation request for the selected Drafts. With no Drafts selected it uses all Drafts on this canvas. The canvas button always includes all Drafts on the canvas. **Request Changes** uses the selected Cards with open change requests, or all Cards at this level with open requests if none are selected. Resolved comments and findings are excluded.
- **Copy Request** includes the project folder and full Card paths. Paste it into an external agent configured for [Tsugumi MCP](../../docs/claude-code.md). Preview and copy work locally, even without the CLI. **Notify MCP** separately sends the request type and Card paths to the Host for clients subscribed to the project's events. Check progress in the external agent.
- Click the list icon in the top-right corner or press Ctrl+Alt+J (Command+Option+J on macOS) to see recent MCP tool calls for this project. Closing the list leaves approval prompts active.
- Run with Ctrl+R (Command+R on macOS) or the trigger button. Both follow the selected run mode. The separate command to reuse recorded inputs and outputs always runs in experiment mode.
- A hollow circle marks an idle Code Card and a checkmark marks success. Hover over a Card or select it to see port names and stages. Selecting it also highlights its wires. A stage can open the build or execution log.
- Click the run clock to open the timeline or, after failure, the logs. The timeline shows the latest invocation per Card for the selected run. Click a bar for its log. The panel also opens artifacts for that run and the project terminal.
- Open the sidebar to show Arrange, Validate and the saved revision. Connection and saving status stay visible with the sidebar closed.
- The first explicit connection or MCP notification asks whether to trust this project's Skills if the Host has no decision. Declining still allows opening the project. Change this in Project settings unless a trusted folder already covers the project.
- Use the revision menu or Reload after an external change. When connected, the Host checks the last displayed revision and reports any additional permissions. Select what to approve before retrying. Declining leaves the accepted version unchanged. Without a connection, Reload only refreshes the local view.

## Settings, connections and artifacts

- Open Settings with Ctrl+, (Command+, on macOS). Language takes effect at the next start. Appearance, grid, text and shortcut changes take effect in this window. Select a command's key to record a replacement. Esc cancels recording.
- The Binary Caches and Execution Service panes use the desktop Host, even with no project open. Manage pull caches, register a worker with its public key, verify it or measure its capacity. Changes in these panes apply to the host. The client receives only the configured status for stored credentials.
- When the Host asks for permission, review the operation and targets for this project. Details include the session and call IDs. A reply only applies to the displayed request. Esc declines it. Closing the window sends no decision.
- The project section controls additional versioned paths, Agent exclusions, concurrency, Nix parallelism, log and output limits, end-of-run view recording and cache uploads. The JSON editor addresses the root project.
- Select a Card and press S. Edit its name, summary, definition, README, comments and text sources together. Checkpoint settings include the title, message and sound preset. The source list stages file creation, renaming and removal. Switching files keeps unsaved edits. The editor reads at one revision and saves through a single guarded Host operation. A conflict keeps the unsaved buffer open. A single source document is limited to 1 MiB. Generated input schemas are read-only.
- Drag between an input and an output in either direction. Click a port to use the connection list. Replacing an occupied input requires confirmation. Select a wire and click its midpoint button or use Delete (Backspace on macOS). A Card's context menu also disconnects all its inputs or outputs. Drop on a Draft anywhere to add a dotted wire. Destination ports on a Draft are unnamed and can take multiple wires. The canvas routes around Cards and notes using the host's port-order geometry. Only the individual branches of a junction can be disconnected. Boundary bars describe the enclosing Card and are separate from editable wires.
- Press A to browse artifacts, optionally scoped to the selected Card. Choose a run, search for a file and preview text, static HTML, raster images or a binary prefix. The image loader accepts PNG, JPEG, GIF, TIFF and WebP, and HEIC when supported by the platform. HTML uses a private browser view with JavaScript, external requests and links disabled. Switch to source to inspect the original markup. Offscreen snapshots use a restricted Qt rich text preview. Broken files require a separate Open action. Save a Copy downloads one file. Download All saves all available runs of the selected Card to a ZIP under `run ID/artifact ID/`. It skips broken artifacts and reports the count. Both exports stream to a temporary file on the destination volume. Closing the browser cancels the transfer.

## Host operations

The Nix packages for Linux and macOS select the matching CLI. Set `TSUGUMI_CLI` to override it. Standalone builds look on `PATH` and then in the installed Mac app. Browsing a workflow works without a CLI. Runs, history and other tool calls pass JSON on standard input to [`tsugumi tool`](../../docs/claude-code.md#from-a-shell). The private `tsugumi desktop` adapter handles project opening, desktop edits, MCP notifications, approvals, settings and artifact previews. It uses the local user's Host connection for desktop saves and opens a Project connection for reads. The adapter accepts JSON over standard input and streams artifact bytes over standard output.

The start Card and Workflow menu inspect the project if needed, then run against the inspected revision. Experiment mode may reuse recorded outputs. Stop asks the host to cancel. Closing the window leaves the host in charge of an active run.

The terminal submits one command at a time to the project's shell. A successful command can save changes to project files. Host access policy applies to all operations.

CI builds the Windows UI with MSYS2 UCRT64 and runs the offscreen interaction checks against the pinned demos and a CLI fixture. A native Windows host distribution is still pending. Native materials, icons, fonts and Markdown can render differently. Card measurements can also affect wire routes.

## Build and check

`nix build .#qt` runs offscreen navigation and interaction checks against the pinned demos and a test CLI. To capture a window without a display, run

```sh
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  nix run .#qt -- --appearance dark --language ja --size 1720x1440 \
  --snapshot /tmp/workflow.png /path/to/project
```

Snapshots skip recent folders and never connect to the Host. For a standalone build, install CMake 3.22 or later, a C++20 compiler, Qt Quick, Quick Controls, Quick Dialogs, SVG, Qt Image Formats, libarchive and FlatBuffers with `flatc`. HTML previews use these platform dependencies.

- macOS uses WebKit from the macOS SDK and an Objective-C++ compiler.
- Linux uses Qt WebEngine Quick.
- Windows uses the WebView2 SDK and Runtime. With MSYS2 UCRT64 install `mingw-w64-ucrt-x86_64-webview2-loader`. Keep `WebView2Loader.dll` next to the executable or in the Qt binaries directory.

```sh
cmake -S ui/qt -B build/qt
cmake --build build/qt
```

Enable `-DBUILD_TESTING=ON` with Qt Test to build `tsugumi-qt-check`. Its argument is the demos directory containing `ja` and `en`. The CLI fixture covers Draft and comment prompts, explicit MCP notifications, tool activity, decision replies and cache credential writes. Set `TSUGUMI_QT_TEST_CLI` only with an [isolated host](../../tests/README.md). The live check runs a single trigger, reads the tool activity and edits a disposable copy of a demo. It declines project trust, registers a nested Draft request and exercises permission review on external changes in that copy. For a live artifact and log check set `TSUGUMI_QT_TEST_REPORT` to an isolated copy of the report demo that has already run successfully. Set `TSUGUMI_QT_TEST_JA=1` for the Japanese controls or `TSUGUMI_QT_TEST_IMAGES` to an existing folder to capture screenshots.

Run `tsugumi-qt-report-check [output.png]` with a display to check the platform HTML renderer. The offscreen suite also compiles the platform QML component. The display test checks a large document with a CSS grid and a script that would replace the page if executed.
