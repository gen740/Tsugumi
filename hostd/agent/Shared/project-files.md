# Project and Card files

Read with `demo_read reference/project-files.md`. Card examples and Draft implementation: `demo_read reference/cards.md`.

## Layout

A Card lives in definitions/<id>/: _card.json, README.md (front matter title and description, then Markdown),
_comments.json and, for a Code Card, default.nix, _outputs.fbs, its sources and params.nix; Tsugumi writes
_inputs.fbs. A Card in Card (type "subgraph") has its own project at externals/<id>/. An input takes one wire; Merge
joins sources.

## _card.json

Every _card.json requires type. Merge also requires inputs (at least one {"name": "..."}). Other allowed fields are optional.

- All Cards: symbol defaults to "none" (the UI's icon for the kind).
- Code, Merge, Collect and Checkpoint: maxRuns defaults to 1 and recordIO to "project" (the project's setting). recordIO "on"
  keeps the Card's inputs and outputs in the run's log.
- Checkpoint: one input "in", passed on unchanged as "out". notification defaults to {"title": "", "body": "", "sound": "dekita"}.
  When a run reaches it, the person is notified and the run history records it (run_checkpoints). In title and body,
  ${input} is the whole input value as short text and ${input.a.b} a field of it; title "" uses the Card title. sound is
  "", a preset (dekita, kirari, pokon, fuwari, tonton) or the project-relative path of a .wav/.aif/.aiff/.caf/.mp3/.m4a
  file in the project's sounds/ folder (e.g. "sounds/bell.wav"). sounds/ is versioned like templates/; other files are not sounds.
- Code: inputs and secrets default to [], reuseWorker to false, timeoutSeconds and buildTimeoutSeconds to 0, and
  recordLogs and pushOutputs to "project". Omitted sandbox settings default to filesystem, pid, ipc and identity
  all true and limits.cpu and limits.memoryMiB both 0. Omitted grants default to network and gui false and hostPaths and devices [].
  systems defaults to ["aarch64-linux", "x86_64-linux", "aarch64-darwin"]. A worker uses its native system if listed,
  otherwise the first entry through emulation.
- Each grants.hostPaths entry supplies name and write. Declare each name with its description in the containing
  tsugumi.json's hostPaths. For an unbound path, ask the user to choose its folder in Project Settings > Host Paths.
- Each grants.devices entry names a device declared with description and kind (serial or usb) in the containing
  tsugumi.json's devices. The person binds it in Project Settings > Host Devices; the Card reads the device's path
  from TSUGUMI_DEVICE_<NAME>. A device grant needs sandbox.filesystem and runs only on a native local worker.
- Each secrets entry names a credential the person sets in Settings > Card secrets. The Card reads it as an
  environment variable of that name.

Zero timeouts or sandbox limits mean unlimited. Record settings and the optional Code setting pushOutputs inherit the
project with "project" and override with "on" or "off". pushOutputs controls publishing built Nix outputs. A Code Card may declare a probe derivation from
default.nix. The worker runs bin/probe in the Card sandbox. Its last line of output ranks eligible workers. The
highest positive score wins. Invocation history includes the scores and output.

## tsugumi.json

A new tsugumi.json carries name, nixPath ([] or declared sources),
trackedPaths ([]), agentExclude (the host's defaults), recordLogs (true), recordIO (false), logLimitBytes
(134217728), outputLimitBytes (68719476736), outputLimitEntries (1000), runWorkerLimit (4096), maxConcurrency (4), nixJobs (0), nixCores (0) and canvas (cards and connections).
All of these are required.
The root project's runWorkerLimit counts worker invocations across the whole run. A batch must fit in the remaining budget.
The root project's maxConcurrency (1..64) limits the invocations running at once; a run reads it when it starts.
The root project's nixJobs and nixCores set Nix max-jobs and cores for local builds (at most the environment's CPUs; 0 keeps the environment's Nix configuration).
The optional pushOutputs defaults to true. trackedPaths adds files or folders to Tsugumi's project versions.

## Code Card sources

Tsugumi generates _inputs.fbs for Code Cards, including an empty Inputs table when there are no connections. Pass
inputs = ./_inputs.fbs; to language SDK builders. Declare outputs in _outputs.fbs and use (required) for outputs every
call must emit. Edit the literal in params.nix to change a build-time value; a Card without params has no params.nix.

A Code Card's default.nix receives { params, inputs }, where inputs contains upstream Nix exports by Card id within
the same project level. A subgraph upstream appears under its own id with the merged exports of the inner Cards wired
to its outputs; Merge passes on the exports all its inputs share, Collect those of its source, and feedback wires and
Drafts nothing.

A Code Card's PATH holds only the programs declared to its SDK builder (for example tools = [ pkgs.bash
pkgs.coreutils ]); there is no /bin/sh, so a program that runs /bin/sh by path needs that path replaced in its Nix
build. A Card's process output goes to the run's log (stream output). Use Nix exports for pinned build inputs, hostPaths for local folders, and Artifacts for files produced
by a run.

## Nix sources and evaluation

Declare nixPath names and URLs in tsugumi.json, then update tsugumi.lock with tools family sdk action lock_update for one name or all names. Each
external has its own declarations and lock.

evaluate_nix evaluates in the saved Card's directory for the local system, with params and inputs in scope. Use
(import ./. { inherit params inputs; }).api with build: true to realise the API derivation and read its files under
share/tsugumi/api/. See the SDK guide.

## Card in Card

A Card in Card has type "subgraph" and its own project at externals/<id>/. Its tsugumi.json may include a boundary
with inputs and outputs, both lists of {name, card, port}. Use project_edit on files under that directory. To rename
a subgraph id, move its _card.json and update the canvas references in one project_edit. The Host moves its
definition files and child project together. Deleting the Card in Card (tools family canvas action delete_cards) removes its
child project with it.

## Drafts

A Draft is definitions/<id>/_card.json {"type": "draft", "symbol": "none"} and README.md (front matter with title and
description, then Markdown with the person's plan), with its {"id"} and connections in tsugumi.json, all in one
project_edit. A Draft has no ports: every wire end on it is {"card": "<id>"} without a port; the other end's real port
name carries the meaning. A Draft and the Cards that need it do not run, and project_validate reports it with the code
"draft".

Implementing a Draft keeps its id: one project_edit sets its definition and sources, rebinds every incoming, outgoing
and boundary wire end to a real port (ends on remaining Drafts stay without a port). Upstream Cards come first, since
their outputs are the types downstream Cards read.

## Comments

_comments.json holds {"comments": [{"id", "text", "resolved", "resolution", ...}]}: what the person and the Agent
write to each other about a Card. A comment with "finding": true records an observation, not a request. A new comment
needs only "text"; project_edit changes one by its id. The save that does what a comment asks resolves it
("resolved": true and a one-line "resolution"). Tsugumi fills "author", "edited_by", "state_by" and "cards", and the
save result lists what it did to the comments. Inside a Card in Card, _comments.json is a source of its external.

## Runs

run {"base_rev": ..., "card": {"segments": ["<trigger id>"]}} runs the workflow from its trigger Card. A run builds
and runs every Card upstream of what it reaches. Edits saved while a run is active reach the next run; files of a Card
the run still evaluates are refused (busy) until it ends. log_range stream build holds Nix evaluation and build
output, output the Card process's stdout and stderr, journal the run's own log.
