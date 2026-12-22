# Project and Card files

## Layout

A Card lives in definitions/<id>/: _card.json, README.md (front matter title and description, then Markdown),
_comments.json and, for a Code Card, default.nix, _outputs.fbs (omit for `run = null;`), its sources and params.nix. Tsugumi writes
_inputs.fbs. A Card in Card (type "subgraph") has its own project at externals/<id>/. An input takes one wire; Merge
joins sources.

## _card.json

Every _card.json requires type. Merge also requires inputs (at least one {"name": "..."}). Other allowed fields are optional.

For all Cards, symbol defaults to "none" (the UI's icon for the kind).

For Code, Merge, Collect and Checkpoint, maxRuns defaults to 1 and recordIO to "project" (the project's setting). recordIO "on"
keeps the Card's inputs and outputs in the run's log.

For Code Cards, inputs and secrets default to [], reuseWorker to false, timeoutSeconds and buildTimeoutSeconds to 0, and
recordLogs and pushOutputs to "project". Omitted sandbox settings default to filesystem, pid, ipc and identity
all true and limits.cpu and limits.memoryMiB both 0. Omitted grants default to network and gui false and hostPaths and devices [].
systems defaults to ["aarch64-linux", "x86_64-linux", "aarch64-darwin"]. A worker uses its native system if listed,
otherwise the first entry through emulation.

Checkpoint, host paths, devices, secrets, limits, records, probes and Card in Card:
`read reference:card-settings.md`.

## tsugumi.json

A new tsugumi.json carries name, nixPath ([] or declared sources),
trackedPaths ([]), agentExclude (the host's defaults), recordLogs (true), recordIO (false), logLimitBytes
(134217728), outputLimitBytes (68719476736), outputLimitEntries (1000), runWorkerLimit (4096), maxConcurrency (4), nixJobs (0), nixCores (0) and canvas (cards and connections).
All of these are required.
The UI uses reuseWorkflowOutputs in the root tsugumi.json as its default Run mode:
true selects experiment and false (the default) selects workflow. The Agent chooses the mode on each run call.
The optional pushOutputs defaults to true. trackedPaths adds files or folders to Tsugumi's project versions;
read reads them and project_shell sees them read-only.

## Code Card sources

Tsugumi generates _inputs.fbs for Code Cards, including an empty Inputs table when there are no connections. Pass
inputs = ./_inputs.fbs; to language SDK builders. Declare outputs in _outputs.fbs and use (required) for outputs every
call must emit. Edit the literal in params.nix to change a build-time value; a Card without params has no params.nix.

A Code Card's default.nix receives { params, inputs }, where inputs contains upstream Nix exports by Card id within
the same project level. A subgraph upstream appears under its own id with the merged exports of the inner Cards wired
to its outputs. Merge passes on the exports all its inputs share. Collect and Checkpoint pass on those of their source.
Feedback wires, Drafts and Triggers expose nothing. A Trigger has no default.nix and only sends Empty on `out`.

To share Nix exports without a worker, use a Code Card with explicit `run = null;` and no _outputs.fbs or SDK.
It emits one tsugumi.builtin.Empty on `out` per input combination. `run = [];` is a zero-member batch.

A Code Card's PATH holds only the programs declared to its SDK builder (for example tools = [ pkgs.bash
pkgs.coreutils ]); there is no /bin/sh, so a program that runs /bin/sh by path needs that path replaced in its Nix
build. A Card's process output goes to the run's log (stream output). Use Nix exports for pinned build inputs, hostPaths for local folders, and Artifacts for files produced
by a run.

## Nix sources and evaluation

Declare nixPath names and URLs in the root tsugumi.json. All canvases use the root tsugumi.lock.
Use nixPath: [] in nested canvases. After a copy, add missing names at the destination root and use
tools family sdk action lock_update for one name or all names.
Card evaluation exposes the selected target as builtins.currentSystem. For a build that depends
on a date, use a literal in params.nix. builtins.currentTime is unavailable.

The sdk family's evaluate_nix evaluates in the saved Card's directory for the local system, with params and inputs in scope. Use
(import ./. { inherit params inputs; }).api with build: true to realise the API derivation and read its files under
share/tsugumi/api/. See the SDK guide.

## Drafts

A Draft is definitions/<id>/_card.json {"type": "draft", "symbol": "none"} and README.md (front matter with title and
description, then Markdown with the person's plan), with its {"id"} and connections in tsugumi.json, all in one
save (family `project`, action `save`). A Draft has no ports. Every wire end on it is {"card": "<id>"} without a port. The other end's real port
name carries the meaning. A Draft and the Cards that need it do not run, and the project family's validate reports it with the code
"draft".

Implementing a Draft keeps its id: one save sets its definition and sources, rebinds every incoming, outgoing
and boundary wire end to a real port (ends on remaining Drafts stay without a port). Upstream Cards come first, since
their outputs are the types downstream Cards read.

## Comments

_comments.json holds {"comments": [{"id", "text", "resolved", "resolution", ...}]}: what the person and the Agent
write to each other about a Card. A comment with "finding": true records an observation, not a request. A new comment
needs only "text"; edit changes one by its id. The save that does what a comment asks resolves it
("resolved": true and a one-line "resolution"). Tsugumi fills "author", "edited_by", "state_by" and "cards", and the
save result lists what it did to the comments. Inside a Card in Card, _comments.json is a source of its external.

## Runs

Use the full lowercase Run UUID in links and input selectors. Use run with base_rev and mode. Omit card to start at the root trigger and follow its wires.
For a single Code Card use run with mode "experiment", card "group/fit", from_run "<run UUID>" (default latest)
and invocation "1" (default last). This executes the Card fresh and stops there unless propagate is true.
With no incoming wires the Card starts without history and ignores both input selectors.
For Bash on retained inputs without creating a Run, see reference:run-trial.md (tools family runs, action probe).
Choose workflow to execute each reached step afresh or experiment to reuse matching recorded outputs. Edits saved while a run is active reach the next run; files of a Card
the run still evaluates are refused (busy) until it ends. read run:<id>/<card>.build reads Nix evaluation and
build output, run:<id>/<card>.log the Card process's stdout and stderr, run:<id>.log the run's own log.
