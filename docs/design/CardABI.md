# Card ABI

The worker calls a Card library at `lib/card.so`. A run package without it
fails each invocation with `unsupported`, naming `lib/card.so` and the build
output; no other library is loaded in its place. The public contract is
[card_abi.h](../../protocol/include/tsugumi/card_abi.h) and [card.fbs](../../protocol/card.fbs).
SDKs turn the Card's schemas into language-level values and implement the entry point.
Core checks the fixed envelopes, sizes and filesystem boundaries.
The SDK interprets the payload bytes.

## Entry point

```c
int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result);
```

The host sets `tsugumi_call.abi_version` to `TSUGUMI_ABI_VERSION` (0).
The call supplies an array of `tsugumi_input` descriptors, an opaque host pointer
and an effects table. Each descriptor names a connected port that arrived for the
call and carries its schema ID and a span of payload bytes. The array, strings
and spans are borrowed until the entry returns. Parameters are embedded by the
SDK at build time.

A successful ABI call returns a serialized `CardResult` containing output
ports or a `CardFailure`. The SDK requests writable storage with
`result_alloc(host, size)` and returns the base pointer and initialized length
in `result`. The effect can succeed once per call. The host can lend process
memory or a shared mapping. Once the entry returns, the storage belongs to the
host regardless of status. The Card must neither free the storage nor access
it after returning. The host releases it after its last reader finishes.

## In-process library

A run package may provide `lib/card.inprocess.so` beside `lib/card.so`. Its
presence promises that the library is safe to load into one process together
with other Cards' in-process libraries (each with `RTLD_LOCAL`, called from
different threads for different Cards at the same time). It exports
`tsugumi_main` with the same contract. Nothing else states it: there is no
export or metadata flag, so a host never loads Card code to decide.

