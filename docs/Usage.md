# Usage

You do not need to read this first. Open a demo and **let the thrush point out where to run it, view its results and try a parameter change**.
If something is unclear, ask in the chat on the right. The Agent knows the open project and the operations on screen.

## The first five minutes

The steps are in the README's [First steps](../README.md#first-steps). The first time you open the app, after entering an API key (which you can skip), the thrush in the bottom right asks "What would you like to do?" and takes you to a demo chosen by field or from the Drafts.

## Following an experiment on screen

The bundled "Cas A · Chandra RGB" demo fetches an X-ray observation (Chandra) of the supernova remnant Cassiopeia A, pinned with Nix, and splits its photons into three energy bands to make an RGB image.
It also draws the energy spectrum of the same photons with matplotlib, so you can see which element's emission lines became which colour.
Switch to the deep observation ObsID 114 (50 ks, about 15 million photons in the three bands) and the lines in the spectrum stand out more clearly ([what to try in this demo](Demos.md#cas-a--chandra-rgb-casa)).

![A Canvas that makes an RGB image and an energy spectrum from an X-ray observation of Cas A](assets/screenshots/workflow.png)

### Seeing the whole flow

A sticky note states the aim of the analysis, and below it runs the flow `load` → `bands` → `rgb` / `spectrum`.
When it runs, each Card shows its progress on the Canvas, and the table of photon counts per band, the RGB image and the spectrum appear in the Cards' views as they are made.
The spectrum shows that the green band (1.65–2.25 keV) contains exactly the Si line, while S, Ar, Ca and Fe fall in blue. What the colours of the image mean can be checked on the same screen.
From the chat on the right you can ask the Agent to implement or change things.

### Reading the code and trying other conditions

Open a Card's settings to see its source code, its input and output ports, and the definition of its environment (`default.nix`).
`spectrum` draws with Matplotlib and sends the figure to its view.
Change the band edges or the bin width and explore the new spectrum using recorded upstream outputs.

<a href="https://gen740.github.io/Tsugumi/#demo-casa"><img src="assets/casa-source.svg" alt="Opening the settings of the spectrum Card and following its matplotlib source down to where it shows the figure" width="100%"></a>

### Looking back at what actually ran

The timeline at the bottom of the screen shows when each Card ran and for how long.
You can also open each Card's run history, logs and artifacts, and check every step on the way to the conclusion ([Run history](RunHistory.md)).

<a href="https://gen740.github.io/Tsugumi/#demo-casa"><img src="assets/casa-timeline.svg" alt="The timeline drawing, as the run goes, when each Card ran and for how long" width="100%"></a>

### Going inside a step

A large step can be gathered into a child Workflow (a Card in a Card). Open "collatz_cpp" in the "Collatz (C++ / Python / Julia / R)" demo and the Workflow inside it appears, with a branch and a loop.
Most of the time you handle it as a single Card; when you want to check, you can go down to its finest steps.

<a href="https://gen740.github.io/Tsugumi/#demo-collatz"><img src="assets/collatz-subworkflow.svg" alt="The Workflow inside collatz_cpp, going round its branch and loop 112 times" width="100%"></a>

### Letting the thrush show you around

In a project, the chat is the thrush. Write `$demo` and it flies around the screen, pointing at Cards, the start Card's run button and a Card's settings, and explains one step at a time with choices to pick from ([Working with the Agent](#working-with-the-agent)). It needs an OpenAI or Anthropic API key, or a ChatGPT plan; without a key, Data to report has a fixed script.

<a href="https://gen740.github.io/Tsugumi/#demo-casa"><img src="assets/casa-guide.svg" alt="The thrush flying to the spectrum Card and explaining it in a speech bubble with choices" width="100%"></a>

## Creating and copying projects

Choose **New Project** on Home and select a destination. A new folder is created if it does not exist; an existing folder must be completely empty, including hidden files. A non-empty folder is refused without overwriting its contents. Folder names cannot be empty, `.` or `..`, contain separators, control characters or `< > : " | ? *`, start or end with a space, or end with a dot.

**Open a Copy** on a bundled demo and **Duplicate Project** make writable copies of saved files. Copies omit `.tsugumi` run history, Agent conversations and state, `.git` repository identity and symbolic links; they start as independent projects.

A project made before the run settings became required does not open: the page says which settings its `tsugumi.json` leaves out. **Add Run Settings and Open** (**実行の設定を追加して開く**) writes them into that file at a new project's values and opens the project; check them in Project Settings. Nothing is written until you press it ([Project files](Reference.md)).

## The screen

| Where | What is there |
| --- | --- |
| Centre (Canvas) | Cards, wires and notes |
| Right (chat) | Requests and questions to the Agent (the thrush) |
| Left (sidebar) | The hierarchy of Workflows and the list of Cards |
| Bottom (panel) | The run's state, logs and the timeline |

## Operations you use most

| To | Do |
| --- | --- |
| Run or stop | Use the button on the start Card, or press `⌘R` to run and `⌘.` to stop |
| Place a Draft | Press `E` and write its content on the card (a name is optional) |
| Place a Card | Right-click the Canvas and choose "Add Card" |
| Connect | Drag from an output port or a Draft’s outgoing edge; drop on an input port or anywhere on a Draft |
| See or fix what is inside a Card | `s`, or "Settings" in the context menu (source, ports, Nix definition, run history) |
| Explore using recorded outputs | Click the workflow icon beside the run clock to enter **Experiment Mode**, then start the workflow |
| Leave implementation to the Agent | "Generate Cards", at the top right when there are Drafts |
| Go inside a child Workflow | Double-click |
| Move and zoom | Drag to pan; pinch or `⌘` + scroll to zoom |
| Duplicate, select a range | `c`; `Shift` + drag |
| Go back Home | The house button at the top right of the Canvas, or `⌘⇧H` (after any save that is needed; not while running) |

## Reuse Cards from a template

Choose **Add Card → From Template…** on the Canvas or in the Card definitions window. Project and Host templates appear in separate sections. Choose one entry to insert its Cards with fresh IDs and internal connections. A template copied twice produces two independent sets of Cards. Undo removes the whole copy.

Use **Add Template…** to select a folder on the host, or **Import from Git…** to enter a public HTTPS Git repository, a branch, tag or commit, and a template subdirectory. Choose a name and a destination store. A Project template is versioned under the project's `templates/` directory. A Host template is kept under `templates/` in the Host support folder and is available across projects on that host. The Agent can list, copy, add and import templates. Deleting a template is yours: the Agent has no tool for it.

A template folder contains one directory per Card, each with the original Card definition and sources. Put internal wiring in the optional `tsugumi.json` fragment using `canvas.connections`. Put positions in the optional `layout.bin` fragment using the `cards` entries defined in `protocol/layout_document.fbs`, keyed by the original Card ID. [Example folders and import values](https://github.com/gen740/tsugumi-kit/blob/main/docs/templates.md)

## Canvas tools

Edit a boolean parameter in a Code Card's settings to select which optional outputs it produces. Use Merge to bring alternative outputs back to one downstream input. The timeline distinguishes skipped Cards. [Card types and execution](design/Workflow.md)

Choose **Arrange** from the Canvas context menu to place Cards and reduce wire crossings in one undoable edit. Arranging also adds a junction to an output that feeds three or more inputs: a dot where its wires split. Drag the dot to re-route those wires, or add and remove one from the Card's context menu, also on an output that feeds two inputs; Arranging keeps a junction placed there. A junction is only presentation; the connections stay from the output to each input.

Select several Cards and choose **Group Selection** to keep them together on the Canvas. To reuse another Workflow, use the import button by **Add Card** in the sidebar. It copies the selected project into `externals` as a Card in Card. Its boundary maps the outer ports to steps inside, which you can open by double-clicking the Card.

## Workflow and experiment modes

Both modes start at the root trigger. Connect each branch you want to run to that trigger. The Issues list and run journal warn about Cards unreachable from a root trigger. A conditional branch can stay idle in a particular run without a warning.

Enable **Record input and output values** on the Cards whose outputs you want to reuse. For an interactive HTML or Wasm plot, leave recording off on a separate rendering Card so it opens the view each time its branch runs. [Interactive views in Experiment Mode](Visualization.md#interactive-views-in-experiment-mode)

On the Canvas, a cool gray face shows that the Card and its input sources record values. A warm gray face shows that the Card records values and has an input source with recording off, or uses a resident worker. A connected port is filled, and a dot inside a port means the displayed invocation has a recorded value there.

Run the Workflow, change a Card, then click the workflow icon beside the run clock to enter **Experiment Mode**, then start the workflow again. The icon changes to a flask. Click the flask to return to normal mode. The project saves this mode in `tsugumi.json` as `reuseWorkflowOutputs`. The Agent chooses `workflow` or `experiment` for each call to `run`. The trigger’s context menu also offers **Run Reusing Recorded Inputs and Outputs** for a single run. The scheduler checks each step as its inputs arrive. An unchanged downstream step can reuse its result even if its producer ran again and delivered the same input. Sources made available through upstream Nix exports are part of the downstream definition.

To confirm the result, click the flask to return to normal mode and run the workflow again. [Version History](Versions.md#the-version-tree) counts exploratory runs separately.

You can keep editing while a run is in progress. The run keeps the revision it started with, and the run control shows **Running rev N (edits apply to the next run)** once a later revision is saved. Files of a Card the run has yet to evaluate stay as they are until it ends: a save that changes them is refused with that reason.

Use the bottom **Timeline** to see which steps ran. Select a Card there to inspect its log, or open **Card settings → Run History** to choose an earlier invocation. [Run history](RunHistory.md)

A thick wire carries a batch of values. Its count shows how many items are in that batch. Connect it to a Collect Card to pass one `Collected` list to the next step. [Run lists and Collect](design/Workflow.md#run-lists-and-collect)

## Checkpoints

A checkpoint tells you when a run gets somewhere, so you can step away from a long run. Choose **Add Card → Checkpoint** (**チェックポイント**): a round pill with a flag. Wire the output you want to hear about into it. It passes what reached it on unchanged, so it can also sit in the middle of a chain, for example between training and evaluation.

In the checkpoint's settings, under **Notification** (**通知**):

- **Title**: empty uses the Card's name.
- **Body**: plain text. `${input}` is the whole value that arrived, as short text, and `${input.loss}` or `${input.metrics.loss}` is one of its fields, for example `loss ${input.loss} at epoch ${input.epoch}`. A field the input does not have becomes empty; after you save, the settings point it out.
- **Sound**: **None**, a preset (**できた** is the default, then **きらり**, **ぽこん**, **ふわり**, **とんとん**) or a sound file of the project. Type in the search field to narrow the list by name, and press the play button to listen. A project's sounds live in its `sounds/` folder, next to `tsugumi.json`: put a `.wav` (or `.aif`, `.aiff`, `.caf`, `.mp3`, `.m4a`) file there, in a subfolder if you like, and it is listed by its path, such as `sounds/bell.wav`. `sounds/` is versioned with the project, like `templates/` ([The project folder](Reference.md#the-project-folder)). Sound files elsewhere in the project are not offered.

When a run reaches the checkpoint:

- **Mac**: a notification with the title, 「project · checkpoint」 and the body, with the sound. The first time, macOS asks whether Tsugumi may send notifications; you decide there and in System Settings. Clicking the notification brings the project's window forward with the checkpoint selected and that run's log open.
- **Web**: a browser notification when the browser allows them, otherwise a note at the corner of the page with a button to allow them. The page plays the sound. Clicking either shows the checkpoint and the run.
- **Canvas**: the pill shows when the latest run reached it (「学習の終わり · 19:42」) in the accent colour, or 「届かず」 when an upstream Card failed and the run never got there. A checkpoint that was not reached sends nothing.
- **Timeline and run history**: a flag marks the time it was reached, labelled with its title; click it to select the checkpoint and that run. The run keeps what was sent. [Checkpoints in a run](RunHistory.md#checkpoints-in-a-run) · [How checkpoints work](design/Workflow.md#checkpoints)

## Live displays

Right-click a Code Card and choose **Open Display** to inspect its declared views.
When a Card opens the same view repeatedly in a run, Tsugumi reuses its live
window for that run-list entry. Different views get separate windows. Keep
results for later inspection as output values or artifacts. [Views](CardGuide.md#views)

## Project terminal

Open the **Terminal** panel below the Canvas. Use **New Terminal** to open another shell and run a command such as `nix --version`. A project can have up to eight terminal tabs. Switching tabs or hiding the panel keeps their commands running. Closing a terminal ends its shell. Leaving a project in the Web UI ends its terminal tabs; stopping the environment ends project shells in the VM.

On Mac, the app and the installed browser command use the project's environment inside the shared Linux VM. The Linux command runs on the host and the Windows command runs under WSL2. The Agent's shell tool has its own permission setting. [Browser and CLI environments](WebUI.md#the-tsugumi-command) · [Agent shell access](design/security.md#the-agents-permission-boundary)

## To learn more

- Make your first Card yourself: [Your first Card](CardGuide.md)
- What each demo does and what you can try: [The bundled demos](Demos.md)
- How the screen is organised, and the settings: [The screen](#the-screen)
- Installation, and how API keys are handled: [Installation and development builds](INSTALL.md), [What is sent to the model](design/security.md#what-is-sent-to-the-model)

## Manage build cache space

Open **Settings → project → Build Cache** in Mac or Web. Review the shared total, per-project build cache and last root use. **Delete** beside an open project removes its build registrations; open a closed project first to use that action. **Clean shared store** in the Mac app's External Connections settings then removes unrooted store paths. Shared dependencies can stay because another project still keeps them.

Opening this Settings pane measures build usage. Build sizes use NAR estimates. Errors and unknown sizes are shown explicitly. There is no background polling or large-cache notice.

Run scratch needs no cleanup: the runtime erases each invocation's scratch when it ends. See [Run history](RunHistory.md#copy-or-delete-history).

## Card settings and app settings

Card names appear on the Canvas and in lists, history and chat references. Editing the display name writes `title` in the Card's README. Tools, file paths and connections identify the Card by its id. The UI shows that id if the README cannot be read.

Open a Card's settings to edit its working copy, then choose **Apply**. A parameter edit rewrites its current literal in `params.nix` and preserves the surrounding source. Settings JSON, Card settings and project settings use the same revision check. Inline value edits use the revision at which editing began; leaving an unchanged value does not save it. Text entered while Apply or Save is pending stays unapplied after the submitted text is saved. If another save conflicts, choose **Overwrite** or **Keep edits and reload**; the latter keeps your previous text available to reapply. Tabs include Source, Ports, Comments, Nix Definition, Run History and Artifacts; the available tabs depend on the Card's kind. Run history and artifacts remain readable while running, but changes to Cards and closing a running project are blocked.

Use **Reload External Changes** under save/sync to import edits made outside Tsugumi. If those edits widen Card permissions, review the listed permissions and choose **Allow** to finish reloading or **Decline** to leave the loaded project unchanged.

Use the app settings for language, appearance, model connections, Skills and shortcuts; use project settings for its environment, Canvas, history and Build Cache. Choose Japanese or English under **General** (Japanese by default); restart the Mac app to apply it, while the Web UI reloads itself. Signed [binary caches](BinaryCaches.md) apply at the next Mac VM start.

## Several projects

The Mac app shows one project or Home per window. **⌘⇧N** adds a Home window; **⌘N**, **⌘O**, demos and duplicates open in a new window. Opening an already open project brings its window forward. **⌘W** saves and closes that project; **⌘Q** checks unsaved changes across windows. The shared VM supports up to 16 open projects.

Closing a project window leaves its execution environment resident. Stop it explicitly through the environment controls when it should end. Workflows, history, chats and selections are separate; API keys, app settings and the shared VM/store are shared. The Web UI uses [one project per browser tab](WebUI.md#several-projects). Several UI connections can open the same project and present the same live Card view.

## Working with the Agent

**Project settings → General → Paths excluded from the Agent** edits `agentExclude` in `tsugumi.json`: one project-relative or absolute path per line. Each entry hides a file or its entire tree from Agent tools and helpers; symbolic links are compared on resolved real paths. Lists omit excluded content and direct access returns `not_found`. People retain the complete project view. At creation the host writes its project default, initially `.git` (repository internals) and `.DS_Store` (Finder metadata). Edit the written list to change which paths are hidden. An empty list excludes no paths through this setting. Only a person can change this setting; Agent saves and edits cannot change it.

Use `project_copy` to copy a bundled demo Card with `source: "demo"`, a language-qualified demo path, the source `card` ID and the destination `id`. The copy includes its definition and source files. Add any required dependencies to the destination's [Nix search path](design/Nix.md#project-nix-search-path) and update its lock.

Drafts have no ports; any number of wires can attach to the Card itself. To implement one by hand, choose **Implement Draft by hand** in Card settings → General, then specify every real endpoint under **Ports → Rebind wires** and Apply. Even a single candidate must be stated. The definition and all endpoint choices are saved together.

To implement a plan, describe Drafts, connect their wires and choose **Generate Cards**. Review the saved source and each Card's run record. On failure or cancellation, completed saves remain; the save in progress is not applied. Saves widening permissions require [approval](design/security.md#the-agents-permission-boundary).

To request a change, open **Comments…** on a Card (or its badge), write the request and choose **Generate from comments**. Selected Cards with open comments take precedence; otherwise the button uses all open comments at the current level. Resolved comments are folded and can be reopened. The save row and [version history](Versions.md#comments) show who changed them.

Send **$demo** in a project's chat for a short tour: run, open the result, and optionally change a parameter, Apply and run again. You can also rerun with unchanged settings to explore reproducibility. The thrush points at controls and result locations; you read and judge the results, without a checklist to confirm. An action runs only when you press its button. **⌥⌘J** opens or closes the chat. Ask for more detail in the ordinary chat.

### Agent activity

The Canvas bird and its speech bubble show current work. File and patch previews remain marked **Not saved** until the save succeeds. On Mac, choose a thrush, a dot or nothing under **Appearance → The Agent at work**.

Turn on **Draw thoughts** below the chat input for model-written activity summaries. It asks for consent and shows separate token usage; turning it off restores the activity line. Review actual saved files and results before judging progress.

### Skills and conversations

Add Skill folders in settings or keep Skills under the project's `skills/`; call one with **$name**. Use the conversation list to open or compact a conversation. **Web search** under **API** is on by default; turn it off when the provider should receive no search terms. [Search and privacy](design/security.md#web-search)

Project conversations are saved in `.tsugumi/sessions/`, one readable JSONL file per conversation, outside git, alongside the project's run records. Copy the whole project folder, including `.tsugumi/`, to keep what the Agent said and did and the records linked in its replies. Stop the Agent service before copying. Home conversations stay on the host. API keys, provider settings and access grants stay on the host too: approve project and attached-folder access again on another machine. The Mac app, Web UI and plugin use the same Agent service. Open a copied project to see its saved chats in the conversation list. Deleting a conversation removes it from its project. Resetting host state keeps project conversations. [Storage and deletion](design/security.md#8-where-data-is-kept-and-how-to-delete-it)

One host service at a time can open a project's conversations. If another host service has them open, the chat shows its application name and process ID (PID) when it can verify them. Quit the indicated host service and click **Reload** (`再読込`) to open the conversations here. On a Mac, you can find the host process by its PID in Activity Monitor. Host services can keep running after their browser tab or last project window closes.

When a run the Agent started in a conversation ends after its answer, the conversation continues on its own once, with a note row such as **Run #12 ended (failed) — continuing**, so the Agent can look at the outcome. This does not happen after you wrote another message or stopped the answer (**Continue** stays yours), and it waits while a turn is still running. Turn it off for a conversation with **Continue When a Run the Agent Started Ends** in the chat's **⋯** menu.

An interrupted conversation stays interrupted when opened, refreshed, reconnected or after a service restart. The chat shows the operation recorded by the core at interruption (including the tool call and its arguments, when applicable). Choose **Resume** to continue, or send a new message. Resuming reconciles in-flight tool calls against their durable receipts; it does not blindly run them again. Work still running in the core can be observed from another window without resuming it.

### Canvas presentation

Card and note positions change when you move them, choose **Arrange**,
or ask the Agent to change the layout. Showing the Agent's saves or run outputs
never rearranges the canvas. A new Card is placed when it is created.

**Settings → Appearance → Animate the Agent’s work** is on by default and is stored
in hostd with the host's Agent settings (shared by the Mac app and its Web UI).
On the Mac, it stages saved Cards becoming code and threads their wires in sequence.
Turn it off to show saved Cards and wires immediately, while the work marker follows
the latest activity. The Web UI already shows saved Cards and wires immediately;
this setting also controls whether its helpers' work markers wait for queued scenes.
The bird's visibility and motion, **Draw thoughts**, and source text streaming as
it is written have separate controls or behaviour.

The Mac app opens directly to Home. Recent projects, demos and project defaults
load independently; lists show a loading indicator until their first reply. The
host setup check runs alongside Home and shows missing prerequisites only when
confirmed. A failed check shows an error, with a retry, rather than claiming that
the Mac or VM image is unavailable. VM preparation starts when a project opens.
