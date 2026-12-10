# Start Tsugumi with a coding agent

Use this guide when a person asks you to set up Tsugumi and run a first example. The goal is a project they can open and a result they can check. Use the bundled **Data to report** demo as the source of two Cards. It generates its own sales data.

## Connect to Tsugumi

1. If `tsugumi_open` is already available, go straight to the project. Otherwise check for the installed Mac app and the `tsugumi` command before installing anything.
2. If needed, follow the [installation guide](INSTALL.md) for the person's platform. On an Apple silicon Mac with macOS 26 or later, open the app once to register its host. On Linux, use the command with Nix. On Windows, work inside WSL2 with Nix and use Linux paths. Your own model handles this session, so skip Tsugumi's optional model sign-in.
3. Register the local MCP server in the client you are using. For the Mac app, follow [Codex](codex.md#setup) or [Claude Code](claude-code.md#setup). For a command-line installation, use the absolute path of the installed `tsugumi` executable with the argument `mcp`. Run the client in the same environment as the command.
4. If the client needs to reconnect, tell the person exactly how to do that and ask them to paste the same request again. Once `tsugumi_open` is available, continue below.

## Make a small Workflow

1. Choose a new folder named `Tsugumi-first-run` in the person's workspace. If it exists, choose a fresh name. Call `tsugumi_open` with its absolute `folder` and `create: true`. Follow the returned working rules.
2. Inspect the project and read `reference:start.md` with the Tsugumi `read` tool. Read `demo:en/report/tsugumi.json` for the original wiring.
3. Keep the project's Trigger. If it has none, copy `start` from the demo. Copy `generate` and `aggregate` using the project family's `copy` action with `source: "demo"` and `demo: "en/report"`. Reserve each destination ID with `card_id` and use the current revision for each save.
4. Connect the Trigger's output to `generate.start`, then `generate.csv` to `aggregate.csv`. Use the actual IDs and port names from the project. Arrange the Cards and validate the Workflow.

## Run and check the result

1. Call `run` in `workflow` mode and follow `run_status` to completion. The first build can take several minutes.
2. Read the recorded output of `aggregate` at `run:<run_id>/<aggregate_id>`. Compare `summary.rows` with the `rows` parameter of `generate`. Check that the regional revenues sum to `summary.revenue`.
3. Give the person the project folder, run ID, row count and total revenue. Point them to the aggregate Card’s **Ports** tab and its recorded `summary` output. Suggest changing the seed in `generate` and running from the Trigger again to compare totals.
4. If the run fails, inspect the failing Card's log at `run:<run_id>/<card_id>.log`. Report the failing step and what is needed to proceed. Only quote values you verified in the run.
