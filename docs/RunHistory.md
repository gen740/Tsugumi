# Run history and artifacts

Run records and evidence links identify a Card by its definition folder ID, including its enclosing Cards.

Open a run to see what its Cards received, produced and kept. A run can contain more than one invocation of a Card. The run record describes the execution, and the [version history](Versions.md) holds the saved project code and settings.

A **Partial run** (**部分実行**) consumes saved inputs when running one Card or from a Card downstream. It exists only for debugging, because AI-written code rarely works at once. Its result is not a result of the Workflow. Results computed from these values carry the mark downstream; a run consuming them downstream, or a later run consuming those saved values, also shows **Uses a partial run's result** (**部分実行の結果を使用**). Both marks can apply. Running the whole Workflow replaces the saved values and clears their provenance. Recording settings apply to partial runs, and the kept values and artifacts retain the producing run's marks. The marks appear with runs, history, comparisons and kept results. Inputs always come from the last saved inputs; there is no choice of an earlier run.

The RPC exposes `RunStatus.partial_run` and `RunStatus.uses_partial_result` in status replies, `RunSummary.status` in run lists and comparisons, and run events. These flags are stored with the run in the primary history, independently of whether input/output bytes or artifacts are kept.

## Inspect an invocation

The root project's `runWorkerLimit` sets the total number of worker invocations a run may start (default 4096). If a batch needs more invocations than remain, its history shows an `execution_limit` failure before any member starts. Earlier invocations keep their results.

1. Open **Card settings → Run History** and choose a run. From the bottom timeline, select a Card to see its log and the stage it reached.
2. Select an invocation when the Card ran more than once. Open **Ports** to inspect recorded values, **Log** to read its output and diagnostics, or **Info** to see its status and execution details. The log starts with a line of the stages and their times, then one foldable section per group: preparation, Nix evaluation and build; execution, where the Card's stdout and stderr are one stream in the order it wrote them; output validation and save. Running and failed sections open by themselves.
3. To keep structured values from future invocations, select **On** for **Record input and output values** under **Card settings → Ports**.

## Set recording policy

The project settings control what new invocations record. Project creation writes `recordLogs: true` and a combined `logLimitBytes` of 128 MiB per invocation. Set the limit in bytes from 0 through 1 GiB. A zero limit leaves the output available only while the run is active. Build logs and journals keep their own limits.

