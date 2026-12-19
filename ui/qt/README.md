# Tsugumi Qt

The experimental Qt Quick client follows the SwiftUI desktop interface in [ui/macos](../macos). Use it on macOS or Linux with Qt 6.9 or later. The macOS build uses a transparent AppKit title bar and native menus. Other platforms keep their standard window frame and an in-window menu bar.

## Open a project

Run from the repository root with Nix.

```sh
nix run .#qt
nix run .#qt -- --language ja /path/to/project
```

Home opens a project folder, creates a project through the host or copies a bundled demo into Documents/Tsugumi. Set `TSUGUMI_PROJECTS_DIR` to choose another destination. Qt keeps its own recent folders. Removing an entry leaves the project intact.

Opening a folder reads its definitions and layout locally. It does not start a host or write to the project. Missing layouts get a temporary grid. Notes show plain text. The host owns changes, including **Arrange**. That command saves the new layout.

- Use the sidebar or double-click a nested workflow to enter it. The breadcrumb returns to any parent. Drag a column divider to resize it.
- Use Find in the Edit menu to search by Card name or description. Return selects the first match.
- Drag the background to pan, pinch or scroll to zoom, and double-click the background to fit. The zoom menu also offers 100%.
- Right-click a Card to inspect its details, reference it in chat, add a note, duplicate it from a clean version or request deletion. Right-click the root canvas to add a Draft.
- Use the bottom strip to validate the project, inspect its revision and toggle the log, timeline and terminal. The timeline shows the latest invocation per Card for the selected run.
- Use the View menu to reload a project after an external change.

## Host operations

The Linux package includes the CLI. On macOS the client looks for `tsugumi` on `PATH` and then in `/Applications/Tsugumi.app/Contents/Helpers`. Set `TSUGUMI_CLI` to choose a matching build. Chat, terminal input, Draft creation and note creation require a CLI that accepts JSON on standard input (`--json -` and `call RequestName -`). An older CLI can still browse and run.

The start Card and Workflow menu inspect the project if needed, then run against the inspected revision. Experiment mode may reuse recorded outputs. Stop asks the host to cancel. Closing the window leaves the host in charge of an active run.

Sending a message uses the host Agent and its configured provider. The terminal submits one command at a time to the project's shell. A successful command can save changes to project files. Host access policy applies to all operations.

Qt has a limited settings view and read-only Card details. Full source editing, drag wiring, group editing, artifact browsing, Draft generation, provider configuration and permission decisions remain in the other clients. Native materials, icons, fonts, Markdown and wire routing can render differently.

## Build and check

`nix build .#qt` runs offscreen navigation and interaction checks against the pinned demos and a test CLI. To capture a window without a display, run

```sh
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  nix run .#qt -- --appearance dark --language ja --size 1720x1440 \
  --snapshot /tmp/workflow.png /path/to/project
```

Snapshots skip recent folders. For a standalone build, install CMake 3.22 or later, a C++20 compiler, Qt Quick, Quick Controls, Quick Dialogs, SVG and FlatBuffers with `flatc`. macOS also needs an Objective-C++ compiler and the macOS SDK.

```sh
cmake -S ui/qt -B build/qt
cmake --build build/qt
```

Enable `-DBUILD_TESTING=ON` with Qt Test to build `tsugumi-qt-check`. Its argument is the demos directory containing `ja` and `en`. Set `TSUGUMI_QT_TEST_CLI` only with an isolated host. The live check runs a single trigger and edits a disposable copy of a demo. Chat delivery uses a fixture only.
