# Tsugumi Qt

This experimental desktop client uses Qt Quick and C++20. It runs alongside the macOS and Web clients. It can browse saved workflows and control a run. Editing, chat, settings and history remain in the other clients.

## Open a project

From the repository root on Linux or macOS, run

```sh
nix run .#qt
nix run .#qt -- --language ja /path/to/project
```

Use **Open** to select a project folder. Opening it reads the saved project, Card definitions and layout locally. It leaves the files unchanged and does not start a host. Missing layouts get a temporary grid. Notes show plain text. Routing and text rendering can differ from the other clients.

- Search for a Card by name or description and press Return to focus it.
- Double-click a nested workflow to enter it. Use Back to return to its parent.
- Drag the background to pan, scroll to zoom and double-click the background to fit the workflow.
- Reload to pick up saved changes. A reload also clears the connection to the previous revision.

## Run a workflow

Open a writable project, return to its root and choose **Connection**. This calls `tsugumi project inspect` and can start the host. **Run** submits the whole workflow against the inspected revision. The CLI uses the host's existing permissions. The client polls for run and Card status. **Stop** requests cancellation. Closing the window ends observation and leaves the host in charge of the run.

The Linux Nix package includes the CLI. On macOS the client looks for `tsugumi` on `PATH` and then in `/Applications/Tsugumi.app/Contents/Helpers`. Set `TSUGUMI_CLI` to select another executable. Browsing works without the CLI.

## Build and check

`nix build .#qt` builds the application and runs offscreen checks against the pinned demos and a test CLI. For a rendering check without a display, use

```sh
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  nix run .#qt -- --language en --snapshot /tmp/workflow.png /path/to/project
```

For a standalone build, install CMake 3.22 or later, Qt 6.5 or later with Qt Quick, Quick Controls, Quick Dialogs and SVG support, and FlatBuffers with `flatc`. From the repository root, run

```sh
cmake -S ui/qt -B build/qt
cmake --build build/qt
```

Enable `-DBUILD_TESTING=ON` with Qt Test to build `tsugumi-qt-check`. Its argument is the demos directory containing `ja` and `en`. Set `TSUGUMI_QT_TEST_CLI` only to exercise a real CLI with an isolated host. That test creates a temporary project and runs a single trigger.
