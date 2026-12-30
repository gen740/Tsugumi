# Using it from Codex

Codex can open a Tsugumi project, make and edit Cards, run them and read the results through Tsugumi's MCP server (`tsugumi mcp`). The server is the `tsugumi` command inside the Mac app, so nothing else needs to be installed or built. The work shows in the app as it happens: Cards Codex saves change on the Canvas, runs show their progress, and the thrush flies next to the Card Codex is working on.

The same server is what the Claude Code plugin starts ([Using it from Claude Code](claude-code.md)); everything on this page about the host and the app holds for both.

To connect to a Linux host from either Codex on that host or your Mac, see [Using Tsugumi over HTTP](mcp-http.md).

## Setup

Register the command of the app you use with Codex:

```bash
codex mcp add tsugumi -- "/Applications/Tsugumi.app/Contents/Helpers/tsugumi" mcp
```

For Tsugumi Dev, use `/Applications/Tsugumi Dev.app/Contents/Helpers/tsugumi`. **Settings → External Connections → Use from Codex / Claude Code** in the app shows this command with the path of the app you have open, and copies it.

`codex mcp list` shows the registered server. `codex mcp remove tsugumi` removes it.

Codex asks before each call of an MCP tool unless you allow the server's tools. For `codex exec`, which cannot ask, allow them in `~/.codex/config.toml`:

```toml
[mcp_servers.tsugumi]
default_tools_approval_mode = "approve"
```

## Reviewing MCP writes

To review writes while allowing reads, set `default_tools_approval_mode = "writes"` in the server section above. Tsugumi marks `read`, `project_inspect`, `run_status`, project and worker listings, and the listed conversation and decision queries as read-only. Opening a project can create it, and closing one can stop its environment. Both count as writes.

MCP annotations apply to the whole tool. The `tools` entry can delete history, so even a history lookup through it can prompt. Runs and shell commands can change files or interact with external services. Annotations inform the client's approval policy. Tsugumi still checks Card permissions.

## Registering a remote worker

Local `tsugumi mcp` exposes two tools without opening a project. **Worker settings affect all projects on this host.** The MCP client controls approval. With the automatic approval setting above, a call can replace an existing worker without another prompt. Keep approval enabled for `tsugumi_worker_put` if you want to review each change.

1. Ask Codex to call `tsugumi_workers`. It returns the host public key and cached remote registrations. This does not check connectivity.
2. Authorize that host public key on the worker. Obtain the worker's `ed25519:` SPKI public key through a trusted channel.
3. Ask Codex to call `tsugumi_worker_put` with the service `id`, display `name`, `endpoint` (such as `tls://compute.example:8765`) and `worker_public_key`. Reuse the existing ID to update its address. The host verifies the pinned TLS connection and probes the worker before saving. A failed probe leaves the previous registration intact. A worker marked `outdated` needs a compatible build and another verification before it can run jobs.

These tools do not start remote daemons, modify the worker's authorized keys or change a project's execution selection. They are unavailable over MCP HTTP.

## Opening a project

Ask Codex to work on a Tsugumi project folder (a folder with `tsugumi.json`). It calls the `tsugumi_open` tool with the folder before working; `create: true` makes a new project in a folder that does not exist yet. The first `tsugumi_open` returns the rules for the other tools.

- `tsugumi_open` reaches the app's own host: the same state folder, startup lock, shared VM, settings and recent projects as the app (`~/Library/Application Support/Tsugumi`, or `Tsugumi-dev` for Tsugumi Dev). The command reads which app it is in from the app's `Info.plist`; Codex passes no option for it.
- When the app is open, a window that shows the project, or one on Home, shows it. When no window is free, the command opens the app with the project in a new window, behind the app you are using.
- When the app is closed, the command starts the host as the app would (`tsugumi-hostd --ensure`). The host keeps running after Codex ends; opening the app later connects to it.

## Trying one Card

Read the current revision with `project_inspect`. The following calls use revision 42 and input recorded for `fit_model`. Replace the example UUID with the full `run_id` from the run history. Connected inputs require compatible retained values, including any referenced Artifacts.

To run the current Card once, call `run` with these arguments.

```json
{"base_rev":"42","mode":"experiment","card":"fit_model","from_run":"b8f65325-3c3c-4415-bd77-0bea910f4b27","propagate":false}
```

The selected Code Card runs fresh and stops there by default. With no incoming wires it ignores `from_run` and `invocation` and can run immediately, even on a new project. Otherwise `from_run` defaults to the latest Run for that Card and `invocation` to the last completed invocation. Set `propagate` to true to continue downstream where the required inputs are available.

For a short calculation on saved inputs, call `tools`. Omit `action` to see the family's argument schemas.

