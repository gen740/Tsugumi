# Repository tests

Run commands from the repository root. Build instructions are in [Installing and building](../docs/INSTALL.md#building-from-source); [core/README.md](core/README.md) gives the core suite's detailed workflow.

Run `tests/check-fast.sh` before every push: the static tests (`tests/static`: tests that only read files of the repository, which CI runs first in its own job) and the Web UI Nix checks, including the generated demo player (`--no-nix` skips it). Run the platform checks with `tests/ci-local.sh`. On macOS this runs the Mac checks locally and the Linux checks in Docker or OrbStack. Use `tests/ci-local.sh mac` or `tests/ci-local.sh linux` for one platform, and `tests/ci-local.sh agent` for the public Agent RPC fixtures.

Tests that read bundled projects use the pinned [tsugumi-demos](https://github.com/gen740/tsugumi-demos) tree. `nix develop` sets `TSUGUMI_DEMOS_DIR` for manual runs. For an existing tool environment, set it with `export TSUGUMI_DEMOS_DIR=$(nix build --no-link --print-out-paths .#demos)`. The static checks use this tree even when Web checks are omitted with `--no-nix`.

Every test command must run through `build-ci/bin/tsugumi-test-env` (already used by CI and `ci-local.sh`). With a CMake build, use `python3 tests/run-isolated.py COMMAND ...`, for example `python3 tests/run-isolated.py ctest --test-dir build --output-on-failure` or `python3 tests/run-isolated.py /usr/bin/swift test --package-path ui/macos`. The runner creates short private temporary, support, cache, socket and disk scratch roots, stops services before removing them even on command failure or termination, and names the new entries left in `/tmp`, `/var/tmp` and the shared scratch root (not the per-user temporary folder of macOS, where system services create entries of their own): on a dedicated machine (`CI` set, or inside a Nix build) that fails the run; elsewhere it is a report, because entries made by other work on the same machine cannot be told apart. It only lists shared entry names; it neither traverses real project scratch nor deletes escaped data. Killing the runner itself with SIGKILL cannot execute cleanup.

### Secret isolation

`run-isolated.py` gives every run a private home, support directory and state roots. It also drops inherited model API keys. Exercise MCP through `tests/python/test_claude_code_plugin.py` and `tests/python/test_mcp_http.py`. They cover task acceptance, cancellation, reconnect, event replay, handoffs and the client permission boundary. The scripted `tests/prompt/trial_probe.py` runs a report demo, edits a single Card and inspects its evidence without a model.

Hosts can select storage with `TSUGUMI_SOCKET_DIR` (a short existing directory for local sockets; a socket whose path does not fit in `sun_path`, 104 bytes on macOS and 108 on Linux, is reached through a link to its folder in `$TSUGUMI_SOCKET_DIR/tsugumi-<uid>/`, else `/tmp/tsugumi-<uid>/`) and `TSUGUMI_RUN_SCRATCH_DIR` (an absolute disk-backed path without symlink parents). `tsugumi-hostd --socket-dir` selects its stable broker/environment socket directory, and `--run-scratch-root` selects the shared run scratch root. Direct project services accept `--scratch-dir` for evaluator work and `--run-scratch-dir` for invocation scratch, which is erased when each invocation ends. Run data is retained until explicitly deleted; opening a never-run project does not create its run scratch folder.

[The CI selector](ci/select_jobs.py) builds the job matrices from the PR
merge-base or push diff. Static checks run on every change. The final gate also
requires every selected job to succeed. Unknown paths and scheduled runs select
the full set.

| Runner | Jobs on a full run |
| --- | --- |
| x86_64 Linux | Runtime build, Core and Agent RPC, host integration and Web behavior (including CLI/plugin adapters), SDK, bundled demos, real remote execution, Web TypeScript |
| ARM Linux | Release guest image and VM lifetime tests (plus the native system and project shell probes), tsugumi-pack guest |
| ARM macOS | Runtime build, Core and Agent RPC with Seatbelt and other Mac integrations, Swift, SDK, bundled demos |

Separate runtime consumers reuse Cachix or the current run's read-only artifacts.
The Darwin kit checks run independently of the native runtime. An Ubuntu job
tries to restore the signed closure of `checks.aarch64-darwin.pinned-kit`,
including the vendored ABI comparison. A cache miss runs that same target on
macOS. Trusted cold builds queue so a new shared libnode can finish compiling
and reach Cachix before another push starts its build.
The RPC job builds and executes its C++ tests on one runner. Linux runs every
RPC case and keeps the several-minute host and Web job parallel to the C++ build.
Mac builds only the translation units needed by the selected native cases.
The ARM Linux image job runs the project shell on ARM with
`ShellRunsAsTheProjectUserInItsWorkspace` and checks the daemon's
native system with `test_snapshot_lists_the_systems_the_local_service_can_run`.

Build `nix build .#ci-core --out-link build-ci` for full Core and Agent suites.
Run them with `TSUGUMI_FULL_RULES=1 bash tests/ci/run-suite.sh core aarch64-darwin`
and the same command with `agent`. To reproduce the shorter Mac CI run, build
`nix build .#ci-core-native --out-link build-ci` and run `core`, `agent` and `host`
without `TSUGUMI_FULL_RULES`. Standalone host, remote, Linux SDK, adapter and Swift
jobs use `nix build .#ci-runtime --out-link build-ci`. The suite runner builds the daemon double for plugin tests. The local Linux pass runs the full suite selection, including on ARM
containers. The guest workflows build the distributable images.

`nix build --no-link .#checks.aarch64-darwin.web-typecheck` checks TypeScript
using pinned npm dependencies and generated bindings. Changes confined to
`ui/web` have no Mac consumer. Shared UI modules and wire fixtures still select
Swift. The separate
`checks.aarch64-darwin.web` runs the behavior suite with the native C++ document
edit driver and the generated demo player. Use `x86_64-linux` on Linux.

Run the macOS Swift checks with the same runtime and only the daemon double
used by the app's batch execution tests.

```sh
nix build .#ci-runtime --out-link build-ci
nix build .#ci-mock --out-link build-ci-mock
export TSUGUMI_MOCK_DAEMON="$PWD/build-ci-mock/libexec/tsugumi-tests/tsugumid-mock"
bash ui/macos/tools/check-plugin-warnings.sh
build-ci/bin/tsugumi-test-env /usr/bin/swift test --package-path ui/macos/CoreTests
build-ci/bin/tsugumi-test-env /usr/bin/swift test --package-path vm/macos/runtime
build-ci/bin/tsugumi-test-env bash ui/macos/tools/test-app.sh
```

Prose and `README.md` run the documentation build and tests. `docs/features.md` and `docs/design/Agent.md` also run prompt contracts, and `docs/CardGuide.md` runs its SDK examples and player consumers. A demo-only update to the `tsugumi-demos` pin runs documentation, Guide RPC, version history, MCP and the Web player on x86_64 Linux, and runs the bundled demo suite on both x86_64 Linux and macOS. Native core and worker changes run runtime consumers on x86_64 Linux and macOS, including the dedicated guest jobs on ARM Linux. Host-only changes select Host RPC and its consumers. Swift changes run Mac tests. CLI and plugin changes run adapter tests, with Mac tests also selected for CLI changes.

Shared inputs such as `protocol/`, `flake.nix`, other `flake.lock` changes, `nix/`, CMake, CI files and unclassified paths run everything, as do uncertain/empty diffs, nightly runs (03:17 JST) and manual dispatches. Local scripts use the same ownership partition (see Execution ownership and timing below). Branch protection requires only **CI**, the always-running gate: it requires static/selection success and every selected workflow/job to succeed, allowing only intentional skips. Remove individual platform and Documentation checks from required checks.

| Location | Coverage |
| --- | --- |
| [tests/core/](core/README.md) | Core behavior, public RPC and integration tests |
| `tests/python/` | SDKs, examples, demos, CLI/plugin/Web adapters and host/VM integration |
| `tests/static/` | Repository contracts, packaging, release and generated-file consistency |
| `tests/remote/` | C++ remote worker admission, scoping, transfers, same-core reconnects, core-lifetime expiry and the `tsugumi-workerd jobs` command on Linux |
| `ui/macos/CoreTests/`, `ui/macos/Tests/` | Agent, RPC and app behavior |
| `ui/web/` | Browser UI type checks and behavior contracts |
| `tests/prompt/` | Offline prompt scoring and an [opt-in trial on a fresh project](prompt/scoring.md#live-edit-and-experiment) |

The build generates C++/Python/Swift/TypeScript bindings and BFBS with `flatc`; these stay in build outputs and are not committed.

Web gesture, source editing, template and undo fixtures call the production host operation executor through `tsugumi_document_edit_driver`, with a controllable in-memory core transport. The Nix Web check builds only that driver against the installed production host archives. For local `npm --prefix ui/web test`, first build the CMake target `tsugumi_document_edit_driver` and set `TSUGUMI_DOCUMENT_EDIT_DRIVER` to its absolute path (normally `build/tests/core/tsugumi_document_edit_driver`). No daemon or sockets are needed for these tests.

CI runs deterministic core RPC and Agent tests on Linux and macOS. SDK and Web checks run on Linux; Swift and Seatbelt checks run on macOS. Real remote execution using `tsugumi-workerd` runs on x86_64 Linux through `tests/ci-remote-worker.sh`. The socket-free thought scheduler test is part of `tsugumi_host_settings_tests` in the Agent RPC job.

The core demo suite runs in CI. Enable `TSUGUMI_TEST_DEMO_RUNS=1` for the
four-language Collatz and maximum-flow runs, which build larger Nix closures.
Enable `TSUGUMI_TEST_NETWORK_DEMOS=1` to fetch Cas A and GW150914 observations
from HEASARC and GWOSC.

```sh
TSUGUMI_TEST_DEMO_RUNS=1 TSUGUMI_TEST_NETWORK_DEMOS=1 \
  nix develop -c python3 tests/run-isolated.py python3 -m pytest -q tests/python/test_demo*.py
```

The shared-VM suites also require an explicit opt-in on an Apple silicon Mac with the VM image installed. Build the signed controller, hostd and its cache server first (without `tsugumi-cached` a Card's build outputs cannot be published and its run fails; the tests point hostd at `build/hostd/cache/tsugumi-cached` unless `TSUGUMI_CACHED` is set), then run:

```sh
nix develop -c ninja -C build tsugumi-hostd tsugumi-cached
vm/macos/tools/build-vmctl.sh
TSUGUMI_TEST_SHARED_VM=1 nix develop -c python3 tests/run-isolated.py python3 -m pytest -q \
  tests/python/test_shared_vm.py tests/python/test_cards_shared_vm.py tests/python/test_workers.py
```

The VM support directory and its store are disposable and removed at session end. `TSUGUMI_VM_X86=qemu` selects QEMU instead of Rosetta for x86_64 Linux Cards. These VM suites do not run in CI.

`tests/core/agent/environment_rpc_test.cc` exercises Host environment requests against hostd and an external fake `tsugumid` with authenticated project RPC. It covers readiness/registration, concurrent starts and aliases, process death and retry, resident-process adoption, folder withdrawal, stop and broker capability revocation. `environment_adapter_test.cc` supplies a narrow helper double to the same lifecycle service. The RPC scenarios use Unix sockets; the helper-double scenarios run without sockets. Neither launches a VM or invokes Nix. Build `tsugumi_agent_rpc_tests` and `tsugumi_host_settings_tests`; run them with `--gtest_filter='EnvironmentFixture.*'` and `--gtest_filter='EnvironmentAdapterTest.*'`, respectively. The CLI start/origins/failure scenarios in `tests/python/test_cli.py` run the Web host through hostd against `vm_helper_double.py`, a private FlatBuffers adapter with a native project daemon. `test_web_server.py` verifies environment residency and stop/restart through the same Host requests. The Web tests cover typed readiness and progress presentation without sockets. The adapter suite drives the cookie-authenticated Host WebSocket, including environment start/stop and PTY input/output. Mount selection and folder withdrawal are tested with the C++ helper double; Swift keeps no second mount-selection implementation.

`tests/core/agent/guide_rpc_test.cc` checks both embedded guide languages, script completeness and demo targets, interests and choices, fallback replies, failure/retry/change/farewell without confirmations, unchanged reruns, late and duplicate run observations, two windows sharing a guide, progress scope and restart/resume. The scripted tour runs without a model. Build `tsugumi_agent_rpc_tests`; run `--gtest_filter='GuideScript.*:GuideFixture.*'`. `GuideScript.*` needs neither sockets nor a model; `GuideFixture.*` needs sockets but no model or Nix daemon. Native bird geometry stays in `ui/macos/Tests/TsugumiAppTests/GuideTests.swift`; Web and Swift wire tests cover omitted guide vectors and presentation adapters.

Version notes have socket-free tree and localization tests in `tests/core/agent/version_text_test.cc` (`tsugumi_host_settings_tests --gtest_filter='VersionNote.*:VersionText.*'`). `tests/core/agent/version_note_rpc_test.cc` exercises the human-only Host note request in both languages and the Agent's `version_diff` (`tsugumi_agent_rpc_tests --gtest_filter='AgentProjectFixture.VersionNote*'`); it needs Unix sockets. `ui/web/tests/versions.ts` checks the presentation request, retries and late responses without a browser. `test_read_trial_results_from_version_history` in `tests/python/test_claude_code_plugin.py` reads a definition change and individual invocation outputs through external MCP. It covers identical bytes with different schemas, repeated Runs of one version and a deleted value.

For documentation changes, run `nix run .#build-doc` and `nix run .#test-doc`. These commands use the shared generated demo player (`nix build .#site-player`); Web checks also test its generated data. Manual site and Web builds and Web tests generate the player from `ui/web/node_modules` and `ui/web/shared/gen` with `TSUGUMI_DEMOS_DIR` set.

## Manual tools

- `python3 hostd/tools/test-binary-cache.py`: check signed substitution, unknown-key rejection and HTTP authentication with disposable Nix stores and local test servers. The launcher and Linux integration suites also validate the generated VM cache configuration.
- `tests/ci-remote-worker.sh`: run Cards through hostd's Host RPC, mutual-TLS broker and packaged `tsugumi-workerd` on Linux; requires listeners and Nix builds. The script name describes the remote worker scenario.
- `nix develop -c /usr/bin/swift tests/tools/wkwebgpu.swift`: probe WebGPU and adapter availability in an offscreen WKWebView.

Scripted Mac trials can register a trusted root before the first project opens:

```sh
TSUGUMI_UI_TRUSTED_FOLDER=/absolute/trials ui/macos/tools/run-ui.sh dist/Tsugumi.app /absolute/trial.script /absolute/output /absolute/trials/project
```

Like the script's `setting` command, this registers a host setting, which remains until removed in Settings. Supply `TSUGUMI_HOST_STATE` to select an isolated host for a trial when needed. A direct scripted launch can use: `open -g -n --env TSUGUMI_UI_SCRIPT=/absolute/trial.script --env TSUGUMI_UI_TRUSTED_FOLDER=/absolute/trials --env TSUGUMI_HOST_STATE=/absolute/output/host-core dist/Tsugumi.app`. The trust input is ignored without a readable UI script and is never read from a project. Scripts and smoke runs leave the app in the background, including when an existing project window is selected.

To check project teardown, open an idle, saved project in a single main window and use this UI script. Repeat the block from `openproject` with the sidebar and MCP activity both shown and hidden. Replace `PROJECT_PATH` with the same absolute path.

```text
waitconnect
sidebar hide
mcp hide
home
wait 1
openproject PROJECT_PATH
waitconnect
sidebar show
mcp show
home
wait 2
lifetime
```

Expect `live sessions=0 tabs=0 registered=0` in `ui.log` and no `reentrant operation in its NSTableView delegate` in `app.out`. The first two counts track weak references captured on each `home`. The last counts all registered project sessions. Another window or an unsaved edit can legitimately keep a session open.

To show the RPC Trace tab in the Mac debug panel and permit recording in newly launched host and native project cores, use:

```sh
open -g -n --env TSUGUMI_RPC_TRACE=1 --env TSUGUMI_HOST_STATE=/absolute/debug-host dist/Tsugumi.app
```

For a scripted launch, set `TSUGUMI_RPC_TRACE=1` in the environment of `ui/macos/tools/run-ui.sh`. Open a project to start the host, then select a recording mode in the debug panel. The panel follows the host connection and shows new entries as they are recorded. Closing the panel ends delivery to the view. Select Off to stop recording and clear captured bodies. Reusing a running host or project core leaves its launch setting unchanged. A VM-backed project requires a guest image with the matching RPC trace protocol. To verify propagation through the real VM, run the shared VM suite with `TSUGUMI_TEST_SHARED_VM=1` and a matching image. Capture keeps each frame's FlatBuffer with secret fields zeroed. The panel exports the shown entries as `rpc-trace.bin` (`protocol/rpc_trace_file.fbs`); `tsugumi trace rpc-trace.bin` prints it, each captured frame as its protocol schema's JSON text, and the panel shows a selected entry the same way through the app's bundled `tsugumi`. The Web UI has no RPC Trace view.

## Execution ownership and timing

Actions and `ci-local.sh` use [ci/run-suite.sh](ci/run-suite.sh) for the same
command lists, gtest filters and pytest marker expressions. The canonical CI
owner of shared rules is **x86_64 Linux**. macOS also exercises native
transport, locking, paths, process management, workers and sandboxing. Its
exceptions are listed in [ci/run-suite.sh](ci/run-suite.sh) and
[ci/core_platforms.py](ci/core_platforms.py). Add an exception when a test
exercises a different macOS implementation. The static coverage check audits
the core pytest routes and the unfiltered CI runs of the C++ test targets.

| Checks | Full owner | Additional CI coverage |
| --- | --- | --- |
| Host settings and public Agent RPC | x86_64 Linux | macOS transport, locks, process lifecycle, credentials and OS adapters. ARM Linux guest job runs the project shell. |
| Core RPC and remote results | x86_64 Linux | macOS `native_core` pytest marker and scratch and shell gtest filters. ARM Linux guest job checks native system discovery. |
| Real definition evaluation | x86_64 Linux | The Mac suite also runs the C++ dependency invalidation tests. |
| Web types, behavior and CLI/plugin/Web adapters | x86_64 Linux | |
| Python SDK, ABI, language runtimes, C# sandbox and runnable examples | x86_64 Linux | |
| Bundled demos | x86_64 Linux | The same demo suite runs on macOS. |
| Swift and Seatbelt | macOS | |
| Real remote execution | x86_64 Linux | Separate worker admission and core-to-worker suites in the remote job. |

The canonical Agent suite also runs `tsugumi_input_types_tests` for resolver and
Host FlatBuffers schema results, and `test_host_projects_rpc.py` for the Host's
project-copy permissions and state exclusions. Edit refusal and operation-ID
checks stay in `tsugumi_host_settings_tests`, and public edit/read-miss scenarios
stay in `tsugumi_agent_rpc_tests`. Short-identifier tests link the Host and core
in `tsugumi_host_settings_tests`.
Every native core suite runs all four `tsugumi_file_transfer_tests` scenarios
(`large`, `sparse`, `shrink-stream`, `shrink-sparse`). Core pytest discovers
`tests/core/test_short_identifiers.py`.

`tsugumi_definition_evaluation_tests` runs on x86_64 Linux and macOS to
validate embedded Nix dependencies and filesystem invalidation.

The local Linux pass represents the canonical full Linux job even on an ARM
Mac (`TSUGUMI_FULL_RULES=1`); its Mac pass omits shared rules. It runs the same
C# sandbox step and separate SDK example step as Actions, rather than collecting
these in the parallel SDK invocation. It also runs the real remote worker suite
on the available local Linux architecture (`TSUGUMI_LOCAL_REMOTE=0` explicitly
omits that separate integration job). `ci-local.sh agent` runs all Host rules
and public Agent transports on the local target. Local Nix builds use four cores
and one build job; local pytest uses two workers by default. Actions preserves
its automatic worker count through `TSUGUMI_PYTEST_WORKERS=auto`; the variable
can select a different local count without changing test ownership.

Use events, explicit gates or virtual time for test transitions. A watchdog
bounds a missing event; it is not a throughput assertion. Web background-tab,
renderer timeout and thumbnail idle/linger tests use virtual timers. Swift model
waits subscribe to Observation rather than exhausting a fixed number of ticks.
Real process/socket startup polls wait for an actual readiness record and retain
watchdogs. Deliberate performance checks are opt-in:

- `TSUGUMI_WIRE_BENCH=1 npm --prefix ui/web test` runs [bench/wire-frames.ts](bench/wire-frames.ts).
- `TSUGUMI_HEARTBEAT_BENCH=1 build-ci/bin/tsugumi-test-env python3 -m pytest -q tests/core/test_remote_recovery.py -k registered_heartbeat` enables [bench/heartbeat.py](bench/heartbeat.py).

The complete 340-case layout golden oracle remains in
`HostLayout.EveryGoldenRequestReturnsACorrelatedProposal`. Clients retain rich
wire specimens and their own proposal application, undo, staleness and retry
behavior. The core keeps one opaque-layout byte round trip; Host validation
keeps all invalid-layout vectors.
