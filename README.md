<p align="center">
  <a href="https://gen740.github.io/Tsugumi/"><img src="docs/assets/tsugumi-hero.svg" alt="Tsugumi" width="100%"></a>
</p>

# Tsugumi

**Build an analysis with AI and follow each result back to the code that produced it.**

Tsugumi is a research workbench. Each Card on the Canvas does one task. Wires show how data moves between Cards. You and your Agent edit the same Workflow that Tsugumi runs in environments pinned with Nix.

[Explore recorded demos](https://gen740.github.io/Tsugumi/#demos) · [Install](#install) · [User guides](docs/README.md) · [Latest release](https://github.com/gen740/Tsugumi/releases/latest)

## Start with an agent

Paste this into Codex or Claude Code on the computer where you want to run Tsugumi. The agent can use its own model. You can skip model setup in Tsugumi.

```text
Help me get started with Tsugumi on this computer. Follow this guide:
https://gen740.github.io/Tsugumi/pages/agent-start.md
Use my existing installation if available. Create a fresh example project,
run it in Tsugumi, and show me how to verify the result on the Canvas.
```

The [agent start guide](docs/agent-start.md) uses generated data. If your client needs a restart to connect, paste the same message again.

## Install

| Platform | Get started |
| --- | --- |
| Apple silicon Mac, macOS 26 or later | Open [Tsugumi.dmg](https://github.com/gen740/Tsugumi/releases/latest/download/Tsugumi.dmg) and drag Tsugumi to Applications. See the [Mac instructions](docs/INSTALL.md#installing-the-desktop-app-mac) if macOS blocks the first launch. |
| Linux with Nix, Windows with WSL2 and Nix, or a supported Mac | [Install the command](docs/INSTALL.md#using-it-in-the-browser-the-tsugumi-command) and run `tsugumi web` to open the workbench in your browser. |

The first run needs internet access to fetch dependencies. The interface starts in Japanese. Choose English under **Settings → General**.

## First steps

1. Choose **Browse Demos → Data to report → Open a Copy**. You can try it without an API key.
2. Press ▶ on the Trigger Card. Open the `render` Card's artifacts to see the report.
3. Change `heading` in `render` and run again from the Trigger. Compare the two reports. The title changes, and the regional totals stay the same because the seed is fixed.

For a guided tour, open the demo guide in the Mac app. For help with your own project, connect [Codex](docs/codex.md) or [Claude Code](docs/claude-code.md) over MCP. Choose and sign in to the model in that client. [What the model receives](docs/design/security.md#what-is-sent-to-the-model)

![A Workflow that produces an RGB image and an energy spectrum from the same X-ray observation](docs/assets/screenshots/workflow.png)

[Follow this experiment on screen](docs/Usage.md#following-an-experiment-on-screen) · [Explore other demos](docs/Demos.md)

## Documentation

- [Using Tsugumi](docs/Usage.md) · [Writing Cards](docs/CardGuide.md) · [Run history](docs/RunHistory.md) · [Versions](docs/Versions.md)
- [Codex](docs/codex.md) · [Claude Code](docs/claude-code.md) · [MCP over HTTP](docs/mcp-http.md) · [Markdown docs for agents](https://gen740.github.io/Tsugumi/llms.txt)
- [Why Tsugumi](docs/Problem.md) · [Philosophy](docs/Philosophy.md) · [Architecture](docs/design/README.md) · [Security](docs/design/security.md)
- [Repository map](AGENTS.md#map) · [1.0 roadmap](ROADMAP.md) · [Tests](tests/README.md) · [Releasing](RELEASING.md) · [Documentation site](docs/site/README.md)

**Before v1.0.0**, [project files](docs/Reference.md), the Card ABI, SDKs and settings may change between releases without migration.

## License

[MIT](LICENSE)