```json
{"family":"runs","action":"probe","arguments":{"base_rev":"42","card":"fit_model","run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","script":"input_json events"}}
```

Every Code Card uses the same Bash interface. The Worker prepares Bash, coreutils and flatc with the project's locked nixpkgs. Add commands by package attribute path in `pkgs`. For example, this counts rows in an input Artifact.

```json
{"family":"runs","action":"probe","arguments":{"base_rev":"42","card":"fit_model","run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","pkgs":["python3"],"script":"python3 -c 'import csv,sys; print(sum(1 for _ in csv.DictReader(open(sys.argv[1]))))' \"$TSUGUMI_INPUTS/events/artifacts/0/events.csv\""}}
```

- `input_json events` decodes the FlatBuffer. Its original bytes and schema are `$TSUGUMI_INPUTS/events/value.bin` and `schema.bfbs` in the same directory. Each line of `artifact-paths.txt` identifies a read-only Artifact by field path, starting with `artifacts/0`.
- `$TSUGUMI_PARAMS` names a JSON file with the **current** Card parameters. The script runs independently of the Card's implementation, SDK and declared tools. It has fresh scratch and no Card grants or secrets. Scripts and saved inputs travel with the invocation and stay out of the Nix derivation.
- A probe returns diagnostics directly. It leaves the project, Run history and downstream Cards unchanged. Use `project_shell` for edits to project files. Keep secrets out of scripts. Limits are 64 KiB of Bash, up to 60 seconds of execution and 256 KiB of combined output. `show_png plot.png` includes a plot up to 128 KiB in this budget.

## Assigning a helper

Use a separate MCP connection per helper. On the first `tsugumi_open` of an existing project, pass all three lists.

```json
{"folder":"/path/to/project","browser":false,"scope":{"read_cards":["fit_model"],"write_cards":["fit_model"],"run_cards":["fit_model"]}}
```

The session can also read upstream dependencies. The write and execution lists name exact paths, including paths such as `models/fit`. A probe requires both read and execution access. A propagating Run needs execution access to all targets. Project changes are shared and still use revision checks. A helper cannot change its assignment, open another project, use the project shell or manage Workers. These limits apply to this MCP connection. They do not restrict other clients or the agent's own filesystem tools.

## Pinning public data on a Worker

In the parent session, call `tools` with family `sdk`, action `prefetch` and an authorized Worker ID (or `local`) and public HTTPS URLs. Use URLs without credentials. The app asks for approval before starting downloads and again before retrying failures. After approval, repeat the same call. The selected Worker uses Nix to fetch the files directly into its build store.

```json
{"family":"sdk","action":"prefetch","arguments":{"worker":"ttl","urls":["https://example.org/001.fits.gz","https://example.org/002.fits.gz"],"concurrency":4}}
```

Poll with `worker` and the returned `job_id`. The counts are `total`, `completed` (including failures) and `failed`. Page through entries with `offset` and `limit`. After completion use `retry_failed:true` to keep successful pins and retry failed URLs. For a fully successful batch, export all entries in URL order with one call.

```json
{"family":"sdk","action":"prefetch","arguments":{"worker":"ttl","job_id":"…","base_rev":"42","manifest":"definitions/fit_model/src/observations.json"}}
```

The destination must be a new JSON file. Read each entry with `pkgs.fetchurl { inherit (pin) url name hash; }`. Preserve the exact name for Nix store reuse. A batch accepts up to 50,000 URLs, 8 MiB of URL-list JSON and 1–16 concurrent downloads. Split manifests larger than 8 MiB. Job metadata is temporary and can expire on restart or as newer jobs finish. The Worker retains at most eight jobs. A saved manifest lets Nix fetch missing store paths again. See the [manage-research-data skill](../hostd/agent/Shared/research-skills/manage-research-data.md) for a `linkFarm` example and guidance on provenance.

## What shows in the app

- Saves Codex makes change the Canvas of the window showing the project, and the thrush moves to the Card being worked on.
- Runs Codex starts appear in the run list and on the Canvas with their progress, as runs you start yourself.
- Cards run in the app's shared Linux VM, as when you run them in the app.
- A Tsugumi model key is not needed: Codex uses its own model.

Codex's own file and shell tools, and their permissions, belong to Codex.

## Checking it from a shell

The same command runs one tool at a time, as the external principal Codex uses ([From a shell](claude-code.md#from-a-shell)):

```bash
"/Applications/Tsugumi.app/Contents/Helpers/tsugumi" project inspect --project <folder>
```

## Waiting for a Run

Keep the Run ID returned by `run`. Use `run_status` with that ID to check the result, including after reconnecting. [Tasks and Events](design/Agent.md#tasks-and-events) are optional. The client decides whether a notification starts a new turn. When no listener is active, copy the Draft or comment request into the client.
