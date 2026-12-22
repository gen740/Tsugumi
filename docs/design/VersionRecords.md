# Version storage and recovery

The project core stores language-neutral Git records. The host renders their summaries for the requesting client. See [Versions](../Versions.md) for version selection and the files included in a version.

## The results of runs

When a run ends, the core adds it to the commit's FlatBuffers note in
`refs/notes/tsugumi`. A run entry holds its ID, terminal state, end time,
duration and structured facts. The facts include the starting Card,
propagation and saved-input flags, invocation counts, failure kinds and
Cards that never ran. Values, failure details and logs stay in [run history](RunStorage.md#history-storage).

The core writes ordinary Git commit messages and exposes typed version facts
over Project RPC. User and imported demo messages remain opaque text.

The host service (`tsugumi-hostd`) turns these records into Japanese or English on each request, so the same saved commit and run can be read in either language later. The Mac app and Web UI use `HostVersionGraphRequest`; the Agent uses the same host presentation logic. For example, a run can read `whole: load, bands ×3, rgb` or `全体: load、bands ×3、rgb`. No model is used for this presentation.

- **Scope**. A `whole` run follows a root Trigger downstream with no saved inputs or reused outputs. Its outcome is recorded separately. Other starts show `from <Card>` or `only <Card>`. The `saved_inputs` flag covers actual reuse, including a leaf Card's output. When a Card starts on saved inputs, `input_run` and `input_invocation` identify the exact source.
- **Cards that ran**: the Cards actually invoked. One invoked several times gets `×count`. The trigger of a whole run is not included.
- **Failed**: the Cards that failed and the kind of failure (the kind of `Failure`). The failure's text and logs are not put in git; see them in the run's record.
- **Not run**: Cards not invoked because something upstream failed or stopped.
- The host displays at most six Cards per list and the remaining count. The stored record retains every Card.

## Version notes

A version's note is its change record. The project core compares the full version tree with its first parent, without a model. It lists Cards added or removed and changes to their definitions, source, parameters and wiring, as neutral kinds of change. The host renders these facts in the requesting app's language. Workflow settings are listed separately. The host shows at most six entries and the remaining count; the record keeps all entries. It contains no source text or parameter values. All files under a Card's `src/` count as source inputs, including assets. Changes to `layout.bin` and files under `data/` are excluded.

The project RPC returns typed commit, run and change facts. Its binary Git note format stays private to the project daemon; the host formats the public facts for both clients and tools. The clients request the note when a version is hovered or selected, and display the returned text. No model is called, so several versions can be browsed freely.

The core stores the language-neutral record in `refs/notes/tsugumi-record`: added and removed Card IDs, changed Card IDs with change kinds, and whether Workflow settings changed. It contains no sentence templates.

To learn what a change did in more detail, ask the Agent. It reads the definition changes with `versions / diff`. The diff covers `tsugumi.json` and regular text files anywhere in a Card definition. Files in `data/`, CSV files, symbolic links, files over 1 MiB and files with a NUL byte in the first 8 KiB are excluded. `layout.bin` is also excluded. Long diffs are cut (4,000 bytes per file, 12,000 in all). Parameter values and values written in code are included.

### Finding a past trial

For a question such as “Did the peak disappear when I changed the background correction?”, the person or Agent chooses the trials and interprets the observations. MCP exposes the recorded evidence.

1. Use `versions / graph` to locate the changed Card and its commits. Check the actual change with `versions / diff`. If the relevant Runs are already known, go straight to their records.
2. Pick the Run IDs for the conditions in question. Multiple Runs may share one commit. The graph gives each Run's outcome and, when available, its `whole` and `saved_inputs` facts. `runs / history` can also list Runs for a Card.
3. Find the invocation of the Card that measured the peak with `runs / invocations`. Read `run:<id>/<card>#<n>` for each Run and inspect the values or the relevant `artifact:<id>/<member>`. Check the units, inputs and recorded checks before drawing a conclusion.

The record uses each value's own schema. Identical bytes can have different meanings under different schemas. If `summary.outputs_sent` lists a port whose recording was deleted, the port carried a value and that value is now unknown. Cite the specific invocations and explain any gaps.

## Working-tree status

Version Graph compares the version-selected files with HEAD to report dirty
state. It compares blob identities and paths without writing Git objects.

## Checkout journal and recovery

A checkout requires a saved, idle project. The core prepares and validates a
preview of the destination tree before replacing live project files. It
preserves the affected roots, Git index, HEAD and branch target in checkout
scratch. It writes a durable intent to `.tsugumi/checkout.bin` before the
first live rename and clears it after the checkout commits.

On startup the core recovers a pending checkout before opening the project
document. It restores the original roots, index, HEAD and branch target.
Recovery can repeat if it is interrupted. Startup reports damaged or missing
recovery data instead of opening a partially replaced document.

The checkout intent uses the document database's operation receipt to decide
whether the live tree or the saved original is authoritative. If that database
has an old schema, the core moves `checkout.bin` and its `checkout-XXXXXX`
trees with the database and staged document files when the person chooses
[Move Aside and Open](RunStorage.md#opening-old-project-state). A runs-only
move preserves the document transaction and its normal recovery.
