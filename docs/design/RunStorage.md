# Run storage and recovery

See [Run history and artifacts](../RunHistory.md) for inspection, recording policy and deletion controls.

## History storage

Only the project's core reads or writes `.tsugumi`; the UIs, the Agent and
other tools reach run history through the core's requests. A project folder
is copied or moved only while its environment is stopped. History keeps what
is known only at run time; what a definition determines (dependencies, for
example) is evaluated when asked and not recorded.

The primary database is `.tsugumi/runs.sqlite`. The core stores file paths
relative to its state folder. Each row in `history_files` identifies the
owning run and deletion category and the last committed file size. Below
`runs/<run>/`, `logs/{output,build,journal}.log` preserve writer order across
Cards, `values/<card path>/@<invocation>/{in,out}/<port>.fb` holds recorded
port bytes, and `pictures/<session>.png` holds the first picture of a Card's
run-list entry and view. Long failure diagnostics live under `diagnostics/`.
The `checkpoints` table holds each checkpoint a run reached, with its expanded text and sound ([Checkpoints](Workflow.md#checkpoints)); it is small text kept in the database and deleted with the run. Each `invocations.detail` BLOB is one independent level-1 zstd frame containing
the invocation detail FlatBuffer. The stage timeline supplies the last phase,
and the log uses the build reuse flag to label cached builds. Worker selection
uses probe results in memory. An invocation with no waiting inputs stores SQL NULL. Last saved inputs have independent generations
under `last-inputs/`, with reflection schemas under `schemas/`. Large
operation replies live under `receipts/` until their normal replay expiry.

The single writer syncs file contents and directory entries before committing
their references. Readers use the committed ends in their SQLite snapshot.
A failed transaction restores the previous file ends before a retry. Opening
a project checks those ends, truncates unpublished tails, removes unpublished
files in the managed directories and reports a missing or short committed
file as broken. A category or run deletion records its unlinks in the same
transaction as the row deletion. The core checkpoints that transaction and
waits for readers of earlier snapshots before reclaiming the files. The Logs
category removes output. Full run deletion also removes build and journal.
Last saved inputs remain available after their producing run is deleted.

Each stream closes a block every 64 KiB of UTF-8 bytes. A scalar can span
two frames. Finishing an invocation or run closes its partial blocks. The
`.log` is a standard zstd stream. A skippable frame carries an unsigned
varint directory length and its compressed append headers, followed by an
independent level-3 zstd frame containing the concatenated text. Each append
header identifies its Card and invocation, byte and LF counts, remaining
bytes in that append and runs of scalar, CR and LF counts for terminal redraw.
`log_frames` indexes the block offset, header length, compressed and plain
text lengths, and LF count. Readers extend a scope's in-memory byte, line and
terminal indexes from the headers and decompress the text for the page.
Until sealed, a stream's tail generation holds append headers and plain text.
Sealing publishes the completed frame and retires that generation atomically.

Created artifacts live under
`.tsugumi/artifacts/<run>/<card path>/@<invocation index>/<counter>/`. The database
publishes an artifact by inserting its row with the UUID, location, KEEP flag,
size and tree hash. Until then the invocation tracks the UUID and KEEP flag
while its files are staged. If the core stops after placing the files but
before committing the row, startup removes the unrecorded directory during
interrupted-run recovery. Run History
can show IDs found by schema reflection in recorded values. IDs hidden in
opaque data, including Collect members and Any values, can still be opened by UUID.

`ArtifactList` and `ArtifactRead` share a bounded in-memory cache of observed
tree and member hashes and member sizes. A hit checks file and directory
metadata. A miss hashes the current tree and checks its metadata again before
caching it. Each listing compares the observed hash with the recorded seal and
sets `broken` on a mismatch. A tree that cannot be inspected still has a row.
Reads return an integrity error on a mismatch unless `open_anyway` is true.
Artifact pages report `broken` and the digest of the current member. The
override still requires a readable member inside the artifact.

[Storage paths and deletion controls](security.md#8-where-data-is-kept-and-how-to-delete-it).

## Opening old project state

Under the project lock, the core checks both database layouts before replaying
document transactions, cleaning history files or opening either writer. An
unreadable or damaged database reports an open error. A readable database
with an obsolete schema blocks opening until a person chooses **Move Aside
and Open** on the Mac or Web project page, or runs
`tsugumi state move-aside --project FOLDER`. The ordinary
`tsugumi state --project FOLDER` attempts to open the project and reports the
available action. An external Agent can see the block when opening a project.

The core archives the affected units together in one
`.tsugumi/old-YYYYMMDDTHHMMSSZ/` directory. The time is UTC and a numeric
suffix distinguishes moves in the same second. Each database includes its
WAL, SHM and rollback journal when present.

- **Runs** owns `runs.sqlite`, `runs/` (including logs, pictures, diagnostics
  and values), `artifacts/`, `artifact-invocations/`, `last-inputs/`,
  `schemas/`, `receipts/` and legacy `logs/`. Readable payload indices also
  identify individual files or artifact trees at older state-relative paths.
  Their relative paths are preserved. Document and run identifiers embedded
  in payloads are data, not filesystem paths.
- **Document** owns `document.sqlite`, its staged sources in `document-files/`,
  and the checkout journal and scratch trees described in
  [Version records](VersionRecords.md#checkout-journal-and-recovery).
  The visible project files supply the fresh document. Project identity,
  reserved Card IDs, views, Agent sessions, Git history and build caches are
  independent of both stores. A compatible database keeps its revisions or runs.

The core stages renames on the same filesystem, restores staged entries on
failure, and publishes the complete archive with one directory rename. An
interrupted staging directory is rolled back under the lock before the next
open. Once published, the archive is outside the live stores, their recovery
and their storage accounting. The confirming command receives the archive path. The core also retains its
name until the first project view opens, including across process restarts.
That view shows the path once and explains when the person can delete it.

## Run scratch

Run scratch is a working folder, not run data. Each invocation has its own
scratch: the Card's `TMPDIR` and `/tmp`, the worker's working folders for a
fresh worker, the core's per-invocation folder under the project's run scratch
root, and a remote job's folder on its worker. The runtime erases it when the
invocation ends, whether it succeeded, failed, was cancelled or was
interrupted. It erases after the outputs, values and logs are recorded and the
artifacts are sealed into `.tsugumi/artifacts`, so nothing the record needs
stays behind. A resident worker (`reuseWorker`) keeps its working directory as
[worker state](../CardGuide.md#worker-state), not as scratch.

Scratch is tmp and is cleaned up by design; to keep files, a Card mounts a host
folder (`grants.hostPaths`). Reruns use the recorded inputs in history, never
an earlier run's scratch.

Run data (records, values, logs and artifacts) is still never deleted
automatically. Only an unkept artifact, which exists for its run, expires with
it.

## Startup cleanup

At startup, before accepting runs, Tsugumi removes artifact
directories in its managed layout with no artifact row, all run scratch left
by an earlier process, and leftover directories already marked for deletion.
Tsugumi logs the number of artifact directories removed.

## Interrupted runs

A run belongs to the project core process that accepted it. Startup records an
unfinished invocation as `failed` with failure kind `interrupted`. It makes a
best-effort request to cancel the corresponding remote job and then releases
it, which erases the job's scratch on the worker once the job has stopped.
[Remote job lifecycle](RemoteWorker.md#journal-and-scratch-lifetime) describes
reconnection and the acknowledgement that follows durable local completion.

An unkept artifact expires at run completion, including interrupted-run
recovery. The history transaction removes its record. The core detaches its
directory and reclaims the files outside the scheduler and history locks.
Startup cleanup covers an interruption between the record change and physical
deletion. Run and artifact deletion selected by a person use the same separation
between history changes and file reclamation.
