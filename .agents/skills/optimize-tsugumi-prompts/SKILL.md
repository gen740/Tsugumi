---
name: optimize-tsugumi-prompts
description: Audit Tsugumi Agent instructions, built-in skills, and tool descriptions against the active client and role. Use for prompt changes, tool discovery, and replay evaluation.
---

# Check what the model receives

Trace one request from the caller to the first incorrect decision. Identify the client, role, tool list, arguments, result and expected project state. Check the current source before using these pointers. Fix reproducible contract errors in code and tests. Use model trials for decisions that depend on wording.

## Choose one source

Paths below are relative to `hostd/agent/Shared/` unless specified.

| Audience | Source |
| --- | --- |
| Chat and external MCP | `system-prompt.md` above the shared MCP marker. The first `tsugumi_open` prepends `mcp-transport.md` to this section. |
| Chat only | The rest of `system-prompt.md`. Check role-specific instructions and tool filtering in `hostd/agent/src/`. |
| Guide, demo or Draft | `guide-prompt.md`, `demo-skill.md`, or `agent.json` request text. |
| Tool users | Check `agent.json` core, families and scoped lists, `tool-schemas/`, `protocol/*.fbs` and overrides in `hostd/agent/src/catalog.cc`. Prefer actions in an existing family for occasional tasks with compatible permissions. |
| Research workflow | `research-skills/<name>.md` with a name and description. Check bundling in `hostd/cmake/agent-resources.cmake`. Use `read` with `reference:<name>.md` for on-demand details. |
| One project | Its `skills/<name>/SKILL.md`, selected with `$name` in chat. |
| SDK authors | `docs/CardGuide.md` and pinned demos. The public `read` paths are `demo:` and `demo:<path>`. |
| Developers of this repository | `.agents/skills/<name>/SKILL.md`. |

Keep shared text brief. State what an operation needs, returns and changes. Put examples in the relevant skill or reference. Check overlapping instructions for conflicting defaults, permissions and claims about side effects.

## Verify the change

1. Run `python3 hostd/agent/Shared/generate.py` and its `--check` mode for the generated Swift subset and CLI instructions. Regenerate protocol docs with `python3 protocol/generate_docs.py` after RPC edits. Rebuild the affected binaries.
2. Inspect `tsugumi call ToolCatalogRequest '{}'` from the rebuilt CLI and host. Compare the actual client's `tools/list`, then request each changed family with `tools({"family":"runs"})` or its equivalent. Exercise a valid call and an unavailable action for the relevant role. Use a disposable project for writes.
3. Refresh `tests/fixtures/agent-tools.json` from the main Agent catalog if it changed. Keep `name`, `description` and decoded `input_schema_json` as `inputSchema`. Run `python3 -m unittest discover -s tests/prompt`. This replay uses a snapshot and cannot verify live behavior.
4. For wording changes, compare the failing task and one control in fresh conversations with the same model, effort, starting state and tools. For skill discovery, check explicit selection, a natural request and a near miss. Verify the actual state and forbidden side effects before comparing calls, retries and token use. Report which clients were tested and avoid inferring rates from a single trial.

## Optional inspection experiment

`tests/prompt/inspect_probe.py` uses one signed-in Codex CLI turn per invocation with a read-only MCP fixture. Check the script for current defaults. Use `--prompt` to compare a saved baseline and the working tree. The `concept` case asks whether a Draft can run. It should answer without tools. The `project` case needs a successful `read` of `definitions/initial/params.nix` and the value 43. `project_inspect` alone cannot supply this literal. Review the reply and unclassified items for `needs_review`. Check failures and invalid trials separately.
