# Your first Card

Make a C++ Card that converts a temperature from Celsius to Fahrenheit. Then rerun it with a different parameter and inspect the saved result. The [temperature-conversion template](https://github.com/gen740/tsugumi-kit/tree/main/templates/temperature-conversion) contains the conversion Card.

## What you will make

```text
start.out → convert.start
```

The Trigger starts the run. The Code Card `convert` reads the temperature from its own `params.nix`, shows the Fahrenheit value in its live view and returns a typed output.

<div data-player="card-guide"></div>

## Making it on screen

1. Start with an empty project. The temperature-conversion template is also available as a single Code Card you can run directly.
2. For an empty project, place a Trigger named `start` and a Draft named `convert` on the canvas. Add the files below and connect the ports. In the Draft's settings, choose Code as the implementation kind.
3. If you are declaring the sources yourself, add the two names under **Project settings → Name and Environment → Nix search path**. Choose **Update all** to write `tsugumi.lock`.

## The files

`tsugumi.json`

```json
{
  "name": "Temperature conversion",
  "nixPath": [
    {
      "name": "nixpkgs",
      "url": "github:NixOS/nixpkgs/nixos-unstable"
    },
    {
      "name": "tsugumi-kit",
      "url": "github:gen740/tsugumi-kit/main"
    }
  ],
  "trackedPaths": [],
  "agentExclude": [
    ".git",
    ".DS_Store"
  ],
  "recordLogs": true,
  "recordIO": false,
  "logLimitBytes": 134217728,
  "outputLimitBytes": 68719476736,
  "outputLimitEntries": 1000,
  "runWorkerLimit": 4096,
  "maxConcurrency": 4,
  "nixJobs": 0,
  "nixCores": 0,
  "canvas": {
    "cards": [
      {
        "id": "start"
      },
      {
        "id": "convert"
      }
    ],
    "connections": [
      {
        "from": {
          "card": "start",
          "port": "out"
        },
        "to": {
          "card": "convert",
          "port": "start"
        }
      }
    ]
  }
}
```

See [Project files](Reference.md) for the complete format.

The lock below is an example of the pins for these declarations. Each entry records the locked reference Nix gives for the URL (here the commit `rev`) and the NAR hash of its content, so the same sources can be fetched again anywhere. Use an explicit update to resolve new pins for your own declarations; a URL for which Nix reports no revision or immutable URL, such as a tarball of a branch, cannot be locked. [Project Nix search path](design/Nix.md#project-nix-search-path)

`tsugumi.lock`

```json
{
  "entries": [
    {
      "name": "nixpkgs",
      "url": "github:NixOS/nixpkgs/nixos-unstable",
      "rev": "1c89083e451e891152365b799595cf7790a43325",
      "narHash": "sha256-Y1CiZ4SoBUjLQyQM/pY+rS2dXD3CHLPstF0lmOc73D4="
    },
    {
      "name": "tsugumi-kit",
      "url": "github:gen740/tsugumi-kit/main",
      "rev": "dc4eb42abbeb9f18630dfae4db4d219ad22ea36c",
      "narHash": "sha256-XFSjECRgU0+vtkZ3gWV74TW+smXjycL4GoPt+VVDjg0="
    }
  ]
}
```

`definitions/start/_card.json`

```json
{
  "type": "trigger"
}
```

`definitions/start/README.md`

```md
---
title: start
description: Start a run.
---
```

### The conversion Card

`definitions/convert/_card.json`

```json
{
  "type": "code",
  "inputs": [
    {
      "name": "start"
    }
  ]
}
```

See the [Card settings reference](Reference.md#_cardjson) for the fields you can override and their defaults.

`definitions/convert/_outputs.fbs`

```text
namespace thermometer;
table Temperature { value:double; }
table Outputs { fahrenheit:Temperature (required); }
root_type Outputs;
```

`definitions/convert/params.nix`

```nix
{
  celsius = 20.0;
  scale = 1.8;
  offset = 32.0;
  unit = "°F";
}
```

`definitions/convert/default.nix`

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
  views = builtins.filter (view: view.name == "markdown") sdk.views;
}
```

The SDK embeds the evaluated parameters in the Card build. The SDK generates the interface from the port schema, `_outputs.fbs` and the names and types of the evaluated `params`.

`definitions/convert/README.md`

```markdown
---
title: convert
description: Convert Celsius to Fahrenheit
---
```

`definitions/convert/src/card.cc`

```cpp
#include "card.hh"

auto run(const Card::Inputs&) -> Card::Output {
  const double fahrenheit =
      Card::params.celsius * Card::params.scale + Card::params.offset;
  card::display::send(card::display::Scalar{fahrenheit, Card::params.unit});
  Card::Output output;
  output.fahrenheit.emplace().value = fahrenheit;
  return output;
}
```

In the Card editor's Source view, press **Build SDK** to read the generated names and declarations.

## Running it and checking

1. Press ▶ on the start Card (⌘R); while it runs, the same button stops it (⌘.). The first build prepares the Card's environment.
2. Open `convert`'s live view to see `68 °F`. Use **Run History** to inspect the output on `fahrenheit` and the logs for evaluation, build and execution.
3. In Card Settings, change `celsius` to `-40.0` and run again. The editor saves the new literal in `params.nix`. The rebuilt Card shows `−40 °F`. Select either run in Run History to inspect its result.

## Inputs and outputs

Name each input in `_card.json` and connect at most one wire. An output can
feed several inputs. Use Merge to join several sources. A normal Card waits
for every connected input and skips if an upstream Card finishes without it.

The root table of `_outputs.fbs` lists the output ports. Each field names a
table type. Mark outputs the Card must produce as `(required)`. A Card may
omit other outputs to select which downstream Cards run.

Tsugumi generates `_inputs.fbs` from the wiring and the upstream schemas. Use
**Build SDK** to read the generated interface. Merge candidates appear as a
union in that schema when their types differ. The SDK decodes each arrival
using its schema ID.

### Building outputs

Pack the port table with the SDK. Report errors through its failure API.
Use `cancelled` and `remaining_ms` for work that observes cancellation and deadlines.

### Artifacts

Include `tsugumi/artifact.fbs` and use `tsugumi.Artifact` for a file or directory.
Use the SDK to create a writable directory or upload existing contents. Return
the Artifact in an output. For example, a result can carry both a file and
binary metadata.

```text
include "tsugumi/artifact.fbs";
table Result { file:tsugumi.Artifact (required); metadata:[ubyte]; }
table Outputs { result:Result; }
root_type Outputs;
```

Experiment Mode checks that `file` is still available before reusing this
result. A UUID encoded only in `metadata` or a string can outlive the file.
Your Card must handle that case. See [Artifact references in Experiment Mode](design/CardABI.md#artifact-references-in-experiment-mode).

The directory is sealed when the creating call ends. Any Card in the project
that knows its UUID can open it while it is available. The SDK keeps artifacts
by default. Set `keep` to false for an intermediate artifact that later Cards
can open during the same run. It expires when that run ends.

## Views

Return `views` at the top level of `default.nix` alongside `run`. The example
uses the SDK's Markdown view. A custom declaration has `name`, `type` and `blob`.
The HTML file receives and sends bytes on a MessagePort. Display traffic is
live, and data saved for later inspection should go through output ports. When
the run ends, each view stops at its last screen: the UI shows a picture of it
in its place, and the run keeps that picture unless the Card sets
`recordViews` to `off`. A view the Card closes with `view_close` leaves no
picture.

See [Views](design/CoreAndSDK.md#views) for the display protocol and Dawn contract.

## Worker state

A worker is part of the run it serves. With `reuseWorker: false` (the default), each call starts with a fresh worker. With `reuseWorker: true`, one resident worker serves the run's invocations of the Card: memory, loaded libraries and files in its working directory stay from one call to the next, so a Card called many times in a run, such as a step in a loop, loads once and can accumulate values across its invocations. The resident worker ends with the run, however the run ends (succeeded, failed, cancelled, or interrupted and recorded at the next start), together with its working directory. The next run has its own worker; two runs never share one, and no worker outlives its run.

A resident worker takes one call at a time. A failed, cancelled or timed-out call discards it, and so does a change of a secret value; the next call starts fresh and the run journal records the reason, as it does after a crash. Fresh workers started ahead for speed are part of their run too and end with it; at most 32 wait at a time, and one over 2 GiB ends.
A resident worker can open and create artifacts. When a call returns, the
paths of its artifacts are gone, and the next call opens its own
([artifact access](design/SandboxContract.md#artifact-access)).

| Location | Use | Lifetime |
| --- | --- | --- |
| Working directory, also `HOME` | The Card's files and caches. New outputs are created here. | The worker: one call, or the calls of one run with `reuseWorker`. Erased when the worker ends. |
| `TMPDIR` | Scratch. Read the path from the environment. | Erased when each call ends, whether it succeeded, failed or was cancelled. |
| `/tmp` | On Linux workers, the shared VM and remote workers, the same scratch as `TMPDIR`. | On native macOS only `TMPDIR` is scratch. |

Scratch is one call's working paper, not a result, and is erased when the call ends. A Card's results go in its outputs and artifacts. Writing to a host folder ([`grants.hostPaths`](#side-effects)) is a side effect the person manages.

The worker sets the working directory, `HOME`, `TMPDIR` and the environment at launch. An opened artifact's path is valid only during its call. A cache in `HOME` should be safe to rebuild when a later call finds it missing. The Card's process gets no shell and no `PATH` of its own: there is no implicit `/bin/sh`. A Card that runs other programs declares them to its SDK's builder, for example `sdk.pythonCard (common // { src = ./src; tools = [ pkgs.coreutils pkgs.ripgrep ]; })`, and the builder puts exactly those on the Card's `PATH`. Packages come from the project's pinned nixpkgs.

## Card definition reference

### A Card's folder

| File | Role |
| --- | --- |
| `_card.json` | Card type, input names and execution settings |
| `_outputs.fbs` | Output ports and their types. Omit for `run = null;` |
| `_inputs.fbs` | Generated input schema for connected ports |
| `params.nix` | Current parameter literals; absent when the Card has no params |
| `default.nix` | Nix definition receiving `{ params, inputs }` |
| `README.md` | Required `title` and `description` front matter and an optional Markdown body |
| `_comments.json` | Review comments |
| `src/`, `views/` | Card source and optional custom view source |

The folder id identifies the Card in the project. The README's `title` is the name on the canvas.

### Card types

Use a Trigger to start the workflow. It sends `Empty` on `out` and has no
`default.nix`. Use a Code Card for processing or for
[sharing Nix definitions](#sharing-nix-definitions-without-a-worker).
Merge and Collect route and aggregate arrivals. Draft is a placeholder,
and Subgraph embeds a project from `externals/<id>/`.

### Parameters

`params.nix` is a flat attrset of literals. A Card without params has no
`params.nix`; a missing file is the same as `{ }`. Entries can be booleans, signed
64-bit integers, doubles, strings and nonempty homogeneous lists of these types.
The smallest integer literal you can write in `params.nix` is
`-9223372036854775807`. Nix rejects `-9223372036854775808` (`INT64_MIN`)
because it parses the digits as a signed integer before applying the minus sign.
`10` and `10.0` have different types. Editing a value in the UI replaces that
literal in place, preserving the type, other entries and comments. Pass
the evaluated values to the builder. A derivation depends on the values
its expression uses.

### Code Card settings

A Code Card has `"type": "code"`. Declare input port names in `inputs`. The connected outputs supply the input types, and `default.nix` selects the SDK.

Set `grants.network` to true to allow network access. TLS uses the Nix `cacert` bundle through `SSL_CERT_FILE`; report downloaded data's URL, size and SHA-256. For immutable public data, prefer a pinned Nix fetch as described below.

List the Nix systems the Card works on in `systems`. Declare an optional `probe` in `default.nix` to rank workers. A worker whose native system is listed builds and runs the Card natively; any other worker runs the first entry under an emulator. See [Worker selection](design/RemoteWorker.md#worker-selection). Write all four isolation flags and both resource limits in `sandbox`. Use zero for an unlimited CPU or memory budget. A Linux worker with delegated cgroup v2 applies nonzero limits to the Card's process.

Set `grants.network` or `grants.gui` to enable that access on a supported worker. Declare the folder's purpose in **Project Settings → Host Paths** or in the containing `tsugumi.json`:

```json
"hostPaths": [{"name": "sample_data", "description": "Input samples for calibration"}]
```

In Card settings, choose the declared name and enable writes if needed. In `_card.json`, this is `"hostPaths": [{"name": "sample_data", "write": false}]` under `grants`. The filesystem-isolated Linux worker (including the Mac app’s shared VM) sees the folder at `/host/sample_data` and receives `TSUGUMI_GRANT_SAMPLE_DATA`. Tsugumi asks for the folder when a run first needs a name with no binding. Configure bindings ahead of time in Project Settings or with `tsugumi host-path bind PROJECT sample_data FOLDER`. Use `host-path list PROJECT` to list bindings and `host-path unbind PROJECT sample_data` to remove one. For a child project, qualify the name, for example `externals/analysis/sample_data`.

A Card that talks to an instrument, a serial console or a JTAG programmer (for example `openFPGALoader` with an FTDI or Digilent cable) grants a device. Declare it in **Project Settings → Host Devices** or in the containing `tsugumi.json`, with `kind` `serial` or `usb`:

```json
"devices": [{"name": "jtag", "description": "Arty A7 programming cable", "kind": "usb"}]
```

The Card lists the names under `grants`: `"devices": ["jtag"]`. The person binds each name on each machine in Project Settings → Host Devices, or with `tsugumi host-device bind PROJECT jtag usb 0403:6010` (a USB device by vendor and product id, optionally followed by `:SERIAL`) or `tsugumi host-device bind PROJECT console serial /dev/serial/by-id/...`. `tsugumi host-device list PROJECT` shows the bindings and the devices this host has. A device grant requires `sandbox.filesystem` and a native worker: bubblewrap on Linux, Seatbelt on macOS (serial ports only). The worker opens exactly the bound node and receives its path in `TSUGUMI_DEVICE_JTAG`. On Linux a serial port appears at `/dev/tsugumi/<name>`; a USB device keeps its `/dev/bus/usb/BBB/DDD` path, and its own sysfs directory is readable so that libusb finds it. The shared Linux VM, remote workers and packed apps do not run device grants.

Connection details and credentials belong to the host; see [Remote execution](RemoteExecution.md). Worker state follows the [worker state rules](#worker-state).

### Side effects

A side effect is what a Card's invocation takes in from the real world or may leave a trace in: what it sends or fetches over the network, the files it reads or writes in a host folder (`grants.hostPaths`), what it sends to or reads from a device (`grants.devices`), the time it reads, what it shows on the screen. Managing it is the user's responsibility ([Principles](Philosophy.md#principles)). Random numbers drawn from a seed are part of the Card's action, not a side effect.

### Card secrets

A Card that needs a credential declares only its names: `"secrets": ["database_password"]`. A name is `[a-z][a-z0-9_]{0,63}`. Set the value in the project's **Settings > Card secrets** in the Mac app or the Web UI; this host's hostd keeps it for that project only and never shows it again. At launch the Card's process receives it as an environment variable of the same name, the same way in every language:

```python
import os
password = os.environ["database_password"]
```

The value is not in the project, its parameters, its Nix build or the run history; the history records only that `database_password` was provided. A Card whose secret is not set fails before it runs and names the missing one. The values are fixed when the run starts: every call of that run receives the same values, and a change in Settings reaches the next run. A [remote worker](design/RemoteWorker.md#card-secrets) receives secrets at launch too.

What the Card does with the value is its author's responsibility: child processes inherit the environment, and a value the Card prints, logs or writes to an output is recorded like any other. Pass it on only where it is needed (to a subprocess, in its environment rather than its command line), and never send it to a view or write it to an output. See [Card secrets](design/security.md#card-secrets).

### Sharing Nix definitions without a worker

Use a Code Card with `run = null;` to share a pinned dataset or tool. Omit
`_outputs.fbs` so the canvas can show the built-in `out` port before Nix
evaluation. No SDK or program is needed. For example, connect a Trigger to
a Code Card named `data` whose `params.nix` supplies `url` and `hash`.

```nix
{ params, inputs }:
let
  pkgs = import <nixpkgs> { };
in {
  run = null;
  exports.events = pkgs.fetchurl { inherit (params) url hash; };
}
```

A downstream Card can use `inputs.data.events` in its build. The fetch runs
only when a build needs the file. At runtime, each input combination causes
the core to send one `tsugumi.builtin.Empty` value on `out`, just like a
Trigger. This signal carries no file or input payload and takes no worker
slot. A Collect after one such invocation receives one item. A Card with
`run = [];` and a declared output produces an empty batch instead. Omitting
`run` from a Code Card is an error.

If a project defines exports on a Trigger, keep its id and change it to a
Code Card with one input. Add `run = null;` to its `default.nix` and wire
a new Trigger to that input. Existing `inputs.<id>` references and the
wires from `out` stay valid.

### Run lists and connected Nix exports

A Code Card can map a list of parameter values into named variants.

```nix
run = map (value: {
  label = toString value;
  run = sdk.cppCard (common // {
    params = params // { celsius = value; };
    src = ./src;
  });
}) params.temperatures;
```

Variants from different Cards form batch axes. Collect turns a batch into one
`Collected` envelope list. Runtime port values flow between Cards independently
of their derivation inputs.

Set `exports` in a Code Card to publish Nix values to guaranteed downstream Cards. A downstream
definition reads them as `inputs.<card_id>.<attr>`. For example, C can see both
A and B in `A → B → C`. A subgraph upstream appears as `inputs.<subgraph Card id>`,
holding the merged exports of the inner Cards wired to its outputs; inner ids
never appear outside, and Cards inside a child project receive no parent `inputs`.
Merge passes on only the exports all its inputs share. Collect and Checkpoint
pass on the exports of their source. Feedback wires, Triggers and Drafts
expose nothing. See
[Nix inputs across Cards](Reference.md#nix-inputs-across-cards).

### Data fixed by Nix

Use a hash-pinned Nix fetch for immutable data. Share the store path through
a Nix export and reference it from the consuming Card build to include it
in that runtime closure. Bundle local files in the source or grant access
with `grants.hostPaths`. To share files produced during execution, create
an [artifact](#artifacts) during the Card call and return it in a `tsugumi.Artifact` field.

### Reading a merge output

Build SDK after connecting the Merge. Decode a single candidate as its
ordinary type, or select a member of the generated union when there are
multiple candidates. Merge forwards the original bytes, including any artifact UUIDs they contain.

### Templates

A template is a folder of Card definition directories: one Card, several Cards, or part of a graph
with its internal connections and an optional `layout.bin` fragment. Choose **From Template…** in
**New Card** to copy one into the graph. The copy gets fresh Card IDs; connect its boundary ports to
the rest of the project.

| Store | Where | Scope |
| --- | --- | --- |
| **Project** | The project's `templates/` folder | Versioned with the project |
| **Host** | `templates/` in this host's Tsugumi support folder | Shared by the projects on this host |

The menu lists both stores separately, with nothing preselected; the same name in both stores
appears twice with its store label. Add a template to either store from a folder or from a public
HTTPS Git repository with a ref (a commit ID selects an exact version) and the template's
subdirectory. The examples in [tsugumi-kit's templates](https://github.com/gen740/tsugumi-kit/tree/main/templates)
import with the repository `https://github.com/gen740/tsugumi-kit.git` and a subdirectory such as
`templates/filter-counts`. Tsugumi lists, imports and copies templates; a person or the Agent
chooses one, and there is no default per language. The Agent may list, copy, add and import
templates; deleting one is the person's. The [template format](https://github.com/gen740/tsugumi-kit/blob/main/docs/templates.md)
is described in the kit.

### Draft wire ends and implementation

A Draft (`_card.json` with `"type": "draft"`) has no input or output ports,
including when `_outputs.fbs` exists.
A connection attaches directly to the Draft with `{"card":"plan"}`, without a
`port`. Every other end needs a `port`; either mistake is a load error.
Any number of wires can enter or leave a Draft, including wires between Drafts.
A real Card's endpoint still names an existing input or output. The other end's
port name and the Draft's content explain the planned connection.

Draft ends carry the Empty type, do not constrain type checking, and never
prevent saving because of their type. Drafts and Cards requiring their results
do not run; independent implemented paths run as before.

When implementing a Draft, explicitly rebind **every** incoming wire to a real
input and every outgoing wire to a real output in the **same save** as the new
definition. Include `SetProject` in `project_save`; inside a Card in Card, update
its project's `tsugumi.json` and any boundary endpoints too. Ends on other Drafts
stay without a port. A single possible port is still an explicit choice. A save leaving
a wire on a non-existent port of a real Card fails with `validation_failed`
and names the wire. No endpoint is inferred or migrated.

In Mac and Web Card settings, choose **Implement Draft by hand** under General,
edit the definition's inputs, sources and output schema, and fill **Rebind wires**
under Ports before Apply. Each wire starts with an empty choice. Apply saves the
implementation and the selected endpoints together; a rejection leaves the
working copy open for correction.

## What to read next

| To know | Document |
| --- | --- |
| Conditional outputs, loops, artifacts and data pinned with Nix | [The bundled demos](Demos.md) ([display port status](Demos.md#demo-status)) |
| Examples of code that runs | [tsugumi-kit's templates](https://github.com/gen740/tsugumi-kit/tree/main/templates) |
| One language's API, dependencies and threads | [tsugumi-kit](https://github.com/gen740/tsugumi-kit/tree/main) |
| The contract between the core and an SDK | [Card ABI](design/CardABI.md) |
| Leaving implementation to the Agent | [the Agent in Features](design/Agent.md) |
| What the words mean | [Glossary](Glossary.md) |
