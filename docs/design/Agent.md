# External Agents over MCP

The MCP client owns the conversation, choice of model, authentication, context limits and scheduling. Tsugumi owns the project, tool policy, permission decisions, Runs and evidence. The Mac, Web and Qt clients show recent MCP activity and let a person resolve pending decisions. The scripted demo guide works without a model.

Connect [Codex](../codex.md), [Claude Code](../claude-code.md) or an [HTTP client](../mcp-http.md). The same project operations are available from [the CLI](../claude-code.md#from-a-shell).

## Tools and the RPC

1. `tsugumi_open` registers or opens the project. Read the working rules returned on the first open. A client can pass `browser: false` to avoid opening a browser.
2. `project_inspect` returns the current revision. Use `read` for definitions, saved evidence and reference pages. Use `tools` to discover actions by family. The catalog in `hostd/agent/Shared/agent.json` limits the project operations reachable through MCP.
3. Use the current `base_rev` for edits and runs. On a conflict inspect the new revision before deciding how to proceed. A Run uses its accepted revision throughout. Later saves affect subsequent Runs.
4. Check the Run outcome, invocation and actual recorded values. Cite the full Run ID and relevant read paths. Use `tsugumi_close` when done.

`cli/src/mcp.cc` handles client requests. The CLI calls `tsugumi-hostd` under the external principal. The Agent socket carries tool calls, events and decisions. The Host socket serves human operations. Both UIs and external tools use the same core document and scheduler. The host assigns a call ID during dispatch. An identical request in the same session reuses the ID while approval is pending or granted. After completion, repeating the request starts a new operation.

## Tasks and Events

Use stdio for the per-request extension protocol. The authenticated HTTP endpoint uses session initialization and supports the 2025-11-25 Task methods and event polling.

The optional protocol methods in `cli/src/mcp_runs.cc` use the same tool policy as ordinary calls. The catalog has no second set of task tools.

| Connection | Run as a Task | Completion |
| --- | --- | --- |
| [MCP 2025-11-25](https://modelcontextprotocol.io/specification/2025-11-25/basic/utilities/tasks) | Check `capabilities.tasks` and `execution.taskSupport` on `run`. Include `task: {}` in `tools/call` params. | `tasks/get` reads status. `tasks/result` waits for the tool result. |
| [Tasks extension](https://modelcontextprotocol.io/extensions/tasks/overview) | Discover `io.modelcontextprotocol/tasks` with `server/discover`. Supply `io.modelcontextprotocol/protocolVersion` set to `2026-07-28` and `io.modelcontextprotocol/clientCapabilities.extensions` with the Tasks extension in request `_meta`. | For `resultType: "task"` keep `taskId` and poll `tasks/get`. Read the embedded result when complete. |
| Ordinary tool calls | Call `run` without task augmentation. | Keep the Run ID and call `run_status`. |

Only `run` starts a Task. Acceptance occurs once. An accepted Task includes the Run UUID in `_meta["io.tsugumi/runId"]`. A synchronous error or decision request can return an ordinary tool result. If saving the handle fails, the accepted Run is returned directly. Check the response before trying again.

A Task represents the tool call. A completed call can report a failed experiment. Check the Run's `state` and records before drawing conclusions. `tasks/cancel` requests cancellation of the Run. Cancelling an RPC wait, closing the project or disconnecting the client leaves the Run alone.

The owner of a handle is the open project, HTTP grant where applicable and helper session if scoped. A private file under `mcp-tasks/` in the local state directory maps the opaque handle to a Run ID. No task timeout is imposed. Retrieving a result requires access to the underlying Run record. An unrestricted session can reconnect to the same project and grant. A fresh helper has its own scope and identity.

### Events

Discover [MCP Events](https://modelcontextprotocol.io/extensions/events/overview) via `events/list`. Both transports support `events/poll`. Local stdio also supports `events/stream`. HTTP clients should poll. There is no webhook registration.

| Event | Arguments | Data |
| --- | --- | --- |
| `tsugumi.run.finished` | `{"run_id":"<full Run UUID>"}` | `run_id`, terminal `state` and `read_path` |
| `tsugumi.handoff.requested` | `{}` | `kind` (`draft` or `comments`) and the selected `cards` |

Subscribe with `cursor: null` to start at the current head. For example, send these `events/poll` parameters before requesting work in the UI.

```json
{"name":"tsugumi.handoff.requested","arguments":{},"cursor":null}
```

Persist the returned cursor for that subscription. Pass it back on the next poll, poll immediately if `hasMore` is true and refresh from the project if `truncated` is true. Deduplicate by `eventId`. The host retains the latest 64 handoffs per project. The terminal Run record supplies replay of its single completion.

A stream starts with `notifications/events/active`. Persist cursors from that notification, heartbeats and delivered events. Use `notifications/cancelled` with the stream request ID to stop listening. A Run stream ends after the terminal transition. Check `run_status` immediately after establishing the subscription to catch a Run that already finished. A client decides whether an event starts a new turn.

## Generating Cards from Drafts

The person selects Drafts and previews a request. Copy transfers the text to the clipboard. Notify records a handoff for connected or resuming MCP clients. Neither action edits the project or starts a Run. A receiving client reads the current Draft descriptions, settings and wires before proposing or applying changes.

## Generating Cards from comments

A comments handoff names Card paths. Read unresolved comments from the current project, check for concurrent edits and save using the current revision. A handoff grants no additional permissions. Scoped helpers cannot subscribe to project handoffs.

## Helpers and Skills

The client can delegate independent work over separate connections. Bind a helper on its first `tsugumi_open` with `scope` containing `read_cards`, `write_cards` and `run_cards`. See [the helper guide](../../hostd/agent/Shared/helpers-skill.md). Each helper can inspect dependencies, edit its assigned Cards and run permitted single-Card experiments. Refresh `tools/list` after opening a scoped session. The coordinator handles file transfers, shell commands and approval checks.

`read` with `reference:start.md` lists bundled guidance. The main session's `project_inspect` reports whether the person trusts project Skills. External clients choose how to use those instructions. Skill folder settings preview local metadata. They grant no new filesystem access over MCP.

## Commands in the project environment

When offered, `project_shell` runs in the project's VM environment. Its writable workspace is staged. A successful command saves validated source changes against the expected revision. A large response can include a `result:` path to page through the saved output. For an isolated experiment on saved inputs use `runs / probe`. See [the permission boundary](security.md#the-agents-permission-boundary).

## What waits for the person

A call requiring approval returns `decision_required` and status arguments. Explain the operation and wait. Use `agent_decision_list` to check the decision and retry the same request only after approval. Only the authenticated human side can decide. MCP tool annotations are hints to the client. They never substitute for host permission checks.
