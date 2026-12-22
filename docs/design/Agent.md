# Agent service

The Agent runs in its own process, `tsugumi-agentd`, which hostd starts, supervises and starts again ([The Agent process](#the-agent-process)). It owns conversations, model connections and turns; hostd keeps the listeners, project tools, approvals, settings and keys. See [permissions and data](security.md#7-the-models-api-keys-agent) and the [workbench controls](../Usage.md#working-with-the-agent).

## The Agent process

hostd starts `tsugumi-agentd` from its own folder (`TSUGUMI_AGENTD` names another) with one end of a socket pair, the private link of `protocol/agent_link.fbs`. Each side calls the other's methods, concurrently and cancellably; a call names a method and carries JSON, or a whole Agent RPC frame.

- **In the Agent process:** conversation files and their project locks, turns and helpers, the model loop and provider streaming, Skill reading, the conversation's side of tool calls (roles, receipts, call IDs, delegation) and the run wakes.
- **In hostd:** the Agent and Host listeners, which relay Agent RPC to the Agent process as whole frames; project tools, approvals, helpers' Card scopes and file staging; settings, keys and OAuth (the Agent asks for a provider configuration and, for a ChatGPT account, for a fresh token); project registration and environments.
- **Supervision:** hostd starts the Agent process with its services and again on the next call after it has gone away. A turn that was running when it went away is interrupted in its conversation file and resumable; the conversation is unavailable only until the next call starts the process again. hostd stopping closes the link: the Agent process ends its turns and exits, and hostd ends it if it does not within 30 seconds.
- **Locks:** neither side waits for the other while holding its state gate in a way the other could wait back on: the host's handlers for the Agent never call the Agent while holding the host's gate, and host events for a conversation (decisions) reach the Agent asynchronously.

## Conversation files

Each conversation is one append-only JSONL file: `.tsugumi/sessions/<id>.jsonl` in its project (under `.tsugumi/agent.lock`), or `sessions/<id>.jsonl` in hostd's state folder for Home. The first line names the conversation, its project, role and owner. Every later line is one record: a change to the messages (only the messages after the unchanged prefix), the title, a turn, a tool receipt, a helper and its messages, a delegation reservation, the model binding, usage, a call ID counter, or a presentation event. Changes that belong together, such as a turn's start with its message and model binding, are one line holding an array of records, so a crash keeps all of them or none. Records are written and fsynced before the step that depends on them; events are written without waiting for the disk.

Opening a conversation replays its lines. A last line without its newline is an append that did not finish and is cut off; any other unreadable line makes the conversation unavailable and is never skipped. A turn that was running when its writer stopped becomes interrupted. A tool call's receipt is written as `sent` before the host dispatches it and `completed` with its result after, a failure of any kind included: the failure is the call's result, the model sees its kind and cause, and the turn continues. Only a failure whose outcome is unknown leaves the receipt `sent`. A call whose receipt stays `sent` is never dispatched again on its own; when a later turn finds it without a result, its result states that no result was recorded and names its `op_id`. Replaced messages, such as those removed by compaction, stay readable in the archive that the replay rebuilds.

## Commands in the project environment

Helpers have separate scratch and command/output directories, including unscoped helpers. A parent can hand a file to a helper by saving it in a Card included in that helper's `read_cards`; scratch is not shared. Cancelling before the durable save intent discards staged changes; once the journal intent is durable, recovery completes the atomic save.

Use `project_copy` to transfer an explicit list of `{from,to}` files from an attached folder, another Card or the caller's private scratch into Card sources. The host moves bytes through the normal save; the model receives only paths, sizes and SHA-256 hashes. Attached sources must be folders the person attached, Card sources need read scope, and destinations need write scope (helpers' exact sets apply). Links and traversal are refused. Copy and shell saves stream file bytes through private durable staging files and the normal journal; file contents do not cross the RPC frame or require a whole-file buffer. Document JSON remains limited to 8 MiB and the source manifest to 10,000 entries. For larger data, keep the folder attached and let a Card read it with a named `grants.hostPaths` entry, after approval.

`read` reads the first 1 MiB of a project file or an attached file (by its absolute path) and gives the model up to 16 KiB of its lines from `offset`, with the next offset when more follow; images come back as images, other binary files as their size. A 200 MB attached file reads only that first page; `project_shell` reaches the rest. Use the `project` family's `copy` to move large files.

`project_shell` needs no decision: it runs only in the shared VM (other
environments do not offer it). `tsugumi-vmd` runs the command with bash as
the project's shell user, a second non-root user of the project that cannot
open the core's RPC socket, broker capability, run history or run scratch,
with the VM's environment for a project. It has no sandbox of its own, by
design: the Agent is isolated inside the VM, which is the isolation boundary
between the Agent and the Mac, and within the VM the per-project users, file
permissions and the nix-daemon's rules protect the rest, so a second layer
inside the VM is not needed
([security](security.md#the-agents-permission-boundary)). It runs in a
staged project-shaped working directory: a copy of the scoped Card files,
with attached folders linked at `attached/<SHA-256(folder path)[0:16]>/` and
private `scratch/`, which persists for the conversation or helper. The
project's data, the files `trackedPaths` in `tsugumi.json` lists outside
`definitions/`, `externals/` and `.tsugumi/`, appear at their own paths as
read-only copies (APFS clones on the Mac) and are never saved back; `read`
reads them from the project folder too. Writing,
deleting and moving files is done with the command itself: when it exits 0,
its changes are saved atomically. Changes to sources alone go through the
source transfer; when a command also changes a structural file
(`tsugumi.json`, a Card's `_card.json`, `README.md`, `_comments.json`,
`_inputs.fbs`, `_outputs.fbs`) or creates a Card, every change is one
project edit with each file's confirmed hash as its guard. A Card is deleted
with the `project` family's `delete_cards`; `layout.bin` is edited as its
JSON view with `edit`.

Commands not on PATH are run through Nix, for example
`nix shell nixpkgs#poppler_utils -c pdftotext file.pdf -`: the command uses
the VM's nix-daemon and `/nix/store` (`NIX_REMOTE=daemon`) and resolves
names and reaches the network as the VM does.

A successful, uncancelled command produces one validated save. Revision and
file hashes detect concurrent changes. A command has no time limit of its
own: it ends when it exits, or when the person or the turn cancels it
(its process group gets TERM, then KILL 250 ms later). A command that wants
a limit runs under `timeout` (coreutils is on PATH). Each returned stream
holds up to 256 KiB, keeping both ends when truncated. The model receives
both ends within a 60,000-byte JSON budget. Total sizes and `full_output_path` identify complete
`.stdout` and `.stderr` files under `.tsugumi/agent-files/`.

See the [RPC contract](Protocol.md#projectshell) and
[approval checks](security.md#the-agents-permission-boundary).

## Runs that end after the turn

A model turn's `run` result that is still active registers that run with its conversation and the turn that started it. Hostd watches it with `run_status` waits (`hostd/agent/src/run_wakes.cc`). When it ends, and the conversation's latest turn finished without a later turn from the person, hostd starts one continuation turn through the ordinary turn machinery. Its user message is a host note: the model reads the run id, its state and the failed Cards with their diagnostics' first line, and the presentation shows a `note` row (`run_ended`) instead of the text. A run ending while a turn runs waits for that turn to end. A stopped, failed or interrupted turn leaves the next step to the person, and a result showing the run's end (for example a wait in the same turn) means the Agent already saw it. Each run brings a conversation back at most once.

Only runs the Agent started in that conversation count; external tool calls (MCP clients) and the guide do not. `ConversationRunWakeRequest` (human only) turns it off for one conversation. The choice is a conversation-scoped host setting and `ConversationResult.run_wake` reports it. Watches live for the service's lifetime: after a host restart, a run that ends brings nothing back.

## Edits during a run

A run executes the document it was accepted with (`RunStatus.rev`, `execution_rev`, and the commit it records); saves made while it runs create new revisions that the next run uses. The core still reads one thing from the project folder after acceptance: each Card's definition directory (with the shared root `tsugumi.lock`) when the run first evaluates that Card. A save that changes those files for a Card in the active run's plan, or a Card whose Nix exports it reads, is refused (`busy`, naming the run and the Card) until the run ends. README, comments and `_card.json` are taken from the run's document, so they can change. A run's resident workers end with the run, so a save never reaches them.

## Choosing Claude's features by purpose

Tsugumi uses Claude's models and features by choosing the one that fits each job. Each row's "Where to check" is code and tests.

| Purpose | Feature used | Where to check |
| --- | --- | --- |
| Make, fix, run and check Cards | Tool use in the Messages API. The tools are generated from the RPC contract (`protocol/tsugumi.fbs`) for the explicit `requests` allow list in `hostd/agent/Shared/agent.json` | [Tools and the RPC](#tools-and-the-rpc), `hostd/agent/src/catalog.cc`, `tests/core/agent/` |
| A model sized to the job | Implementing Cards uses the model the user chooses (default `claude-sonnet-5-5`, with effort and, on models that offer it, Fast mode selectable). The guide's conversation and the summaries of the thinking of the bird on the Canvas use each provider's guide and summary models, visible settings (`agent.guideModel*`, `agent.summaryModel*`; by default `claude-haiku-5-5`, `gpt-6.1-sol` with an OpenAI key and `gpt-6.1-luna` on the ChatGPT plan) | [Connecting to models](#connecting-to-models), `modelOptions` in `hostd/agent/Shared/agent.json` |
| Judging from the figures a run makes (multimodal) | PNG and JPEG bytes in a tool's result, such as an image read from a kept artifact, reach the model as images. Views are live and not recorded, so a figure the model should read is saved as an artifact. The same in the app, the Web UI and the Claude Code plugin | `hostd/agent/src/tool_images.cc`, `cli/src/mcp.cc` |
| Implementing independent Drafts at the same time (subagents) | `delegate` starts tasks with depth/count capabilities and exact Card sets, and returns their reports and errors | [Splitting the work](#splitting-the-work-delegate), `tests/core/agent/project_rpc_test.cc` |
| Guiding through a fixed procedure (Skills) | The built-in Skill `$demo` (`hostd/agent/Shared/demo-skill.md`) guides through a demo, and Skills the user adds are loaded too | [Skills and conversations](#skills-and-conversations), [the guide](#the-thrush-chat-and-guide) |
| Showing work in progress | Tool arguments are received by streaming (`eager_input_streaming`), and the Card's code is shown on the Canvas as it is written | [The Agent on the Canvas](#the-agent-on-the-canvas), `hostd/agent/src/provider.cc` |
| Making long work faster and cheaper | Prompt caching on the system prompt and the tool definitions | `hostd/agent/src/provider.cc` |
| When up-to-date information is needed | The web search server tool (on by default; the user can turn it off) | [Web search](#web-search) |
| Working with outside agents (MCP) | The Claude Code plugin hands Tsugumi's tools over as an MCP server, and the work appears in the Web UI. A save that widens a Card's permissions waits for a person's approval | [Using it from Claude Code](../claude-code.md), `test_claude_code_plugin.py` |
| Guiding without an API key | A scripted guide that uses no model (`hostd/agent/Shared/guide-script.json`). Sends nothing anywhere and costs nothing | [The thrush's guide](#the-thrush-chat-and-guide) |

Besides Anthropic's Messages API, OpenAI's API and the ChatGPT plan are supported too ([Connecting to models](#connecting-to-models)).

## Connecting to models

The host-side `tsugumi-hostd` owns provider endpoints, revisioned settings and OAuth credentials. The clients keep settings screens, presentation snapshots and browser opening. hostd stores API keys in its owner-only store on every platform; clients save and remove them through it. Host RPC supplies settings get/update, secret-input provider set/status and sign-in begin/action/status; ordinary model selections contain no endpoint or credential. The app and the Web UI share one settings and ChatGPT account profile per host. Hostd validates OAuth, handles the callback and owns refresh and revocation. See [API keys and sign-in](security.md#7-the-models-api-keys-agent).

- Supports the Anthropic Messages API and the OpenAI Responses API, responding by streaming. OpenAI can be used with an API key or with the user's ChatGPT plan (Sign in with ChatGPT, the procedure for open-source tools) ([Security](security.md#the-chatgpt-plan-sign-in-with-chatgpt)).
- Each provider is a `ProviderId` (anthropic, openai, chatgpt, fixture); settings keep its name (`agent.provider`). Its endpoint is fixed, or the signed-in ChatGPT account's API resource; the local fixture is `http://127.0.0.1:<agent.fixturePort>` and serves one model, `fixture`. Every model is a setting the person sees: `agent.model*` for the chat, `agent.guideModel*` and `agent.summaryModel*` for the guide and the summaries. The reply token limit is one (32768, raised to the catalog's `largeOutputTokens` for xhigh and max effort); each request lowers it to the room its input leaves in the model's context window from the catalog ([Context and compaction](#context-and-compaction)).
- The chat's model menu chooses effort and Fast mode. hostd fetches and persists the model list from the provider; the effort levels and Fast mode offered for a model are only those confirmed in the provider's documentation (`modelOptions` in `hostd/agent/Shared/agent.json`). If nothing is chosen, these fields are not sent and the model's defaults apply.

## Tools and the RPC

The Agent and outside agents (MCP) read the same tool catalog, after pi's: a few general tools and the Tsugumi actions they cannot express. Always sent: `read` (a path: project file, attached file, `run:`, `run:<id>[/<card>[#<invocation>]][.log|.build]`, `artifact:<id>[/<member>]`, `demo:[<path>]`, `reference:<name>.md`, `result:<call id>`), `edit` (`path`, `old_string`, `new_string`; the match is the guard), `project_shell` (`command`), `project_inspect` (`sections`), `run`, `run_status`, `add_note` (`card`, `text`), `delegate` and `tools`. Everything else is a `tools` family action: `project` (validate, card_id, connect, copy, delete_cards, layout, snapshot, make_subgraph, reload, save), `runs` (history, invocations, plan, cancel, latest, value), `sdk` (input_types, output_types, evaluate_nix, dependencies, lock_update), `views`, `versions`, `maintenance` and `templates`. Tool descriptions say only what a tool does and what its arguments accept. `read`, `edit` and `run` resolve to the host operations behind them (`Catalog::ResolveCall`); a model calls only what it is offered, while outside clients may still name those operations. `layout.bin` reads as its JSON view, one member per line with the notes' text, and `edit` matches that same text. `add_note` records the target Card in its project layout so Arrange can reserve space beside it, under an id the host reserves.

A model reads a shaped view of each reply, while receipts and the clients keep the complete one (`hostd/agent/src/tool_views.cc`): `project_inspect` returns the chosen sections as objects (by default the Cards, wires, files, settings, notes with their related Card (the nearest Card when no relation is recorded), diagnostics and the last run; `layout` and `definitions` on request), never a JSON document inside a string; `read` returns text by lines; a save reports what changed, its diagnostics and the changed Cards' ports; recorded values appear decoded from their FlatBuffers schema as JSON, a run record showing the first 4 KiB of a longer value with the `read` path (`run:<id>/<card>#<n>/<side>/<port>`) that gives the whole value, indented, by lines; a still-running `run` or `run_status` names the `run_status` call that waits again (up to 1800 s); and a failed run lists up to five failed Cards with their failures and log tails. When more Cards failed, `failed_cards_more` counts the rest. The `tools` family `runs`, action `latest`, lists the latest invocation of every Card in that run. Detailed file formats are on demand in `read reference:project-files.md` (`hostd/agent/Shared/project-files.md`).

The chat composers (Mac and Web) take slash commands; typing `/` lists them with one line each. `/compact [focus]` compacts the conversation, `/run` uses the current mode and `/run workflow` or `/run experiment` selects the mode for one run, and `/model [name]` lists the models or switches this conversation to one, as the model menu does.

See the [RPC contract](Protocol.md) and [Agent permission boundary](security.md#the-agents-permission-boundary).

## Context and compaction

The runtime (`hostd/agent/src/runtime.cc`) follows opencode's and pi's compaction; every number in it names the constant it comes from.

- **Count.** A request's size is the provider's count for the last reply (its input, cache reads and writes included, plus its output) and, for the messages after it, characters / 4. Without a valid count (a restart, another model, a changed system prompt or tool list) everything is estimated.
- **When.** Before each model request, the conversation is compacted when that size reaches the context window less 15% of it or 16000 tokens, whichever is more (16000 only for windows of 32000 and more). The reply limit of every request is lowered to the room left, counting the estimated part 15% higher. With no known window, only the provider's refusal limits a request.
- **What stays.** The newest messages within 15000 tokens stay as they are, starting where no tool call is open; when everything is within that, the person's latest message after the first starts them, or nothing stays. The rest becomes one summary message. Manual compaction is available whenever no turn runs; a conversation with no messages is refused with that fact.
- **The summary.** The summary request is the request as it was sent plus the instruction from `hostd/agent/Shared/compaction-prompt.md` (an update when the conversation opens with a summary), so it reuses the provider's cache. When that does not fit, or the provider has just refused the conversation's size, the older messages go as one text transcript without tools, tool outputs cut to their first and last 1000 characters. A reply without the prompt's headings gets one reminder; a reply cut at its limit or calling a tool fails compaction, and errors pass through as they are.
- **Refusal.** A provider's context refusal before any output compacts once and resends; a second refusal ends the turn with `context_full` and the provider's message.
- **Records.** Replaced messages stay in the conversation's archive. Each tool result is sent at most 50 KiB (opencode's and pi's tool output limit), the same in every request; the whole result stays readable with `read result:<call id>`. Manual compaction (`Action.Compact`, the composer's `/compact`) carries the person's focus text (`ConversationActionRequest.focus`), which the summary instruction ends with as "Additional focus:" (pi's custom instructions).

## Web search

[Web search settings and data sent](security.md#web-search).

## Links to the evidence

[Follow evidence from chat](../RunHistory.md#follow-evidence-from-chat).

## Generating Cards from Drafts

[Generate from Drafts](../Usage.md#working-with-the-agent) after describing each step and connecting its wires.

## Generating Cards from comments

[Generate from comments](../Usage.md#working-with-the-agent) to apply a request to existing Cards; [Versions](../Versions.md#comments) records comment changes.

## Splitting the work (delegate)

Independent Drafts can be implemented by helper Agents.

In either UI’s Agent settings, choose whether to allow unscoped helpers. Unscoped helpers are off by default so each helper’s work has a boundary a person can follow. The parent supplies separate `read_cards`, `write_cards` and `run_cards` arrays of exact permanent Card paths (`outer/step` includes only that Card). Inspection, files, saves, runs, records and logs enforce those boundaries in hostd; a container does not grant its children. Cards wired upstream of an assigned Card, transitively and through nested projects' boundaries, are readable as well, never writable or runnable, so a helper can follow what goes into its Cards; downstream Cards stay out unless assigned. A helper’s new `card_id` reservation grants it all three access kinds. Helpers may add their own reserved Cards and edit wires whose endpoints are in their read/write sets and which touch a writable Card. Small changes use `edit`, an exact text replacement against the current document; larger ones a `project_shell` command, saved as one edit. The host preserves untouched document bytes. The canvas derives positions for Cards without saved coordinates. The `project` family's `connect`, `make_subgraph`, `layout` and `delete_cards` apply graph operations directly (`delete_cards` is the canvas's own selection delete, checked against the caller's `base_rev`); its `copy` moves files without reading their bytes into the model. The parent handles project-wide settings, layout edits, container-link changes and tools that cannot identify a Card. A helper may implement a Draft and rebind its wires in one save when all incident endpoints are assigned; otherwise the parent finishes that transaction.

Helper usage adds to the conversation’s usage. A shortened delegate result says so and identifies its full trace in the conversation’s existing helper records.

## The Agent on the Canvas

[Agent activity and Draw thoughts](../Usage.md#agent-activity).

`project / snapshot` returns the scope and a PNG of the full workflow in a presented macOS tab. The scope is the slash-separated path of the enclosing Cards, empty at the root. The UI draws the Canvas layers with a separate camera and composites each inline panel from its Dawn or WebKit capture or its recorded picture. Folded panels, separate windows and other parts of the workbench are outside the image. The request fails if a visible panel cannot be captured or no macOS Canvas is registered, including headless and Web-only sessions. Scoped helpers cannot take snapshots. Projects with custom Agent exclusions cannot return an image because the Host cannot redact paths from pixels.

## Skills and conversations

The conversation list reads conversation metadata for the selected project.
The Host Agent service supplies the chat presentation. `EventsRequest`
returns events after the client's sequence cursor and a presentation update
with changed row indices and the total row count. A cursor older than the
presentation baseline receives a reset with the complete row set.

Conversation reads and event observation never start a turn. The Agent service persists the operation in flight; interrupted conversations expose that operation and wait for an explicit **Resume** request or a new message. Tool receipt reconciliation remains the boundary against replaying an interrupted operation.

A Skill with front matter `scope: [read]`, `scope: [read, run]` or another inline list of `read`, `write`, `run` starts directly as a scoped helper. Choose it from a Card's **Run Skill** menu, or use `$name` in chat with selected Card references. One access prompt shows the Skill source and exact Card sets before the helper starts. No main Agent delegation is involved and this approval grants no project access. The Skill catalog reports an invalid declaration with its reason. A missing or invalid declaration cannot start a scoped helper; runtime instructions cannot add access. Run cancellation is limited to this helper's own runs, whose entire execution plan was checked against its run set.

The bundled `$review` reads permissions alongside their apparent uses, sources of nondeterminism, resident-worker state and the build/run boundary. `$rerun-compare` compares recorded results and can rerun the workflow when its entire plan is within scope, comparing output content by schema, digest or complete inline bytes; incomplete retained data remains unknown. They contain natural-language instructions, with Japanese and English text, rather than language-specific analysers. Findings cite `card:outer/step?file=src%2Fmain.py&lines=12-18`, which opens those source lines, and state whether they were only read or run and observed. Keep individual findings with **Keep finding as comment**; those comments carry `finding: true` and are excluded from generation requests. Nothing rechecks, resolves or deletes them automatically. Each helper's trace remains expandable in the conversation after reconnecting.

The host-side `tsugumi-hostd` discovers Skills, parses their metadata and reports unreadable or oversized files through `SkillsListRequest` in `protocol/host.fbs`. The app and the Web UI keep folder selection, completion and menus; they send selected Skill names. For names supplied by Tsugumi, one Skill wins: the trusted project’s `skills/` folder, then the person’s registered folders (the last matching source wins), then the built-in Skill. Other duplicate names retain source order. The service reads contents beneath the project or a folder the person attached. A Skill must be smaller than 512 KiB. Discovery does not grant access to use its contents in a model prompt.

`ModelsListRequest` reads or refreshes the service's persisted catalog for each connection. Both clients use its `name` display field. An empty refresh leaves the stored catalog intact; a failed refresh does not change it. Clients retain only a presentation snapshot for rendering an open menu.

[Skills and conversations](../Usage.md#skills-and-conversations).

## The thrush (chat and guide)

The model-backed Guide can read project records and offer controls. A `guide_show` acknowledgment confirms presentation only. Pressing **Generate Cards** sends the implementation request to the editing chat. The build supplies the Guide with the control IDs and their Japanese and English labels from `agent.json` and the shared UI dictionary.

The host-side `tsugumi-hostd` embeds and interprets `hostd/agent/Shared/guide-script{,.en}.json`, FlatBuffers JSON text of `protocol/guide_script.fbs` that the build compiles with flatc. `GuideGetRequest` reads a session in Japanese or English; `GuideAdvanceRequest` reports an interest, a message or choice, a demo opening, a run observation, or a completed client action. The reply contains the step, text, choices, semantic actions, highlight and panel request. Scripted guidance works without a model connection.

Scripted tours and the model-backed `$demo` tour give short guidance: run, open the result's location, optionally change a parameter, Apply and rerun. The person reads and judges the results. Tours do not require checklists or confirmations of saving and running, and do not infer output values or changes from a successful run. In a script, `finished` names the step after success; other terminal states lead to the tour's `failed` step with logs and a retry button. Only steps with `finished` react to run endings. A result step also offers a run with unchanged settings to explore reproducibility. Detailed interpretation in model-backed chat is an optional response to a question, grounded in actual run records and saved artifacts.

Progress belongs to the host (`desktop`), shared by the app's windows and every Web page. Hostd persists the first-start answer, demo-offer answer and tour; the live step and run observations last for the service lifetime. A resumed tour uses that live step, or the script's start step after a service restart. Stale choices and repeated or superseded run observations do not advance the guide twice.

The clients draw anchors, position and animate the bird, open panels and perform WKWebView or DOM operations. They perform the reply's actions with the user's controls and report observations to hostd. Pages share the guide's changes with each other on the browser's `BroadcastChannel`. Model-backed guide conversations use the Agent contract.

[Start a guided tour](../Usage.md#working-with-the-agent).

## Skills, references and project trust

Chat and the first MCP project open share the workflow design and evidence rules in
`hostd/agent/Shared/system-prompt.md`. These guide how the Agent writes and interprets
Cards. A checking Card must signal failure for a discrepancy to fail the Run.
A boolean saved in a report has no effect on the execution state. An observation
outside a target range can be a valid measurement.

People can select Skills with `$name` or **Run Skill**. A demo tour supplies the
built-in `demo` Skill. The Agent can also read bundled references on demand with
`read` and the path `reference:<name>.md`. These include `project-files` (project
and Card files), `card-settings` (permissions and execution settings), `cards`
(implementing Drafts and Code Cards), `start` (demos and templates) and `helpers`
(delegation).

The built-in research Skills cover pinning public data on a Worker
(`manage-research-data`), running, continuing and comparing trials
(`run-trial`, `continue-trials`, `design-comparison`, `trace-evidence`), displaying
results (`visualize-results`, `build-html-view`, `build-wasm-view`), and organizing a
Canvas (`organize-canvas`, `group-cards`, `attach-note`, `make-subgraph`).

The first opening on a machine asks “Do you trust this project?” once. The host
remembers the canonical path and the project folder’s device and inode, shared
by Mac and Web. Replacing the folder at that path asks again; ordinary saves,
including atomic replacement of `tsugumi.json`, keep the answer. The project’s
General settings can change it. Projects created here and copies of
bundled demos are trusted automatically. An untrusted project still opens for
reading; its Skills cannot override built-ins, while a
Skill explicitly selected by `$name` remains available with normal Read access.
Trust concerns Skill instructions; it grants no Card read, write or run access.

Each spawned sub-agent receives `depth` and `count`, defaulting to 0/0. A leaf
cannot spawn. Otherwise it can spawn at most `count` children over its lifetime,
with each child’s depth strictly lower and its exact read/write/run Card sets
contained in the parent’s corresponding sets. The main Agent has no such cap.
The host records consumption across retries and checkpoints. Unscoped helpers
still require the separate permission setting. Nested tasks appear under their
parent in the host-authored conversation presentation.

## What waits for the person

Asking the Agent to work on a project, or connecting an external agent over
MCP, is the person's go-ahead: the Agent reads, changes and runs the project
and uses its shell without a prompt. A few calls cross what the Agent's own
tools could not do, and wait for one decision of the person each
([permission boundary](security.md#the-agents-permission-boundary)). Attached
folders are readable because the person attached them. A helper's assigned
Card scope still limits what it can touch.
