# Run history and artifacts

Run records and evidence links identify a Card by its definition folder ID, including its enclosing Cards.

Open a run to see what its Cards received, produced and kept. A run can contain more than one invocation of a Card. The run record describes the execution, and the [version history](Versions.md) holds the saved project code and settings. Every run starts from a version (a project becomes a git repository when it opens), so a run's parameters, ports and secret names are read from its version; the run record does not copy them.

**Experiment Mode** can reuse recorded Card outputs. Enable **Record input and output values** for a Card or its project, then click the workflow icon beside the run clock to enter **Experiment Mode** and start the workflow. Each eligible activation compares its current definition and arriving inputs with the latest recorded activation at that position. A match forwards its outputs without evaluating or executing the Card. A failed Card executes again. Successful steps from a workflow that failed later are eligible. Missing recordings or unavailable [typed artifact references](design/CardABI.md#artifact-references-in-experiment-mode) rule out reuse. Invocation Info identifies the original run and invocation.

A successful run from the root Trigger with downstream propagation settles a result when it used no saved inputs or recorded outputs. This includes an experiment that recomputed every reached step. Reusing a Nix build is fine.

When you start a Code Card directly, it executes fresh. With no incoming wires it needs no previous run, even if it declares input ports. Otherwise the saved inputs must match the current wiring. The [version record](design/VersionRecords.md) identifies the source run and invocation when saved inputs were used.

Collect bundles the current arrivals, Merge forwards each arrival unchanged and Checkpoint records each arrival in the current run. All three run every time they are reached, even with I/O recording enabled. Downstream Cards can still reuse matching results. Cards using a resident worker execute normally so later invocations see the correct process state.

The RPC reports the requested Experiment Mode in `RunStatus.partial_run` and actual reuse of saved inputs or outputs in `RunStatus.uses_partial_result`. Both flags appear in status replies, run lists and events. They remain in history even if the recorded values or artifacts are removed.

The CLI and MCP use the `history` action in the `runs` family. The first page contains up to eight runs by default, newest first. Pass the returned `next_cursor` as `arguments.cursor` to read the next page.

```sh
tsugumi tool tools '{"family":"runs","action":"history","arguments":{}}' --project /path/to/project
```

Use `run_status` for a run's failure diagnostic and `read` with `path` set to `run:<id>/<card>#<n>` for a specific invocation.

## Inspect an invocation

Follow progress on the Cards. The run journal can be empty after a successful run.
It records why a run or invocation failed or was cancelled, warnings such as a
failed cache push and evaluation diagnostics for empty batches.

The root project's `runWorkerLimit` sets the total number of worker invocations a run may start (a new project writes 4096). If a batch needs more invocations than remain, its history shows an `execution_limit` failure before any member starts. Earlier invocations keep their results.

1. Open **Card settings → Run History** and choose a run. From the bottom timeline, select a Card to see its log and the stage it reached.
2. Select an invocation when the Card ran more than once. Open **Ports** to inspect recorded values, **Log** to read its output and diagnostics, or **Info** to see its status and execution details. The log starts with a line of the stages and their times, then one foldable section per group: preparation, Nix evaluation and build; execution, where the Card's stdout and stderr are one stream in the order it wrote them; output validation and save. Running and failed sections open automatically. For an environment preparation failure, expand the build section to see the original diagnostic and log.
3. To keep structured values from future invocations, select **On** for **Record input and output values** under **Card settings → Ports**.

## Set recording policy

The project settings control what new invocations record. Project creation writes `recordLogs: true` and a combined `logLimitBytes` of 128 MiB per invocation. Set the limit in bytes from 0 through 1 GiB. A zero limit leaves the output available only while the run is active. Build logs and journals keep their own limits.

Project creation writes `recordIO: false`. What a Card sends to its views is not recorded, but when a run ends each view stops at its last screen, and project creation writes `recordViews: true` so the run keeps that picture of each view (PNG, at most 12 MiB, under `.tsugumi/runs/<run>/pictures/`, keyed by the Card, its run-list entry and the view name). A view its Card closed itself has no picture, and neither has a view no UI was showing ([Views](CardGuide.md#views)). A project without `recordViews` records them. Where a Card supports recording, it writes `project` to inherit the setting or `on` or `off` to override it. The Agent writes `on` in a Code Card it creates or copies, so the record shows what that Card received and produced; set it to `project` or `off` to change that. Each nested project uses its own settings. A run keeps the policy accepted when it started, along with its summary, failure details, timings and versions.

For example, open **Visualization → report**, run it, and inspect a figure Card's input and output. A stopped or failed invocation can have a log and status even when there is no output.

When a Card runs a batch, its history keeps each invocation separately, including which implementation and batch position it used and the implementation's label (`InvocationSummary.implementation_label`: a run list entry's `label`). A failed batch retains the individual results and diagnostics in the history. The next Card receives a batch only after all its invocations succeed. [Run lists and Collect](design/Workflow.md#run-lists-and-collect)

The **Info** tab shows the execution service recorded for a Code Card, and the remote job's state while it runs. The Card's settings at the run's version give its system and resource limits. [Run a Card on a remote worker](RemoteExecution.md)

## Checkpoints in a run

Even when an upstream Card reuses a result, each arrival at a [Checkpoint](Usage.md#checkpoints) produces one notification and one record in the current run. The record shows the time, the expanded title and body, and the sound. Click its flag on the timeline to select the Checkpoint and open that invocation's log. A skipped or blocked Checkpoint produces no notification or arrival record. Deleting the run removes its Checkpoint records.

## Keep and open artifacts

Open **Artifacts** for a Card and select a run. Search by file name or path,
then select a file to preview it beside the list. The preview is read-only.
Save a copy of one file, or choose **Download All** to download a ZIP of this
Card’s available artifacts across all runs. The ZIP groups files by run ID and
artifact UUID and keeps each member’s relative path. Artifacts already marked
broken are excluded. Created artifacts are sealed at call completion.
The UUID gives access to a sealed artifact within the project, including artifacts
created in earlier runs. The label next to it shows the invocation sequence and
artifact counter. The Artifacts view lists runs with at least one available artifact for the selected Card.

An artifact marked **Broken** has changed since sealing or can no longer be
inspected. Choose **Open** to inspect the files still available, **Cancel** to
leave it alone, or **Delete** to remove all artifacts created by that run.
Opening a file preserves the original seal.

A Card may create an artifact without KEEP for intermediate data. Later Cards
can open it during the same run. At run end, including recovery of an interrupted
run, its directory and database row are removed. A recorded value keeps its
original UUID. Run History marks typed references to the expired artifact
as unavailable. Opening that UUID in a later run fails.

## Follow evidence from chat

When the Agent cites a result in a chat reply, open its evidence link to inspect the referenced Card, run, invocation, log or artifact in that project. For example, ask which invocation produced a result and use the linked log to check it. Every run has its own UUID, even when you run the same version twice. Some labels show just the first eight characters. A link uses the full UUID. If you restore a backup or copy only the Git repository, a note may still name a run whose records are missing. Its link stays unavailable until the original records are restored.

## Copy or delete history

Run records are kept in `.tsugumi/runs.sqlite`. In the shared VM on the Mac the core writes them on the VM's own disk, which is faster, and keeps `.tsugumi/runs.sqlite` up to date when a run ends, every 30 seconds or so while records change, and when the environment stops. Stop the project environment and copy or move the whole project, including its hidden `.tsugumi` directory, to keep its saved run records and files. There is no import/export pass. The project's git history holds versions of its document and code; outputs and logs live in run history.

In a Card's **Run History**, use **Delete Records…** to remove a finished run's
logs, recorded values, artifacts or view pictures. Selecting a run there also
shows that run's view pictures in the views' places. Deleting a category preserves the run summary.
Deleting the Artifacts category removes the run's artifact directories and their
database rows. Run History marks typed references to those artifacts as unavailable. Project Run History can delete complete runs, including
their owned artifact directories. Build cache removal is a separate action.
Recorded runs remain until a person deletes them.

Run scratch is not part of history. It is a working folder that the runtime
erases when each invocation ends, whether it succeeded, failed or was
cancelled, after its outputs are recorded. Scratch is one call's working
paper, not a result. Writing to a host folder (`grants.hostPaths`) is a
[side effect](CardGuide.md#side-effects) the person manages. A rerun uses the
recorded inputs, not an earlier run's scratch or workers. Run data
(records, values, logs and artifacts) is never deleted automatically.

See [build cache space](Usage.md#manage-build-cache-space), [run scratch](design/RunStorage.md#run-scratch) and [history storage](design/RunStorage.md#history-storage).
