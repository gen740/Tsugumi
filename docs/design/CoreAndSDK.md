# The core and the language SDKs

The Card ABI that connects the two is in [Card ABI](CardABI.md), and what a Card sees when it runs is in [The sandbox contract](SandboxContract.md).

## Terms

| Term | Meaning |
| --- | --- |
| **Card ABI** | The contract between the core and a language SDK: `tsugumi_main` plus `card.fbs` ([Card ABI](CardABI.md)) |
| **_language_ SDK** (C++ SDK, Python SDK, …) | The swappable part for one language: the Nix builder that produces `lib/main.so`, the code generation for the typed entry and `tsugumi_main`, the runtime library (`send`, `cancelled()`, `remaining_ms()`, and an embedded interpreter where one is needed), its views and its documentation |
| **tsugumi-kit** | The separate repository ([gen740/tsugumi-kit](https://github.com/gen740/tsugumi-kit)) that holds the default language SDKs and the example templates |
| **View** | A display surface that a Card declares: a name, a type (`html` or `dawn`) and one file ([Views](#views)) |

"SDK" always names one language's part. It never names tsugumi-kit as a whole or the worker, which belongs to the core.

## The core knows no language

- The core is `tsugumid`, `workerd`, `hostd`, `protocol` and the UIs. None of them knows a programming language.
- A language SDK is a swappable part, chosen per Card. Users can write their own.
- tsugumi-kit provides ten language SDKs. A Project declares and locks the kit source like any other Nix dependency. The Card selects its language entry point in `default.nix`.
- The contract between the core and a language SDK is the common [Card ABI](CardABI.md).
- The worker comes from the core, including the build of a worker for a foreign system or a remote host. The worker and SDK must agree on the Card ABI (currently 0).
- The Card's process gets no implicit `/bin/sh` and no implicit `PATH`. A Card declares the programs it runs to its language SDK's builder (for example `tools = [ pkgs.coreutils ];`), the builder installs them in the Card package's `bin` folder, and the worker sets `PATH` to that folder alone ([The sandbox contract](SandboxContract.md#the-worker-builds-what-the-card-sees)).

## The builder interface

The core calls a Card's `default.nix` with `{ params, inputs }`. The Card imports nixpkgs and its SDK from the [project's locked Nix search path](Nix.md#project-nix-search-path).

- `params` is the evaluated literal attrset from [params.nix](../CardGuide.md#parameters), or `{ }` when the Card has no params.nix. The SDK embeds it at build time.
- `inputs` contains Nix exports from upstream Cards. See [Nix inputs across Cards](../Reference.md#nix-inputs-across-cards) for propagation through built-in Cards and project boundaries.

Import a language builder from `<tsugumi-kit/sdk/cpp>` or another SDK entry point with `{ inherit pkgs; }`. Pass evaluated `params`, the generated `_inputs.fbs` as the builder's `inputs`, and the authored `_outputs.fbs` as `outputs`. Run and API builders share code generation. See the [temperature example](../CardGuide.md#the-files) and the [kit builder contract](https://github.com/gen740/tsugumi-kit/blob/main/docs/sdk-contract.md).

### The generated API (`share/tsugumi/api/`)

The Card's top-level `api` attribute is a code-generation derivation. Its output contains the generated API and a `README.md` listing the types under `share/tsugumi/api/`. The run and API builders share code generation. Normal Card builds leave `api` unevaluated.

### Evaluating a Card expression

The [generic evaluation tool](Nix.md#evaluating-a-card-expression) runs a Nix expression in the saved Card's directory on the local system. It can return a JSON value or build one derivation and return its regular output files. **Build SDK** in the Mac and Web Card editors builds `(import ./. { inherit params inputs; }).api` with that tool and shows `share/tsugumi/api/` read-only.

In the Tsugumi guest, the shared Nix daemon requires the sandbox, disables sandbox fallback and runs builds locally. The guest supervisor tells each project service to rely on those daemon settings. Only root is a trusted Nix client in the guest. On other hosts, explicit builds through a Nix daemon require a trusted client so the daemon accepts the sandbox and local-build settings.

## What the core evaluates

The result of a Card's `default.nix` may define only these attributes:

- `run`: a derivation containing `lib/main.so`, or a list of `{ label; run; }`;
- `views`: the Card's [views](#views);
- `exports`: values that downstream Cards may read.
- `api`: the optional code-generation derivation.
- `probe`: an optional derivation that scores eligible workers. See [worker selection](RemoteWorker.md#worker-selection).

A language SDK's Nix builder only returns the derivation. There is no manifest. The build plan holds the run derivations, the ordered view list and, for remote or foreign execution, the core's worker.

## What the core needs from a language SDK

There is no language SDK metadata. The interface between the core and a language SDK is only:

1. **A Nix builder** that produces `lib/main.so` from the sources and the Card contract. The separate API builder publishes `share/tsugumi/api/`.
2. **[Card ABI](CardABI.md).**

What a language SDK might otherwise have described lives elsewhere:

- Highlighting by file extension is UI presentation.
- hostd formats JSON and Nix, chosen by file extension. For other languages, use the source language’s tools.
- `InputTypes` describes the connected ports. The generated API files (for example `card.hh`) show the SDK's interface. See [Host presentation services](HostPresentation.md).
- Nothing records a Card's language. Only tsugumi-pack's fast export, which loads every Card library into one process, reads what a run package declares about its runtimes in `share/tsugumi/runtime.json`: shared runtimes, and libraries that embed a runtime a process can hold only once ([pack](../../pack/README.md#execution-modes), [runtime metadata](https://github.com/gen740/tsugumi-kit/blob/main/docs/sdk-contract.md#runtime-metadata)).

### Port schemas

The core generates one `_inputs.fbs` per Code Card. The schema describes the connected ports and contains namespaced copies of their upstream types. Cards with no connected inputs get an empty `Inputs` table. The generated `tsugumi_schema` attributes let the SDK select a candidate by the ID in the port envelope. The file is versioned and refreshed when wiring or upstream schemas change.

Merge forwards each envelope unchanged. A Merge-fed port with one distinct schema has that type. With several distinct schemas, its generated input schema declares a union. The UI displays the candidate type names as `A | B`. Collect feeds a fixed `Collected` table with opaque members.

## Templates

- Templates are independent of the language SDKs, and of the core and the UI.
- There are template stores at two levels:
  - the host, under Tsugumi's support folder;
  - the project: `templates/` in the project, versioned with it.
- When names collide, both are listed, each labelled with its store. Neither shadows the other.
- A template is a folder of Card definition folders. It may hold several Cards or a partial graph, plus an optional `layout.bin` fragment. Card IDs are remapped when it is copied.
- Users can add templates from a folder, or import them from a public HTTPS Git repository with a ref and a subdirectory.
- Hostd manages the catalog and imports templates from Git. It saves a copied template through the project document service.
- The Agent or the user chooses a template. The core never chooses: there is no automatic selection and there are no per-language defaults.
- The Agent may list, copy, add and import templates (into a store it can reach). It has no tool that deletes one.
- Scaffolding a new Card is the Agent's job.
- The "New Card" menu offers Draft, Trigger, Merge and Collect, and "From Template…" with Project and Host sections and nothing preselected. [Reuse Cards from a template](../Usage.md#reuse-cards-from-a-template)
- No templates ship in the core. Example templates live in tsugumi-kit.

## Views

A Card declares its `views` next to `run`, `api` and `exports`:

```nix
{ params, inputs }:
let
  pkgs = import <nixpkgs> { };
  sdk = import <tsugumi-kit/sdk/cpp> { inherit pkgs; };
  common = {
    inherit params;
    inputs = ./_inputs.fbs;
    outputs = ./_outputs.fbs;
  };
in
{
  run = sdk.cppCard (common // { src = ./src; });
  api = sdk.cppApi common;
  views = sdk.views ++ [
    { name = "notes"; type = "html"; blob = ./notes.html; }
  ];
}
```

- Each entry is `{ name; type; blob; }`. `type` is `html` or `dawn`. `blob` is one file in the Nix store: a self-contained HTML file for `html`, a Wasm binary for `dawn`.
- Include SDK-provided views explicitly with `sdk.views`. LineChart and Points are HTML views in the SDK. Custom HTML can include its own JS and Wasm.
- Cards open a view by name. Repeated opens within a run reuse its window according to the [session identity and lifetime rules](CardABI.md#display-messages).
- A Card that receives a session from a port can send to that window and register its own route to receive responses.
- A WINDOW the Card opened with `TSUGUMI_VIEW_UNDECORATED` has no title bar or frame. It keeps the UI's position and size rules and stays resizable at its edges (on the Mac a full-size-content window with its title bar hidden, on the Web transparent edge handles). The view says where a pointer down moves the window (its drag regions), and the close key still works: ⌘W on the Mac minimizes it as the close button does, and on the Web Esc minimizes it (unless the pointer is locked) as does the minimize button shown in its corner on hover. A detached panel keeps its title bar. `TSUGUMI_VIEW_PLACE` puts the window at the place given in `view_open` ([Card ABI](CardABI.md#display-messages)).
- PANEL opens on the project window's canvas on macOS: on the canvas that shows its Card, beside the Card in free space, joined to it by a faint dashed line. The panel is one surface with a thin title line: dragging the title moves it, a double click shows it in a separate window, and that window's close button brings it back as a panel. It has no close button of its own; the Card's menu folds it away and unfolds it (a folded view stays open and keeps receiving messages). On the Web it is docked over the canvas. WINDOW opens a separate window on macOS and a movable, resizable window inside the page on the Web; both accept an optional initial content size. On macOS its close button minimizes it (leaving full screen first); the Web window has a minimize button and no close button. FULLSCREEN opens a native fullscreen window on macOS; on the Web its in-page window fills the browser page, and its **Enter fullscreen** button enters the browser's full screen. Web views never open browser popups: every view window stays in the same page, shares its connection, and can be detached from or docked back to the panel, minimized to the strip at the bottom left and restored. A minimized view keeps receiving messages, sound and input; only drawing pauses. A packed app presents PANEL in its main window and requires macOS 26 or later.
- Cards send to a window by session. Views send to live Card processes registered on that window by project-root Card path or `"*"`. The relay uses [ABI backpressure](CardABI.md#display-messages). A window keeps its last frame after its routes go away, until its run ends. A session ends when a Card holding its UUID calls `view_close(session)` or when its run ends ([lifetime](CardABI.md#display-messages)). At run end each presenting UI replaces the view with a PNG of its last screen in the same place (panel beside the Card, window or minimized strip) and closes the HTML or Wasm view; the first picture the core receives is kept with the run when the Card records views. A Card's own `view_close` leaves no picture. Mac captures HTML views with WebKit's snapshot and Dawn views from the presented texture; the Web UI captures Dawn views from their canvas and cannot capture HTML views, which then show a picture only when another UI recorded one. No UI action ends a session or stops its messages; a view that wants a close button sends a message to its Card. `view_close(session)` works between calls, and repeated closes succeed without another event. Closing gives every live route a close event and drops later sends.
- Several UI connections on one project (Mac app windows, Web tabs) are one UI. Each presents a session from its first `view_open` after it opened the project and gets the messages from then on; earlier messages are not replayed.
- View traffic is live; only the run-end picture is recorded. Use output ports and artifacts for results that people will inspect later. [Run history](../RunHistory.md)
- Opening a project shows the pictures of its last finished run in their places, and choosing a run in a Card's Run History shows that run's. Panels appear beside their Cards; windows appear minimized.

### Passing a window between Cards

A title Card can open a view and pass its session in a port alongside the
initial state. The play Card registers on that session with `route_register`.
The view can direct input to it by its project-root path, such as
`screens/play`. Passing the same session to a shop Card lets it register
and render into the same window. If a Card closes the window
during the handoff, route registration reports `TSUGUMI_VIEW_WINDOW_CLOSED`
so the next Card can end cleanly.

### html views

The UI loads the file in an isolated frame without network access. Use
`tsugumi.onmessage = (bytes) => { /* draw */ }` to receive Card messages.
Use `await tsugumi.send(bytes, to)`, where `bytes` is a `Uint8Array` and
`to` is a project-root Card path or `"*"` for all Cards registered on the
window. The Promise rejects when the address has no live recipient.
The view draws its empty state and handles resize. SDK views reassemble
their own chunks.

An HTML view can also ask its window:

- `await tsugumi.notify({ title, body, sound })` posts a notification for the
  view's Card the way a [checkpoint](Workflow.md#checkpoints) does: the
  subtitle is "project · Card", `sound` is a preset name, a project sound path
  under `sounds/` (`sounds/bell.wav`, [Sounds](Workflow.md#sounds)) or `""`, and clicking it shows this view. At most 3 notifications in 30
  seconds per view instance; more are refused (the Promise rejects), as are a
  title over 256 bytes and a body over 4096.
- Elements with a `data-tsugumi-drag` attribute move the window when dragged.
  The frame reports their rects to the UI as the DOM changes, and the UI
  hit-tests them itself, so a drag works while the page's script is busy.
- `await tsugumi.requestSize(width, height)` asks to resize a WINDOW's content;
  the UI clamps it to the visible area, and the result arrives as the ordinary
  resize of the page. It rejects for a PANEL or FULLSCREEN view.

The frame allows `clipboard-write` and `gamepad` in its permissions policy, so
the standard `navigator.clipboard.writeText()`, the `paste` event with
`clipboardData`, `navigator.getGamepads()` and `gamepadconnected` work as on
any page (subject to the browser's own rules, such as a user gesture for
writing the clipboard). There is no clipboard read API and no theme: a view
chooses its own colours.

### dawn views

A dawn view is a wasm32 module that draws to one WebGPU surface. Its contract is the
[view header](../../protocol/include/tsugumi/tsugumi_view.h) (dawn view ABI 0):

- **Imports:** only the WebGPU functions listed in `TSUGUMI_VIEW_WEBGPU_IMPORTS`
  (49 functions of `webgpu.h` from webgpu-headers at the revision the header pins),
  plus `tsugumi_view_send`, `tsugumi_view_read`, `tsugumi_view_notify`,
  `tsugumi_view_drag_regions`, `tsugumi_view_request_size` and
  `tsugumi_view_copy`. No WASI, files or clock. WebGPU
  handles are host-owned ids. No imported function writes into the module's memory
  or takes a callback; the only chained struct is WGSL source on a shader module.
  Built with clang for wasm32, the header turns a function outside the list into an
  undefined symbol at link time.
- **Exports:** `memory`, `tsugumi_view_abi`, `tsugumi_view_start`, `tsugumi_view_resize`
  and `tsugumi_view_draw` are required. Views may export callbacks for messages,
  audio, pointer, keys, committed text, IME composition and standard-layout gamepads.
- **Calls:** the host checks the imports and exports, calls `abi` (it must return 0),
  then `start` and one `draw`. It draws again on the next display frame only when
  `draw` returns bit 0, and otherwise after an event.
  `read` copies incoming bytes during `message`, `text` or `composition`.
  `tsugumi_view_send(to, data, size)` takes a NUL-terminated UTF-8 address.
  Use a project-root Card path or `"*"` for all registered Cards.
  Sending is nonblocking. It returns zero when queued and a negative value
  when the address has no registered recipient or the host cannot queue the
  message. A negative callback return or a trap drops the instance and shows
  the error.
  Each instance runs all its calls on its own thread.
- The view clock is an unsigned count of 48 kHz frames since the view started.
  Input timestamps are translated from the host clock. Draw receives the
  projected presentation time. Audio provides 48 kHz interleaved stereo float32
  frames and receives the projected playback time of the first sample, including
  output latency. Return a null audio pointer for silence.
- The window requests: `tsugumi_view_notify(title, body, sound)` posts a
  notification as an HTML view's `tsugumi.notify` does (3 in 30 seconds per
  instance; it returns `-2` when over). `tsugumi_view_drag_regions(rects, count)`
  replaces the view's drag regions (at most 64 rects of x, y, width, height in
  logical pixels), which the host hit-tests itself so a drag works while the
  view is busy. `tsugumi_view_request_size(width, height)` asks to resize a
  WINDOW; the size chosen arrives through `resize`, and it returns a negative
  value for other modes. `tsugumi_view_copy(text)` writes plain text to the
  clipboard (NSPasteboard on the Mac, `navigator.clipboard` on the Web page).
  All return 0 when queued and a negative value when refused. A view never
  reads the clipboard: ⌘V / Ctrl+V while text input is active arrives as
  committed text through `tsugumi_view_text`.
- After drawing, the host queries the view's logical text area
  for IME placement. A null pointer indicates inactive text input. Committed
  text and composition use UTF-8. The composition cursor is a byte offset.

Both UIs translate the module's 32-bit descriptors with code generated at build time
from webgpu-headers' `webgpu.yml` by one generator ([ui/shared/dawn](../../ui/shared/dawn/README.md)):

- **Mac app:** native Dawn and wasmtime inside the app process, drawing into a
  `CAMetalLayer` view in the SwiftUI canvas. A dedicated view thread produces
  frames and supplies audio through a ring buffer.
- **Web UI:** a Worker owns the module, WebGPU and its `OffscreenCanvas`. The
  page relays input, and an AudioWorklet plays audio supplied by the worker.

When a callback takes more than half a second, the UI shows a waiting overlay
with a Stop button. The view keeps running until the callback returns or the
user stops it.

The kit's `sdk.dawnView { name; src; }` builds a view from C sources (freestanding,
no libc), and its `dawn-view` template is a minimal example. The `point-cloud` demo
sends a point cloud to a dawn view. A view can opt into the kit's embedded Japanese
glyph atlas and upload it as a WebGPU texture.

### Agent and client access

The host lists open view sessions for a project. Clients and the Agent can send
pointer, key, text and gamepad input to a dawn view by its session UUID. The
presenting host delivers those events to the same exports as physical input.
It can also render the current view into an offscreen texture and return a
PNG through the same Host API. The Agent receives that PNG as an image.

## Value mapping in the default SDKs

These points belong to the default SDKs, not to the ABI.

- How values are mapped inside a language SDK is that SDK's business.
- The R, Julia and Ruby SDKs pass values as JSON inside the SDK:
  - Generated, typed C++ in the SDK's `main.so` converts FlatBuffers to and from JSON, with no reflection.
  - The interpreter uses its ordinary JSON library.
  - The ABI, and the values passed from Card to Card, stay FlatBuffers.
  - In R, integers beyond 2^53 become decimal strings.
  - NaN and Inf become fixed tokens.
  - `[ubyte]` becomes base64.
