# Cards and Workflows

Every Card has an id for its definition directory, connections and run records. Host allocates a lowercase id and adds suffixes such as `_2` when needed. The `title` in its README is the display name. See [Card ids and port names](../Reference.md#card-ids-and-port-names).

## Kinds of Card

Every Card states its kind in `_card.json` as `"type"`: `code`, `draft`, `trigger`, `checkpoint`, `merge`, `collect` or `subgraph`. Nothing else decides it; a missing or unknown `type` is a definition error.

| Kind | Role |
| --- | --- |
| Code Card (`code`) | Builds `lib/card.so` with a language SDK in `default.nix`. With [`run = null;`](../CardGuide.md#sharing-nix-definitions-without-a-worker) the core emits Empty on `out` without starting a worker. |
| trigger | Starts a Workflow and emits `tsugumi.builtin.Empty` on `out`. It adds no Nix dependency |
| checkpoint | Tells the person that a run got this far, and passes what reached it on to `out` unchanged ([Checkpoints](#checkpoints)) |
| Merge | Forwards every arriving envelope to `out` |
| Collect | Aggregates a batch into a `Collected` list of envelopes |
| subgraph (Card in Card) | Handles a child Workflow as one Card. `boundary` maps the outer ports to Cards inside |
| Draft (`draft`) | An "unimplemented Card": write its name and content directly on the card, and connect it just by dropping a wire on it (it has no ports; the other end names the real port). A wire end on a Draft names only the Card, with no `port`. Implementing one requires explicitly rebinding its wires to real ports in the same save. The Agent can later generate its implementation |

These seven kinds are the set for v1.0.0. A Trigger is the explicit start of a run; a Code Card with no inputs does not start one by itself.

A Card in Card uses full Card paths to distinguish state and history; visual groups in `layout.bin` do not affect execution.

## Typed ports

- An output port can feed several inputs. Each input port accepts one wire. Use a Merge Card to bring several arrivals to one downstream input.
- An output port's type is declared in `_outputs.fbs`. Each connected input inherits the type of its upstream output. The SDK checks the types a Card uses.
- A Merge forwards each value unchanged. Its consumer's generated `_inputs.fbs` uses a single type or a union of distinct candidate types. The Canvas displays their names as `A | B`.
- Mark an output `(required)` when every invocation must produce it. Omit an optional output to select the downstream paths that run. The SDK interprets the bytes in the fixed [Card ABI](CardABI.md) envelope.

## Execution semantics (scheduler)

- A Card runs when every connected input has arrived. An unconnected input is absent from the call. An arrival is a single value or a batch of values. A Merge consumes one arrival at a time.
- Bounded queues with backpressure, cancellation and a per-invocation deadline when `timeoutSeconds` is greater than zero. Each input port holds up to 16 unconsumed groups, and a run that can no longer progress fails with `execution_limit`. The root project's `maxConcurrency` (1 to 64; a new project writes 4) limits a run's concurrency, read from the revision the run starts from, with up to eight Code workers active at once. The iteration limit (`maxRuns`) counts how often the Card receives a set of inputs that triggers it.
- When a connected input cannot arrive because its producer omitted the output or skipped, the downstream Card is recorded as `skipped`. Merge skips once all of its inputs are exhausted without any arrival. A Card downstream of a failed, blocked or cancelled Card is `blocked`, with a reason. A Draft, and the Cards that need only its outputs, do not run and get no state; the canvas marks them as not run because of a Draft. Independent paths keep running.
- A feedback cycle that has no initial value waits for one from a Card, for example an input view. An empty Collect output does not seed it.
- The core selects a worker for each Code Card invocation. See [Worker selection](RemoteWorker.md#worker-selection) and [run recovery](RunStorage.md#interrupted-runs).
- In Experiment Mode the scheduler can reuse matching recorded activations. Collect, Merge and Checkpoint always route the current arrivals, preserving their Artifact IDs. The scheduler omits all three from the reuse index even when it records their I/O. Ordinary runs require their connected inputs to arrive within the run. [Run history](../RunHistory.md) describes provenance and recording.

## Checkpoints

A checkpoint is a built-in Card the core runs itself, with no worker and no Nix. It has one input, `in`, of any type, and one output, `out`, that passes on the value that reached it, so it can sit inside a chain as well as at its end. Its output type is that of its input, as for a Merge (a union when several types can arrive).

When an invocation reaches it, the core expands the notification text of its `_card.json` (`notification.title`, `notification.body`), records the result with the run and sends `RunCheckpointReached` to every UI subscribed to the project. The UIs notify the person; see [Checkpoints](../Usage.md#checkpoints). A checkpoint that an upstream failure keeps from running is `blocked` like any Card: it sends and records nothing. A checkpoint notifies once per invocation, so one behind a run list notifies once for each member; put a Collect in front of it for one notification per batch. `maxRuns` bounds it as for other Cards.

The record is the run's (`.tsugumi/runs.sqlite`, table `checkpoints`): the Card, the invocation, the time reached, and the expanded title and body. The sound comes from the run's definition (its commit) when the record is read: it presents the notice and is not part of the trial. It is deleted with its run. `RunCheckpointsRequest` lists a run's checkpoints in the order reached, and `RunRecordRequest` returns an invocation's in `InvocationRecord.checkpoint`.

### The notification text

The title and the body are plain text with two forms the core replaces when the checkpoint is reached:

- `${input}`: the whole input value as short text (its JSON, cut at 200 bytes with `…`).
- `${input.name}`, `${input.metrics.loss}`: a field of the input value, by the names of its schema's fields, through nested tables and unions. A string field gives its text, any other field its JSON, each cut at 200 bytes.

There are no other expressions: no indexing, arithmetic or formatting. A field the value does not have expands to an empty string. Any other `${...}` is left as written. The value is read with its own schema (the reflection schema recorded with every value), with default scalars included. A value over 4 MiB is not read, and its fields expand to empty strings. An empty title uses the Card's title. The expanded title is at most 256 bytes and the body at most 4096; longer text is cut with `…`.

The core checks the text against the input's resolved type when it resolves the project. A field none of the candidate types has is a warning (`checkpoint_field`) shown in the checkpoint's settings; the run still notifies. Expansion happens only in the core, so both UIs, the run history and the Agent see the same words.

### Sounds

`notification.sound` is `""` for none, a preset name or a project-relative path under `sounds/`. The presets are `dekita` (the default), `kirari`, `pokon`, `fuwari` and `tonton`, synthesized originals in [ui/shared/sounds](../../ui/shared/sounds/README.md) shipped with both UIs. A project's sounds live in its `sounds/` folder, a source area like `templates/`: the core lists every file under it, at any depth, and versions it with the project without a `trackedPaths` entry. A project sound is a `.wav`, `.aif`, `.aiff`, `.caf`, `.mp3` or `.m4a` file there, named by its project-relative path (`sounds/alarms/bell.wav`); in a child project, the path is relative to that project. Sound files elsewhere in the project are not sounds. A path outside `sounds/`, or one the project does not have, is a warning (`checkpoint_sound`). The UIs read a project sound through the core (`ProjectFileReadRequest`); only the core reads the project folder.

## Run lists and Collect

A Code Card can return a list of `{ label; run; }` variants from `default.nix`. Use a list in `params.nix` to configure the variants. For each trigger, the runtime runs every combination of the Card's variants and the items on its connected inputs. Two implementations and batches of three and four inputs give 24 invocations. Labels identify members in run history.

Collect aggregates a batch into one fixed `Collected` value, preserving each member's schema ID and payload bytes. Skipped members are absent. Collect emits an empty list when there are no members. Consumers open artifact UUIDs contained in members by passing them to the SDK.

The runtime limits one trigger to 256 combinations. The root project's `runWorkerLimit` sets the worker invocation budget for the entire run (a new project writes 4096). Each Code Card batch must fit within the remaining budget before any of its members can start. The input and output batches each allow up to 32 MiB of serialized port values.
