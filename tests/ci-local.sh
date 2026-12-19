#!/usr/bin/env bash
# Runs the checks of ci.yml and ci-platform.yml on this machine, as a local
# stand-in for the separate GitHub Actions jobs.
#
#   tests/ci-local.sh          both sets (on a Mac: macOS here, Linux in Docker)
#   tests/ci-local.sh agent    only the public Agent RPC fixtures
#   tests/ci-local.sh mac      the macOS job: Swift tests and Seatbelt isolation
#   tests/ci-local.sh linux    the Linux job: tsugumid, C++, Web UI, the tsugumi
#                              command and the Python tests
#
# On a Mac the Linux job runs in a container (Docker or OrbStack, privileged
# so that bubblewrap can isolate Cards) on a copy of the tracked files as they
# are in the working tree, so uncommitted edits are checked too and this
# checkout's build/ and node_modules are left alone. The container's /nix is a
# named volume (tsugumi-ci-nix), kept between runs. On Apple silicon the
# container runs the full x86_64 CI suite selection on native ARM Linux.
# Guest images are built by their dedicated jobs. macOS uses local Xcode.
# Keep the checks in step with CI. Use tests/check-fast.sh for static checks.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
# Apply the same caches to Nix commands and the embedded evaluator in this run.
export NIX_CONFIG="${NIX_CONFIG:-}
extra-substituters = https://tsugumi.cachix.org
extra-trusted-public-keys = tsugumi.cachix.org-1:am26Q4VFWYLyJ+t+O5j03MmMVmZ2Ifw6cbNUoLhlrhI="
step() { printf '\n== %s\n' "$1"; }
export CORE_TEST_ENV="$root/build-ci/bin/tsugumi-test-env"
core_run() { "$CORE_TEST_ENV" "$@"; }
run_demos() {
  local python
  python=$(nix --extra-experimental-features 'nix-command flakes' build --cores 4 --max-jobs 1 .#ci-python --no-link --print-out-paths)
  bash tests/ci/run-suite.sh demos "$1" "$python/bin/python3"
}
system_name() { nix --extra-experimental-features 'nix-command flakes' eval --raw --impure --expr builtins.currentSystem; }

linux_job() {
  export TSUGUMI_FULL_RULES=1 # This pass represents CI's canonical full Linux job.
  step "Build or fetch the native runtime, tests and Web CLI"
  nix --extra-experimental-features 'nix-command flakes' build --cores 4 --max-jobs 1 --no-link .#cli
  nix --extra-experimental-features 'nix-command flakes' build --cores 4 --max-jobs 1 .#ci-core --out-link build-ci
  local web system
  system=$(system_name)
  web=$(nix --extra-experimental-features 'nix-command flakes' build --cores 4 --max-jobs 1 '.#web^out' --no-link --print-out-paths)
  export TSUGUMI_WEB_DIST="$web/share/tsugumi/ui/web/dist"
  step "Public Agent RPC tests"
  bash tests/ci/run-suite.sh agent "$system"
  step "Public core and CLI RPC tests"
  bash tests/ci/run-suite.sh core "$system"
  step "Core integration tests with the real host environment"
  bash tests/ci/run-suite.sh host "$system"
  step "Python tests"
  bash tests/ci/run-suite.sh kit "$system"
  run_demos "$system"
  bash tests/ci/run-suite.sh adapters "$system"
  step "Web UI typecheck and behavior contracts"
  nix --extra-experimental-features 'nix-command flakes' build --cores 4 --max-jobs 1 --no-link \
    ".#checks.$system.web-typecheck" ".#checks.$system.web"
  step "Qt Quick desktop client and offscreen demo checks"
  nix --extra-experimental-features 'nix-command flakes' build --cores 4 --max-jobs 1 --no-link ".#checks.$system.qt"
  step "Dawn view ABI layout and generator"
  nix --extra-experimental-features 'nix-command flakes' build --cores 4 --max-jobs 1 --no-link ".#checks.$system.view-abi"
  if [[ "${TSUGUMI_LOCAL_REMOTE:-1}" == 1 ]]; then
    step "Real remote worker execution"
    bash tests/ci-remote-worker.sh
  fi
  step "Prompt probe scoring (offline)"
  python3 -m unittest discover -s tests/prompt
}

linux_in_container() {
  local image=nixos/nix:latest
  step "Linux job in a container ($image)"
  # Include new non-ignored files and omit tracked deletions, just like the
  # staged-copy build. macOS tar leaves out resource forks.
  git ls-files -z -co --exclude-standard |
    python3 -c 'import os, sys; sys.stdout.buffer.write(b"".join(p + b"\0" for p in sys.stdin.buffer.read().split(b"\0") if p and os.path.lexists(p)))' |
    COPYFILE_DISABLE=1 tar --null -T - -cf - |
    docker run --rm -i --privileged -v tsugumi-ci-nix:/nix "$image" bash -c '
      set -e
      mkdir -p /src && tar -xf - -C /src && cd /src
      git config --global --add safe.directory /src
      git init -q && git add -A
      echo "experimental-features = nix-command flakes" >> /etc/nix/nix.conf
      # Daemon cancellation tests use a real build connection in this container.
      nix-daemon &
      daemon_pid=$!
      trap "kill $daemon_pid 2>/dev/null || true; wait $daemon_pid || true" EXIT
      # A store ping verifies readiness, including when a stale socket exists.
      until nix store ping --store daemon >/dev/null 2>&1; do
        kill -0 "$daemon_pid"
        sleep 0.1
      done
      # The image has no ps, which the isolated test runner uses to clean up.
      nix shell --inputs-from . nixpkgs#procps -c bash tests/ci-local.sh linux'
}

mac_job() {
  local system
  system=$(system_name)
  step "Build or fetch the native runtime and public RPC tests"
  nix --extra-experimental-features 'nix-command flakes' build --cores 4 --max-jobs 1 .#ci-core-native --out-link build-ci
  step "Public Agent RPC tests"
  bash tests/ci/run-suite.sh agent "$system"
  step "Core RPC behavior tests"
  bash tests/ci/run-suite.sh core "$system"
  step "Card isolation on a Mac host (Seatbelt)"
  bash tests/ci/run-suite.sh host "$system"
  step "Card kit checks and the vendored ABI comparison"
  bash tests/ci/run-suite.sh kit "$system"
  run_demos "$system"
  nix --extra-experimental-features 'nix-command flakes' build --cores 4 --max-jobs 1 .#ci-runtime --out-link build-ci
  nix --extra-experimental-features 'nix-command flakes' build --cores 4 --max-jobs 1 .#ci-mock --out-link build-ci-mock
  export TSUGUMI_MOCK_DAEMON="$root/build-ci-mock/libexec/tsugumi-tests/tsugumid-mock"
  step "Build-tool plugin warnings"
  bash ui/macos/tools/check-plugin-warnings.sh
  step "Model, RPC, Agent and launcher (ui/macos/CoreTests)"
  core_run /usr/bin/swift test --package-path ui/macos/CoreTests
  core_run /usr/bin/swift test --package-path vm/macos/runtime
  step "App logic (ui/macos/Tests)"
  core_run bash ui/macos/tools/test-app.sh
}

case "${1:-all}" in
  agent)
    nix --extra-experimental-features 'nix-command flakes' build --cores 4 --max-jobs 1 .#ci-core --out-link build-ci
    TSUGUMI_FULL_RULES=1 bash tests/ci/run-suite.sh agent "$(system_name)" ;;
  mac) mac_job ;;
  linux) if [ "$(uname)" = Linux ]; then linux_job; else linux_in_container; fi ;;
  all)
    if [ "$(uname)" = Darwin ]; then mac_job; linux_in_container; else linux_job; fi ;;
  *) echo "usage: $0 [all|mac|linux|agent]" >&2; exit 2 ;;
esac
step "All checks passed"
