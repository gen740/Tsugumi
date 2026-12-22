# Run storage and recovery

See [Run history and artifacts](../RunHistory.md) for inspection, recording policy and deletion controls.

## History storage

Only the project's core reads or writes `.tsugumi`; the UIs, the Agent and
other tools reach run history through the core's requests. A project folder
is copied or moved only while its environment is stopped. History keeps what
is known only at run time; what a definition determines (dependencies, for
example) is evaluated when asked and not recorded. Every run records the
commit it started from ([Versions](../Versions.md): the project folder becomes
a repository when it opens), so the definition a run used is always that
commit's.

Each accepted run has a random UUIDv4. Its lowercase text is stored in
`runs.run_id` and used in receipts, Git notes, evidence links and file paths.
The local integer `runs.seq` orders history and joins rows within one database.
An older backup can assign the same internal key to another run, so references
outside the database always use the UUID.

The primary database is `.tsugumi/runs.sqlite` ([where it
opens](#where-the-database-opens)). The database stores no file paths: each row in `history_files` records a file by its kind, the integer
keys of its owner (run sequence, Card index, invocation, a port or stream key)
and, where a file is named by one, a digest or UUID, with the last committed
file size. One function derives the path relative to the state folder from
that key, and every write, read, retirement and recovery goes through it.
The deletion categories follow from the kind. Below `runs/<run ID>/`,
`logs/{output,build,journal}.log` preserve writer order across Cards (a tail
generation is `.log.partial-<uuid>`),
`values/<card path>/@<invocation>/{in,out}/<port index>.fb` holds recorded
port bytes, and `pictures/<session>.png` holds the first picture of a Card's
run-list entry and view. Long failure diagnostics live under
`diagnostics/<sha256>.txt`; the recorded failure keeps the digest.
The `checkpoints` table holds each checkpoint a run reached, with its expanded text ([Checkpoints](Workflow.md#checkpoints)); it is small text kept in the database and deleted with the run. The sound is the definition's: replies read it from the run's commit, since it presents the notice and is not part of the trial. Recorded values share reflection schemas under `schemas/<sha256>.bfbs`.
Large operation replies live under `receipts/<uuid>` until their normal replay
expiry. The core stores the run's commit, artifact tree hashes, receipt and deletion
request digests, remote job IDs and fingerprints as bytes. Text stays where another
party chose the value (a remote worker's instance, a client's operation ID)
and in the source run ID of a reused invocation. Artifacts are keyed by run and Card index; their directory,
`.tsugumi/artifacts/<run ID>/<card path>/@<invocation>/<counter>`, is derived.

### Per-invocation layout

Rows written for every invocation hold no names. They refer to a run by
`runs.seq` and to a Card by its index in that run's `run_cards` list; an
index means something only together with its run, since Cards are added,
removed and renamed between runs. Requests still name runs by their ID and
Cards by their path; the core converts at the edge.

- `run_cards(run, card, path, definition)`: the run's Card list, appended
  when a record first names a Card. The Cards a run was accepted for are not
  stored: they are the plan of `runs.target` and `propagate` in the run's
  commit, with their enclosing Cards. `definition` is a `RunCard` FlatBuffer
  ([runtime_state.fbs](../../protocol/runtime_state.fbs)) with what the run
  learned at run time: the remote execution service, the run list labels
  from the Card's evaluation, and the ports its records name that the Card
  does not declare. Per-invocation values name a port by its index in the
  declared order, followed by those recorded ports. Records come after
  reproducibility ([principle 5](../Philosophy.md#principles)): a run is
  reproduced from its commit, so its declared port names, parameters,
  secret names and `_card.json` path (`RunDefinitionPaths`) are read from the
  commit when history is read and are never recorded. The accepted run's own
  records are written against the document it was accepted with, which is
  that commit. A packed app ([tsugumi-pack](../../pack/README.md)) has no
  repository: its definition is fixed at export and its runs read it from
  the app. A Card counts as recorded in a run once it has an
  invocation or a batch row.
- `runs` holds what is known only at run time (state, times, failure, target,
  requested mode and actual reuse) and `run_commits` the commit. The document
  revisions a run executed are the live document store's, not the trial's:
  `RunStatus.rev` and `execution_rev` come from the running process, and a
  run read from history reports the current `execution_rev` only when its
  commit's definition is the current one (the UIs use it to show the latest
  execution-list results on the canvas).
- `invocations(run, card, invocation, activation, state, started_at,
  ended_at, failure, waiting, record, build_cached, detail)`, a
  `WITHOUT ROWID` table keyed by its first three columns. Replies derive the
  duration from `ended_at - started_at`. `record` is 0 while the final record
  has not committed, 1 when it has, 2 when it also holds the values.
  `waiting` is SQL NULL when empty,
  otherwise a FlatBuffer of port and Card indexes. `detail` is one
  independent level-1 zstd frame containing the `InvocationDetail`
  FlatBuffer: the input sources by port and Card index, stages as typed
  `Phase`/`StageOutcome`
  structs with times relative to `started_at` (the three reused build stages
  of a kept build as one time), output ports sent by index, the execution
  kind, artifact outputs by port index, CPU time, whether the
  Card's secrets were handed to it, and only those batch positions, service
  names and labels that differ from a plain activation or the Card's
  `RunCard`. `ready_at` is left
  out when it is the first stage's start. The finished record keeps no remote
  job ID, job state, activity, emulator or resource limits; `remote_jobs` and
  `remote_releases` hold what recovery and release need while a job is live.
- `run_batches(run, card, activation, first_invocation, ...)` holds only the
  activations the invocation row cannot stand for: execution lists, an
  activation still running, and one whose outcome differs from its
  invocation's (a cancelled run). A finished plain activation leaves no row;
  readers derive it from the invocation and the Card's declared outputs.
- `ivalues(run, card, invocation, side, port, type, generation, hash)` refers
  to a port by index and to its schema and root type by a `value_types` row;
  the hash is 32 bytes. The value's path is derived from these keys
  (`runs/<run ID>/values/<card path>/@<invocation>/{in,out}/<port index>.fb`,
  with `.<generation>` after a rewrite).
- `log_ends`, `log_truncations`, `log_frames`, `log_tails`, `checkpoints`,
  `artifacts`, `view_pictures` and `remote_jobs` use the same run and Card
  keys; index 0 is the run's own log scope. A view picture's session is kept
  as 16 bytes; its entry index and label keep each run-list entry's views
  apart.

Measured with `dbstat` on a Collatz loop of 2880 invocations (no logs,
recordIO off), the rows written per invocation take about 145 bytes of
database pages (`invocations` only), against about 460 before this layout
(`invocations` 294, `run_batches` 121 and their two key indexes 21 each).
A Card that prints a line per invocation adds about 10 bytes of `log_ends`;
with recordIO on, `ivalues` adds about 55 bytes and `history_files` about 50.

The single writer syncs file contents and directory entries before committing
their references. Readers use the committed ends in their SQLite snapshot.
A failed transaction restores the previous file ends before a retry. Opening
a project checks those ends, truncates unpublished tails, removes unpublished
files in the managed directories and reports a missing or short committed
file as broken. A category or run deletion records its unlinks (the derived
paths, taken before the owners' rows go) in the same transaction as the row
deletion. The core checkpoints that transaction and
waits for readers of earlier snapshots before reclaiming the files. The Logs
category removes output. Full run deletion also removes build and journal.
Deleting recorded values also removes their activation signatures from `recorded_batches`. This index contains a definition-and-input digest and batch bounds. Reuse reads payloads from ordinary invocation history.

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
publishes an artifact by inserting its row with the UUID, location, KEEP flag
and tree hash. Its size is the sum of its members, taken from the sealed
tree when a listing or a value's reply asks for it. Until then the invocation tracks the UUID and KEEP flag
while its files are staged. If the core stops after placing the files but
before committing the row, startup removes the unrecorded directory during
interrupted-run recovery. Run History identifies references through
`tsugumi.ArtifactId` fields in the port schema. A Card can decode a UUID from
opaque data, including Collect members and Any values, and open the artifact
while it is available. These embedded IDs are outside the
[reuse checks](CardABI.md#artifact-references-in-experiment-mode).

`ArtifactList` and `ArtifactRead` share a bounded in-memory cache of observed
tree and member hashes and member sizes. A hit checks file and directory
metadata. A miss hashes the current tree and checks its metadata again before
caching it. Each listing compares the observed hash with the recorded seal and
sets `broken` on a mismatch. A tree that cannot be inspected still has a row.
Reads return an integrity error on a mismatch unless `open_anyway` is true.
Artifact pages report `broken` and the digest of the current member. The
override still requires a readable member inside the artifact.

[Storage paths and deletion controls](security.md#8-where-data-is-kept-and-how-to-delete-it).

### Where the database opens

In the shared macOS VM the project folder is a virtiofs share, where every
SQLite commit costs several small writes through the host. There the core
opens the database on the VM's own disk (`/persist/run-history/<project>`,
which only that project's core sees, at `/run/tsugumi/history`) and keeps
`.tsugumi/runs.sqlite` as the project's copy. Everything the database names
(logs, values, pictures, receipts, artifacts) stays in
`.tsugumi`. Elsewhere (native Linux, a core on the Mac itself) the database
is `.tsugumi/runs.sqlite`, with no copy: one code path, where the folder is
chosen when the history opens (`tsugumid --history-dir`,
[history_copy.hh](../../tsugumid/runtime/src/history_copy.hh)).

The copy is a consistent snapshot (`VACUUM INTO` a file beside it, synced,
then renamed over it) written when a run ends, about every 30 s while the
database changes, after a deletion, and when the environment stops; then the
database's folder records that the copy matches it. It is a plain rollback
journal database that nothing opens while the core runs: the UIs and the
Agent read history only through the core. Commits keep their sync level on
the VM's disk: a remote job is released only after its record committed with
`synchronous=FULL` there.

Each copy holds a new mark (`history_copies`) that the database holds too, so
a database that holds the copy's newest mark is that copy or newer. Before
the stores are checked (so a check or a move aside sees the newest history),
a database that holds the mark but stopped without its last copy (a crash)
becomes the project's copy. When the history opens, a database that does not
hold the copy's newest mark is replaced by the copy: the project came from
elsewhere (another Mac, a native start, which clears the marks, a restored
folder), and the project folder is what the person moves and keeps. Without a
copy (a new project, or history moved aside) the database starts empty. The
check of committed file ends below runs on the database that opens, after
this choice, so it never trims what that database lists. A VM disk lost
after a crash loses the commits since the last copy; the files they named are
then unpublished tails and are trimmed.

## Opening old project state

Under the project lock, the core checks both database layouts before replaying
document transactions, cleaning history files or opening either writer. An
unreadable or damaged database reports an open error. A readable database
with an obsolete schema blocks opening until a person chooses **Move Aside
and Open** on the Mac or Web project page, or runs
`tsugumi state move-aside --project FOLDER`. The ordinary
`tsugumi state --project FOLDER` attempts to open the project and reports the
available action. An external Agent can see the block when opening a project.

Histories that assigned decimal run numbers use the old layout. Moving those
histories aside leaves Git notes intact. An old number cannot select a new
run. Each new run uses its own UUID.

The core archives the affected units together in one
`.tsugumi/old-YYYYMMDDTHHMMSSZ/` directory. The time is UTC and a numeric
suffix distinguishes moves in the same second. Each database includes its
WAL, SHM and rollback journal when present.

- **Runs** owns `runs.sqlite`, `runs/` (including logs, pictures, diagnostics
  and values), `artifacts/`, `artifact-invocations/`,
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
stays behind. A resident worker (`reuseWorker`) is part of its run and keeps
its working directory as [worker state](../CardGuide.md#worker-state) between
the run's calls; the runtime erases it when the run ends, and a core that
starts erases what an earlier process left.

Scratch is one call's working paper, not a result. Writing to a host folder
(`grants.hostPaths`) is a [side effect](../CardGuide.md#side-effects) the
person manages. Reruns use the recorded inputs in history, never an earlier
run's scratch or workers.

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
unfinished invocation as `failed` with failure kind `interrupted`. A run that
ends while an invocation's final record could not be written keeps that
invocation the same way, as `failed` with `persistence_failed`: what ran
matters to the trial, so it stays. It makes a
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
