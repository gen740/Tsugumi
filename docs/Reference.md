# Project files

Tsugumi reads each project from its own `tsugumi.json`. When a required field is missing or a Card definition contains a field outside its type's set, loading fails with `invalid_document` and identifies the file and field. Creation writes the settings explicitly.

A `tsugumi.json` that is valid except that it leaves out run settings (`runWorkerLimit`, `maxConcurrency`, `nixJobs`, `nixCores`, required since they lost their built-in values) fails with the startup error `missing_run_settings`, which names the file and every setting it leaves out. The failure page of the Mac app and the Web UI then offers **Add Run Settings and Open** (**実行の設定を追加して開く**): hostd writes the missing settings into that file at the values a new project gets (4096, 4, 0 and 0), while the project's core is not running, and opens the project. Nothing writes them unless a person presses it; the values are then in the file, where Project Settings shows them. Any other problem in the same file is reported as itself first.

## The project folder

| Path | What it holds |
| --- | --- |
| `tsugumi.json` | The project's settings and canvas (below). |
| `tsugumi.lock` | The pins of the `nixPath` sources. |
| `layout.bin` | Positions, groups and other presentation of the canvas. |
| `definitions/<id>/` | One folder per Card: `_card.json`, `README.md`, `_comments.json` and the Card's sources. |
| `notes/<id>.md` | Canvas notes. |
| `skills/` | The project's Skills for the Agent. |
| `templates/` | The project's [templates](CardGuide.md#templates). |
| `sounds/` | The project's sound files for [checkpoints](Usage.md#checkpoints) and view notifications: `.wav`, `.aif`, `.aiff`, `.caf`, `.mp3` or `.m4a`, in subfolders too. A sound is named by its project-relative path, such as `sounds/bell.wav`. |
| `externals/<id>/` | Embedded child projects, each with the same layout. |
| `.tsugumi/` | The core's own state: run history, run data and caches. Never versioned. |

All of these except `.tsugumi/` are versioned with the project, with no `trackedPaths` entry ([Versions](Versions.md)).

## `tsugumi.json`

| Field | Meaning |
| --- | --- |
| `name` | The project name. |
| `nixPath` | A list of `{name, url}` declarations for Nix search paths. The matching pins live in `tsugumi.lock`. |
| `trackedPaths` | Extra literal paths relative to the project root to keep in Tsugumi's own project versions. The Agent reads these files, and its shell sees them as read-only copies. This setting does not change Git tracking. |
| `agentExclude` | Files and directories hidden from the Agent. Project creation writes the host's project default when it uses a host. |
| `recordLogs` | Whether to retain each invocation's output (its stdout and stderr, one stream in write order). |
| `recordIO` | Whether to retain structured invocation inputs and outputs. |
| `reuseWorkflowOutputs` | Whether a workflow started from a root trigger reuses matching recorded outputs. Defaults to `false`. A run can override the project setting. |
| `recordViews` | Whether a run keeps a picture of each view its Code Cards showed, taken when it ends. Defaults to `true`. |
| `pushOutputs` | Whether Code Cards publish their built Nix outputs by default. Defaults to `true`. |
| `logLimitBytes` | Retained output budget per invocation. |
| `outputLimitBytes` | Byte budget for an invocation's output directory. |
| `outputLimitEntries` | Entry budget for an invocation's output directory. |
| `runWorkerLimit` | Maximum worker invocations per run, including those in nested projects. The root project's value applies. A new project writes 4096. Set to 0 to prevent all worker invocations. |
| `maxConcurrency` | Maximum invocations running at once in a run, 1 to 64. The root project's value applies, as of the revision the run starts from. A new project writes 4. Project Settings shows it as **Parallel invocations** (**並列実行数**). |
| `nixJobs`, `nixCores` | Nix `max-jobs` and `cores` for a run's local builds, at most the environment's CPUs; 0 keeps the environment's Nix configuration. The root project's values apply, as of the revision the run starts from. A new project writes 0. Project Settings shows them as **Nix jobs** (**Nix のジョブ数**) and **Nix cores** (**Nix のコア数**). |
| `canvas` | The `cards` and `connections` arrays. A Card entry has `id`. Each connection has `from` and `to` endpoints, each with `card` and `port`. `port` is absent on a Draft end and required on every other end. |
| `boundary` | Optional, and only for a child project. It requires both `inputs` and `outputs` arrays, which may be empty. An entry has an outer port `name` and an inner endpoint `card` and `port`. A Draft has no ports, so it cannot be on a boundary. |

`boundary`, `pushOutputs`, `recordViews` and `reuseWorkflowOutputs` are optional.

## Card ids and port names

Card ids, input and output port names, boundary port names and child project directory names must match `[a-z][a-z0-9_]{0,63}`. The rule prevents case collisions on case-insensitive APFS volumes and avoids hidden directories beginning with a dot. It also keeps identifiers usable in generated FlatBuffers namespaces and as Nix attribute names. Under `_outputs.fbs`, the fields of `Outputs` name the output ports. A Draft has no ports: a wire end on a Draft names only the `card`, and writing a `port` there is a load error, as is leaving it out anywhere else.

## `_card.json`

Each `definitions/<card id>/_card.json` uses the fields for its type. **R** means required, **O** means optional, and **—** means the field is forbidden.