The SDK builds it in the same derivation, only when sharing a process is sound
for that Card. tsugumi-kit provides it for C++ and Rust Cards without `tools`
(the SDKs set `PATH` process-wide as the library loads), never for Go (one Go
runtime per process) and not for the interpreter and VM SDKs, whose Cards
share one runtime and its loaded dependencies
([SDK contract](https://github.com/gen740/tsugumi-kit/blob/main/docs/sdk-contract.md#in-process-library)).
Only tsugumi-pack's in-process export loads it, and it refuses a project in which
any Card lacks one ([pack](../../pack/README.md#execution-modes)). Workers
load `lib/card.so`.

## Fixed schemas

A `CardPort` carries `name`, `schema` and `bytes`.
Core stamps the schema ID from the producing port's declared type and writes the
same ID into the consumer's generated `_inputs.fbs`. As an implementation detail,
the ID is the lowercase SHA-256 of a canonical binary reflection schema rooted at
the port's type. Canonicalization keeps reachable declarations, sorted by fully
qualified name, and excludes documentation and filename metadata.

The SDK selects and verifies the input table using the schema ID. An unknown
schema is `input_invalid`. Each output is serialized with its own table as root.
An omitted optional output has no envelope. A missing `(required)` output is
`output_invalid`. Merge passes envelopes unchanged. Collect emits the fixed
`tsugumi.builtin.Collected` list of member envelopes with their original
schema IDs and bytes. Skipped members are absent.

## Artifacts

Include `tsugumi/artifact.fbs` and declare artifact references as
`tsugumi.Artifact` in the port schema. Its `id` field is a
[`tsugumi.ArtifactId`](../../protocol/artifact.fbs), a 16-byte random UUID.
The SDK exposes the artifact in the Card's language. The port envelope
carries the value without a separate artifact list.

`artifact_create(host, flags, &id, &path)` returns a new UUID and a writable
directory. The worker seals its contents read-only at call completion.
Pass `TSUGUMI_ARTIFACT_KEEP` to retain the artifact after the run. The SDKs
pass KEEP by default. With flags set to zero, the artifact is available while
its run is active and expires when the run ends. Unknown flag bits fail.

`artifact_open(host, &id, &path)` opens any sealed artifact of this project by
UUID. Both effects return NUL-terminated paths scoped to the call and return
a negative value on error. Opening fails for an unknown, unsealed or expired
ID. Keep UUIDs within the intended audience, since anyone holding an ID in the
project can open its contents. A file is one member of an artifact directory.

The history label `<invocation sequence>.<counter>` identifies where an artifact
came from. APIs and evidence links use the UUID. See
[artifact access](SandboxContract.md#artifact-access) and
[storage and retention](../RunHistory.md#keep-and-open-artifacts).

### Artifact references in Experiment Mode

Core tracks references that the port's FlatBuffers schema exposes as
`tsugumi.ArtifactId`, including those inside nested `tsugumi.Artifact` fields.
It compares these input references by the hash of the sealed directory tree.
Before reusing a recorded result, it checks that the referenced artifacts in
the current inputs and recorded outputs are available and intact. A failed
check rules out reuse. Reuse preserves the recorded output UUIDs.

A Card can also carry a UUID in a string or a `[ubyte]` field. Core treats
those values as ordinary data, even when the bytes encode another FlatBuffer.
An expired UUID inside them cannot prevent reuse. The Card author is
responsible for resolving such IDs and handling their expiry. For a binary
payload that depends on a file, declare a separate `tsugumi.Artifact` field
alongside the payload so Core can track the reference.

## Effects and their lifetimes

| Effect | Contract |
| --- | --- |
| `view_open` | Open or reuse a declared view, register the calling process, and return the session and a new route. |
| `view_close` | End the session by its UUID before its run ends. Returns 0 when closed or already gone, and a negative value on error. |
| `route_register` | Register the calling process on the session and return a route. Returns 0 on success, `TSUGUMI_VIEW_WINDOW_CLOSED` (−2) when the session is no longer live, and −1 on other errors. |
| `route_unregister` | Drop a route held by the calling process. |
| `send` | Send bytes to one window by session. Returns 0 when accepted or dropped, and a negative value on error. |
| `recv` | Wait for an event on any route of the calling process. Returns 0 for an event, 1 for timeout, 2 for cancellation and a negative value on error. A negative timeout waits indefinitely. |
| `cancelled` | Report whether the invocation was cancelled. |
| `remaining_ms` | Return the remaining deadline in milliseconds, or −1 for no deadline. |
| `artifact_create` | Create a writable artifact directory. |
| `artifact_open` | Open a sealed artifact by UUID and resolve it to its read-only directory. |
| `result_alloc` | Lend an aligned buffer for a result up to the host's message limit. Returns null on failure. |

A view sends to a project-root Card path, or to `"*"` for all Cards
registered on its window. Each matching live process receives the bytes
once. Route UUIDs identify Card-side registrations for `recv` and
`route_unregister`.

The six view effects are available on any Card thread throughout the process
lifetime, including between calls in a resident worker. On each thread the
received bytes remain valid until its next receive. Outside the call, a cancelled
receive means the process is stopping. The other effects are scoped to the call.

## Display messages

The core assigns a random 16-byte UUID to each session and route. A session
addresses one window and can be passed to other Cards as data. A route addresses
one process mailbox for that window. The route lasts until it is unregistered or
the process ends.

Within a run, a Card path, view name, and run-list entry identify one live
session. An entry is identified by its label when present or by its index
in the run list otherwise. Each successful
`view_open` returns a fresh route even when it reuses the session.
The first open sets the mode, flags, and size. Later opens ignore those
arguments while the session is live. Opening after a close gives the Card a
new session. Between calls in a resident process, `view_open` uses the last
invocation's run and variant; the process ends with that run.

A session lives until a Card holding its UUID calls `view_close` or its run
ends. The end of a run ends every session it opened, even while processes of
the run still hold routes (a resident worker between calls, a detached remote
invocation). The exit of the Card processes and the loss of every route do not
end a session before then: the window keeps its last state, and input from it
reaches nobody. A UI never closes a session: it can only fold or minimize a
view, which changes only what that UI shows. A view module that offers a close
button sends a message to its Card, and the Card calls `view_close`.

When a run ends, its views stop at their last screen. Each presenting UI takes
a PNG of the view's current picture before it tears the view down and shows
that picture in the view's place, not interactive; the HTML or Wasm view is
closed. The core does not wait for the pictures: it ends the sessions at once
and sends `ViewClosed` with `freeze`. When the Card records views
(`recordViews`), the notice also carries `record`, and the UIs send their
pictures with `ViewPictureRequest`. The first picture the core receives within
10 seconds of the end is the record; later ones are ignored, and without a
presenting UI there is no picture. A view the Card closed with `view_close`
leaves no picture: the Card chose to close it. A new run that opens the same
view replaces the picture with the live view.

`view_open` takes a `tsugumi_view_options`: `mode`, `flags`, `width`,
`height`, `x` and `y`. Open with `TSUGUMI_VIEW_PANEL`, `TSUGUMI_VIEW_WINDOW`
or `TSUGUMI_VIEW_FULLSCREEN`. The flags are:

| Flag | Bit | Effect |
| --- | --- | --- |
| `TSUGUMI_VIEW_HIDE_CURSOR` | 0 | Hides the cursor over the view. |
| `TSUGUMI_VIEW_LOCK_POINTER` | 1 | Locks the pointer on a click; it reports relative movement, and the user can release it. |
| `TSUGUMI_VIEW_UNDECORATED` | 2 | WINDOW: no title bar or frame. The window stays resizable at its edges and closes (minimizes) with the UI's key; the view says where it can be dragged ([CoreAndSDK](CoreAndSDK.md#views)). |
| `TSUGUMI_VIEW_PLACE` | 3 | WINDOW: placed at `x`, `y`. |

The optional initial content size is in logical pixels and applies to
`TSUGUMI_VIEW_WINDOW`. Use two positive dimensions or `0, 0` to let the UI
choose. With `PLACE`, `x` and `y` are fractions `0..1` of the visible area (on
the Mac the screen of the project window, on the Web the page): the window's
own point at the same fractions goes there, so `0, 0` is flush top left, `1, 1`
flush bottom right and `0.5, 0.5` centred, and the window never leaves the
area. Each UI resolves the place on its own screen. PANEL and FULLSCREEN ignore
the size, the place and `UNDECORATED`. Mode, flags, size and place apply only
when a new session opens; reopening a live session keeps its first options.
When creating a session, an unknown view, mode or flag bit, a partial size, or
`x`, `y` outside `0..1` with `PLACE` is an error.

`recv` returns the route, the session, and the event kind. Kind 0 carries
message bytes. When a session ends, each of its live routes receives one kind 1
event with empty data, including the routes of the Card that closed it.
Messages sent before the end still reach the presenting UIs ahead of the
close. Later sends to the closed session are dropped, and `route_register` on it returns
`TSUGUMI_VIEW_WINDOW_CLOSED`.

Several UI connections on one project are one UI: Mac app windows and Web
tabs may open the same project at once, and the Card ABI does not see them.
A `view_open` presents the session, with its original view and window
settings, to every UI connection subscribed to the project that does not
present it yet. Each send then reaches every presenting connection, and input
from any of them reaches the same routes. The core keeps no messages for later
connections: a UI that subscribes after a session opened shows nothing of it,
neither the window nor its earlier messages, until the next `view_open` for
that live session. Without a presenting UI, opening a view still
returns a session and a route, and sends succeed and drop their messages. A
Card can close a headless session and receive the close event.

Messages can carry up to `TSUGUMI_MESSAGE_MAX` (16 MiB). A larger send fails
immediately. The relay applies backpressure at each hop. A Card send waits
cancellably when the next hop lacks room for a maximum-size message; with
several presenting UIs, the slowest one sets the pace. View
sends are nonblocking and address Card paths on the window.

View traffic is transient: only the picture taken at run end is kept, as the
run's Views record ([run history](../RunHistory.md#set-recording-policy)). A
Card can record any results it wants to keep in output ports or logs.
See [declaring and hosting views](CoreAndSDK.md#views) and the
[SDK contract](https://github.com/gen740/tsugumi-kit/blob/main/docs/sdk-contract.md).
