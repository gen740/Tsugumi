<p align="center">
  <a href="https://gen740.github.io/Tsugumi/"><img src="docs/assets/tsugumi-hero.svg" alt="Tsugumi: open the documentation" width="100%"></a>
</p>

<p align="center">
  <a href="https://gen740.github.io/Tsugumi/"><img src="docs/assets/docs-card.svg" alt="Read the documentation: the problem told with moving figures, demos you can watch without installing, and how it works" width="100%"></a>
</p>

<p align="center">
  <a href="#install"><img src="docs/assets/install-card.svg" alt="Install it and try it: the app on a Mac, a command for the browser on Linux and Windows. Go to installation and first steps" width="100%"></a>
</p>

<p align="center">
  <a href="https://gen740.github.io/Tsugumi/"><img src="https://img.shields.io/badge/docs-gen740.github.io%2FTsugumi-c97d3d" alt="Documentation on the web"></a>
  <a href="https://github.com/gen740/Tsugumi/actions/workflows/ci.yml"><img src="https://github.com/gen740/Tsugumi/actions/workflows/ci.yml/badge.svg?branch=main" alt="CI"></a>
  <a href="https://github.com/gen740/Tsugumi/releases/latest"><img src="https://img.shields.io/github/v/release/gen740/Tsugumi?label=release" alt="Latest release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue" alt="MIT License"></a>
  <a href="docs/INSTALL.md"><img src="https://img.shields.io/badge/platform-macOS_%7C_Linux_%7C_Windows-lightgrey" alt="macOS, Linux and Windows (Windows through WSL2)"></a>
  <a href="https://gen740.github.io/Tsugumi/llms.txt"><img src="https://img.shields.io/badge/docs-for_humans_%26_AI-2d5a5c" alt="Documentation written for both people and AI"></a>
</p>

# Tsugumi

**Run the analysis you sketched with AI, as it is, and check it with your own hands.**

Tsugumi is a research workbench in which the specification a person draws, the thing an AI edits and the processing that actually runs are one and the same Workflow. You draw a computation as Cards and wires, implement it together with an AI, and run it in environments pinned with Nix. It runs on macOS, Linux and Windows (through WSL2).

People ask the questions, give the results meaning and take responsibility; AI drives the trial and error forward. Tsugumi keeps that process in a form you can follow, so you can open the Card you are curious about, change a condition and run the Workflow again ([Philosophy](docs/Philosophy.md), [the problem it addresses](docs/Problem.md)).

> **Before v1.0.0, any release may break compatibility.** Project files, the Card ABI, the SDKs and settings can change from one release to the next, without migration. See [Project files](docs/Reference.md).

![A Canvas that makes an RGB image and an energy spectrum from an X-ray observation of Cas A](docs/assets/screenshots/workflow.png)

<p align="center">
  <a href="https://www.youtube.com/watch?v=-GhD9vI6_Dg"><img src="https://i.ytimg.com/vi/-GhD9vI6_Dg/hqdefault.jpg" alt="Demo video: Tsugumi, run the analysis you sketched with AI and check it with your own hands" width="560"></a><br>
  <a href="https://www.youtube.com/watch?v=-GhD9vI6_Dg">▶ Watch the demo video (YouTube, in Japanese)</a>
</p>

<p align="center">
  <a href="https://gen740.github.io/Tsugumi/#demo-casa"><img src="docs/assets/casa-source.svg" alt="Opening the settings of the spectrum Card and following its matplotlib source down to where it shows the figure" width="49%"></a>
  <a href="https://gen740.github.io/Tsugumi/#demo-casa"><img src="docs/assets/casa-timeline.svg" alt="The timeline drawing, as the run goes, when each Card ran and for how long" width="49%"></a>
  <a href="https://gen740.github.io/Tsugumi/#demo-collatz"><img src="docs/assets/collatz-subworkflow.svg" alt="The Workflow inside collatz_cpp, going round its branch and loop 112 times" width="49%"></a>
  <a href="https://gen740.github.io/Tsugumi/#demo-casa"><img src="docs/assets/casa-guide.svg" alt="The thrush flying to the spectrum Card and explaining it in a speech bubble with choices" width="49%"></a>
</p>

These figures are explained in [Following an experiment on screen](docs/Usage.md#following-an-experiment-on-screen).

## Install

Use the [installation guide](docs/INSTALL.md) for the macOS app or the `tsugumi` command on Mac, Linux and Windows.

## First steps

1. **Open a demo.** From "Browse Demos" on the home screen, choose "Open a Copy" on the demo you want. An editable copy is made for you; the bundled original is left unchanged.
2. **Run the Workflow.** Once preparation finishes, press ▶ on the trigger Card or press ⌘R. To stop the run, press the same button or ⌘.
3. **Try a change.** Edit a Card’s code or parameters and start another run from the trigger. In Experiment Mode, matching steps can reuse recorded outputs. [Workflow and experiment modes](docs/Usage.md#workflow-and-experiment-modes)
4. **Let the thrush guide you.** Send `$demo` in the chat and the thrush points at the screen and guides you step by step. Without an API key, Data to report has a fixed script.
5. **Connect the Agent (optional).** Register an Anthropic or OpenAI API key under "API" in the settings, or sign in with "Continue with ChatGPT", and the Agent can make Cards, and the thrush answers questions in any demo. The Agent is sent the conversation and what its tools read, such as sources and logs ([what is sent to the model](docs/design/security.md#what-is-sent-to-the-model)). Without the Agent, everything (making, editing and running Cards) can still be done on screen.

The app and the Web UI are in Japanese by default; choose English under "General" in the settings. The [demo guide](docs/Demos.md) says what to try in each bundled demo, and the [web gallery](https://gen740.github.io/Tsugumi/#demos) replays recorded runs without installing.

## Documentation

- [User guides](docs/README.md) for using the workbench and writing Cards
- [Interactive views in Experiment Mode](docs/Visualization.md#interactive-views-in-experiment-mode) for keeping a plot interactive when its data is reused
- [Design index](docs/design/README.md): architecture, execution, storage and [security](docs/design/security.md)
- Agents outside the app: [Claude Code plugin](docs/claude-code.md) and [Codex](docs/codex.md)
- For contributors: [Repository map](AGENTS.md#map) · [Tests](tests/README.md) · [Releasing](RELEASING.md) · [Documentation site](docs/site/README.md)

## License

Tsugumi is under the MIT License ([LICENSE](LICENSE)).