| Field | Code | Merge | Collect | Checkpoint | Draft | Trigger | Subgraph | Default |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `type` | R | R | R | R | R | R | R | |
| `symbol` | O | O | O | O | O | O | O | `"none"` |
| `inputs` | O | R (at least one) | — | — | — | — | — | `[]` for Code |
| `maxRuns` | O | O | O | O | — | — | — | `1` |
| `reuseWorker` | O | — | — | — | — | — | — | `false` |
| `timeoutSeconds`, `buildTimeoutSeconds` | O | — | — | — | — | — | — | `0` (unlimited) |
| `recordLogs` | O | — | — | — | — | — | — | `"project"` |
| `recordIO` | O | O | O | O | — | — | — | `"project"` |
| `pushOutputs` | O | — | — | — | — | — | — | `"project"` |
| `recordViews` | O | — | — | — | — | — | — | `"project"` |
| `sandbox` | O | — | — | — | — | — | — | All four restrictions enabled, both limits `0` |
| `grants` | O | — | — | — | — | — | — | `network` and `gui` are `false`, `hostPaths` and `devices` are empty |
| `systems` | O | — | — | — | — | — | — | `["aarch64-linux", "x86_64-linux", "aarch64-darwin"]` |
| `secrets` | O | — | — | — | — | — | — | `[]` |
| `notification` | — | — | — | O | — | — | — | `{"title": "", "body": "", "sound": "dekita"}` |

- `type` is the lowercase kind name. `symbol` is the icon's symbol name, or `"none"` for the UI's own icon for the kind. Tsugumi writes `"none"` when it creates a Card. `inputs` is an array of objects with a `name` field. `maxRuns` bounds activations per run. `reuseWorker` lets one worker keep state across the Card's invocations within a run; it ends with the run.
- `timeoutSeconds` limits a Card call and `buildTimeoutSeconds` limits the build. A positive value is in seconds. Zero means no limit.
- `recordLogs`, `recordIO` and `recordViews` use `"project"` to inherit the owning project's value, `"on"` to enable recording, or `"off"` to disable it.
- `pushOutputs` uses `"project"` to inherit the owning project's value, `"on"` to publish build outputs, or `"off"` to stop future uploads. Already published paths stay in the cache.
- Omitted members of `sandbox`, `sandbox.limits` and `grants` use the same defaults as when the entire object is omitted. The sandbox's four booleans are `filesystem`, `pid`, `ipc` and `identity`. Its `limits` object declares `cpu` in cores (0 through 256, fractional values allowed) and `memoryMiB` in MiB (0 through 1048576). Zero means no limit for either resource.
- `grants` contains the booleans `network` and `gui`. An optional `hostPaths` array lists grants. Each entry requires a `name` declared in the containing project and a boolean `write`. Use `false` for read-only access. The optional project `hostPaths` array contains `name` and `description`; host settings store the folder binding. An optional `devices` array lists names of devices declared in the containing project. The optional project `devices` array contains `name`, `description` and `kind` (`serial` or `usb`); host settings store the device binding.
- `systems` lists the Nix systems the Card works on, at least one and without duplicates: `"aarch64-linux"`, `"x86_64-linux"`, `"aarch64-darwin"` or `"x86_64-darwin"`. A worker whose native system is in the list builds and runs the Card natively. Any other worker builds and runs the first entry, which needs a matching emulator. Which worker runs the Card does not depend on this list.
- `notification` is what a checkpoint tells the person when a run reaches it: `title` (`""` uses the Card's title, at most 256 bytes), `body` (at most 4096 bytes) and `sound` (`""`, a preset name or the project-relative path of a sound file in the project's `sounds/` folder, such as `sounds/bell.wav`). `title` and `body` take `${input}` and `${input.a.b}` ([Checkpoints](design/Workflow.md#checkpoints)).
- `secrets` lists the names of credentials provided to the process by hostd as environment variables. The project stores the names only.

## Child projects

A subgraph Card with id `<id>` embeds the project at `externals/<id>/`. A nested subgraph repeats this structure inside its owning project's directory. Each subgraph Card owns its own child project. Renaming the Card moves the child project directory in the same transaction. Importing a project writes both `definitions/<id>/` and `externals/<id>/` together.

The following are `invalid_document` load errors at every project level.

1. A Card on the canvas lacks its definition directory, or a definition directory has no corresponding Card on the canvas.
2. A subgraph Card lacks `externals/<id>/tsugumi.json`.
3. A directory under `externals/` has no corresponding subgraph Card at that level.

## `README.md`

Each Card definition requires a `README.md` beginning with front matter containing exactly `title` and `description`, one line each. `title` is the non-empty display name in Mac and Web. If the README cannot be read, the UI displays the Card id. `description` may be empty. Write a space after its colon, including when its value is empty. A Markdown body can follow the closing fence.

## Nix `inputs` across Cards

A Code Card can publish Nix values with [`run = null;`](CardGuide.md#sharing-nix-definitions-without-a-worker). Omit `_outputs.fbs` in this case. Its only output is `out` of type `tsugumi.builtin.Empty`. A run derivation or run list requires `_outputs.fbs`.

`inputs.<card_id>` holds the `exports` of an upstream Code Card at the same project level, and what that Card itself sees passes on downstream. Built-in Cards pass exports on as follows.

- **Subgraph**: a downstream Card sees `inputs.<subgraph Card id>`, which holds the exports of the inner Cards wired to the subgraph's boundary outputs. When several inner Cards feed boundary outputs, their attribute sets are merged, and the same attribute name from two of them is an evaluation error. Inner Card ids never appear outside, and Cards inside a child project receive no Nix inputs from the parent. Wires across project boundaries still carry runtime data.
- **Merge** exposes only the upstream exports common to all of its inputs.
- **Collect** exposes the exports of the Card it collects from, and a **checkpoint** those of the Card it passes on.
- A **feedback wire** exposes nothing, so a Card never depends on its own exports.
- A **Trigger** sends `Empty` at runtime. It has no `default.nix` and adds no entry to Nix `inputs`.
- A **Draft** exposes nothing.