Project creation writes `recordIO: false`. What a Card sends to its views is not recorded, but when a run ends each view stops at its last screen, and project creation writes `recordViews: true` so the run keeps that picture of each view (PNG, at most 12 MiB, in `runs.sqlite`, keyed by the Card, its run-list entry and the view name). A view its Card closed itself has no picture, and neither has a view no UI was showing ([Views](CardGuide.md#views)). A project without `recordViews` records them. Where a Card supports recording, it writes `project` to inherit the setting or `on` or `off` to override it. The Agent writes `on` in a Code Card it creates or copies, so the record shows what that Card received and produced; set it to `project` or `off` to change that. Each nested project uses its own settings. A run keeps the policy accepted when it started, along with its summary, failure details, timings and versions.

For example, open **Visualization → report**, run it, and inspect a figure Card's input and output. A stopped or failed invocation can have a log and status even when there is no output.

When a Card runs a batch, its history keeps each invocation separately, including which implementation and batch position it used and the implementation's label (`InvocationSummary.implementation_label`: a run list entry's `label`). **Compare runs** compares such a Card one member at a time, paired by that label. A failed batch retains the individual results and diagnostics in the history. The next Card receives a batch only after all its invocations succeed. [Run lists and Collect](design/Workflow.md#run-lists-and-collect)

The **Info** tab shows the execution service recorded for a Code Card. For a remote job, it also shows the job ID, architecture, any requested CPU and memory limits, and the last reported state. The **Packages** tab shows the recorded Nix environments shared by the run’s Cards. [Run a Card on a remote worker](RemoteExecution.md)

## Compare two runs

1. Run a Workflow, change one condition, and run it again. For example, change the `offset` of the aggregate Card in **Visualization → report**.
2. Open **Compare Runs** from a Card's **Run History** or from the bottom run panel, then choose the two runs.
3. Compare a Card's state, duration, recorded execution conditions, parameters and values. If both runs have a saved version, open **Code and settings changes** to see which definitions changed.

Mac and Web show each Card's last invocation from each run in this view. For another invocation, open its individual record. The comparison marks missing values and Cards that did not run. A large value can still be compared by its saved type and hash when its contents are unavailable. If the comparison lacks enough evidence, it shows **Not comparable**. The comparison is read-only. Use **Version History** when you want to start again from an earlier version. [Version tree](Versions.md#the-version-tree)

## Find the runtime packages

Open **Card settings → Run History**, select the run and invocation, then open **Packages**. The run lists each recorded environment once; the invocation’s environment is selected initially. Choose an environment to see its target system, manifest output store path, derivation, and the Cards and invocation numbers sharing it. Environment entries and their users are paged.

Search for part of a package name, such as `python`, and expand a matching entry to select and copy its full Nix store path. The runtime closure is not a complete inventory of build-time dependencies. Search runs in the history database; **Previous** and **Next** display 100 matching paths at a time. For an invocation without a recorded environment, **Packages** reports that the record is unavailable.

**Compare Runs** marks Cards whose last invocation’s environment changed and lists **Removed runtime dependencies** on the left and **Added runtime dependencies** on the right. Both lists support search and paging. The core computes the exact difference between the two recorded closures in SQLite, so clients do not download every path. A missing environment reports that the comparison is unavailable rather than treating it as an empty closure.

Both UIs use `RunEnvironments`, `RunEnvironmentUses`, and `RunEnvironmentPaths`. These requests read recorded history only and never evaluate or build Nix. The records remain available after restarting, editing definitions, and copying the whole project from another machine; they do not require the original store paths to exist locally.

The list uses the original history record. Configured cache endpoints describe which caches were available to the build. **Info** records the invocation's build output source and whether its closure was published. [Binary cache provenance](BinaryCaches.md#run-history)

## Keep and open artifacts

Open **Artifacts** for a Card and select a run. On Mac, the browser lists files
under that run's artifact directory and lets you save a copy of each file.
On Web, you can preview or export the files. Created artifacts are sealed at
call completion.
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
original UUID and shows the artifact as unavailable. Opening that UUID in a later run fails.

## Follow evidence from chat

When the Agent cites a result in a chat reply, open its evidence link to inspect the referenced Card, run, invocation, log or artifact in that project. For example, ask which invocation produced a result and use the linked log to check it. A link becomes unavailable when the underlying record cannot be found in the project.

## Copy or delete history

Run records are written directly to `.tsugumi/runs.sqlite`. Copy the whole project, including its hidden `.tsugumi` directory, to keep its saved run records and files. There is no second history database or import/export pass. The project's git history holds versions of its document and code; outputs and logs live in run history.

In a Card's **Run History**, use **Delete Records…** to remove a finished run's
logs, recorded values, artifacts or view pictures. Selecting a run there also
shows that run's view pictures in the views' places. Deleting a category preserves the run summary.
Deleting the Artifacts category removes the run's artifact directories and their
database rows. Values that contain their UUIDs show them as unavailable. Project Run History can delete complete runs, including
their owned artifact directories. Build cache removal is a separate action.
Recorded runs remain until a person deletes them.

Run scratch is not part of history. It is a working folder that the runtime
erases when each invocation ends, whether it succeeded, failed or was
cancelled, after its outputs are recorded. Scratch is tmp and is cleaned up by
design; to keep files, a Card mounts a host folder (`grants.hostPaths`). A
rerun uses the recorded inputs, not an earlier run's scratch. Run data
(records, values, logs and artifacts) is never deleted automatically.

See [build cache space](Usage.md#manage-build-cache-space), [run scratch](design/RunStorage.md#run-scratch) and [history storage](design/RunStorage.md#history-storage).
