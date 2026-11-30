# AGENTS.md

## The project's philosophy

The full text is in [docs/Philosophy.md](docs/Philosophy.md). In short:

- Purpose: people ask the questions, give the results meaning, and answer for the conclusions; AI drives the trial and error forward (human-led, AI-driven science).
- Principles:
  1. A trial (a run) is independent of every other and exerts no action on any other trial.
  2. A trial starts only from its definition and its inputs.
  3. A trial's invocations form a graph; each has actions (a pure action closes within the trial; random numbers follow from a seed and belong to the action) and side effects (real-world interactions, including any coupling they create across trials), which the user manages.
  4. Reproducibility means the same process can be followed and the same action described; whatever a definition fixes builds the same anywhere and may be built once, shared, and reused; a result is settled only by running the whole trial (running part of it from saved inputs is for checking and exploration); reproducing side effects is the user's responsibility.
  5. Records come after reproducibility: anything that can be rebuilt from the definition needs no record; keep only what is needed—only what matters to the trial.
  6. A trial's structure, dependencies and transformations are explicit: nothing that matters to its meaning happens implicitly or out of sight; what runs stays readable so a person can trace and check it.
  7. AI is subordinate to people and implements what a person instructed, as intended; from the side of execution, AI and people are not distinguished.
  8. This philosophy has no exceptions.

The philosophy has no exceptions, only interpretations. When something seems not to fit, find how a principle applies; never add an exception.

## Map

| Where | What |
| --- | --- |
| [protocol/](protocol/) | FlatBuffers contracts: project (`tsugumi.fbs`), Agent (`agent.fbs`), host operations (`host.fbs`, shared types in `service_common.fbs`), private VM helper (`vm_host.fbs`), workers (`worker.fbs`, `remote_worker.fbs`), data and enums. The Card ABI is core-owned here: [`card.fbs`](protocol/card.fbs) and [`card_abi.h`](protocol/include/tsugumi/card_abi.h) ([Card ABI](docs/design/CardABI.md)) |
| [util/](util/), [rpc/](rpc/) | Generic filesystem/process/JSON mechanisms and protocol-free transport/TLS |
| [tsugumid/](tsugumid/) | Project document contracts, runtime, scheduling, history and versions; narrow shared runtime accounting |
| [hostd/](hostd/) | Human/Agent policy, settings, credentials, document operations and environment adapters |
| [hostd/cache/](hostd/cache/) | `tsugumi-cached`, the own Nix binary cache server ([design](docs/design/BinaryCacheServer.md)); its own process because it links Nix |
| [client/](client/) | Shared C++ RPC client, C interface and WebAssembly bindings |
| [workerd/](workerd/) | Native Card host `tsugumi-worker`, remote listener/supervisor/Nix runner `tsugumi-workerd`, framing and job support ([worker implementation](workerd/README.md)) |
| [vm/](vm/) | Release-built Linux guest and independent macOS VM runtime/helper ([lifecycle](docs/design/VMStoreHealth.md)) |
| [ui/macos/](ui/macos/) | SwiftUI app and Host/Agent presentation adapters |
| [ui/shared/](ui/shared/) | Shared isolated host for Card views and the UI strings |
| [hostd/agent/](hostd/agent/) | Agent implementation, prompts, tool descriptions and guide scripts |
| [ui/web/](ui/web/) | Browser UI, host server and platform adapters |
| [cli/](cli/) | The `tsugumi` command, installers and distribution packaging |
| [pack/](pack/) | `tsugumi-pack`: exports a Project as a standalone Mac app ([design](pack/README.md)) |
| [plugins/](plugins/) | Claude Code plugin; [installation and usage](docs/claude-code.md) |
| [nix/](nix/) | Runtime, remote worker and CLI packages, Card evaluation entry; flake outputs, checks and development shell. The language SDKs and example templates live in [tsugumi-kit](https://github.com/gen740/tsugumi-kit), pinned in `flake.lock`; templates are copied from the Project (`templates/`) and Host stores ([Templates](docs/design/CoreAndSDK.md#templates)) |
| [tsugumi-demos](https://github.com/gen740/tsugumi-demos) | Japanese and English demos and Drafts (`ja/`, `en/`), pinned in `flake.lock`. Commit both languages there, then run `nix flake update tsugumi-demos` here. |
| [tests/](tests/) | Core, host, remote worker, static and prompt tests; [commands and manual tools](tests/README.md). SDK tests live in tsugumi-kit |
| [docs/](docs/) | [User guides](docs/README.md), [design documents](docs/design/README.md), assets and [documentation site tooling](docs/site/README.md) |

Start with the [design index](docs/design/README.md) or [architecture](docs/design/Architecture.md). Release procedures are in [RELEASING.md](RELEASING.md).

## For agents working in this repository

Instructions for Claude Code, Codex and others (`CLAUDE.md` is a link to this file).

- **Responsibilities:** decide what each part manages and what it only handles, and keep those responsibilities separate. Don't reach with complex checks for what that separation already guarantees: once a part has handed something off (a process to the OS, a value to the Card), its responsibility ends there.
- **Language:** documents, code comments, commit messages and pull requests are in English. UI text is Japanese, with the English strings in `ui/shared/i18n/en.json`.
- **Mac app:** someone else works on the same Mac, so launch the app in the background with [ui/macos/tools/run-ui.sh](ui/macos/tools/run-ui.sh) (`open -g`), and sign builds with `TSUGUMI_CODESIGN_IDENTITY="Apple Development" ui/macos/build-app.sh`; an ad hoc signed build is a different app on every rebuild and asks for the keychain password ("Signing development builds" in [RELEASING.md](RELEASING.md)).
- **Commands:** repository commands are flake apps: `nix run .#guest-image` (the guest image from its CI artifact), `nix run .#dev` (build Tsugumi Dev; agents pass `--no-open` and launch through `run-ui.sh`), `nix run .#release`, `.#dev-doc` / `.#build-doc` / `.#test-doc`.
- **Branches:** commit straight onto `dev` (rebase onto `origin/dev`, push as a fast-forward). `dev` goes to `main` through one pull request.
- **Checks:** run [tests/check-fast.sh](tests/check-fast.sh) before every push (`--no-nix` for the static tests only). [tests/ci-local.sh](tests/ci-local.sh) runs CI's jobs locally; suites are in [tests/README.md](tests/README.md).
- **Compatibility:** until v1.0.0 (`VERSION`), documents, settings, the RPC protocol and storage formats change freely, without migration code; when something changes, delete the old one. Follow the [contract numbering rule](docs/design/README.md).
