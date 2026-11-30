#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "tsugumi/workerd/cache_relay_store.hh"
#include "tsugumi/workerd/cache_transfer.hh"
#include "tsugumi/workerd/derivation.hh"
#include "tsugumi/workerd/protocol.hh"
#include "tsugumi/workerd/store_result.hh"

namespace tsugumi {
// What realise reports while it runs, for the job's status.
struct StoreProgress {
  // Another invocation holds the store; this one waits for it.
  std::function<void()> waiting;
  // This invocation now holds the store.
  std::function<void()> locked;
  // A derivation build starts (true) or ends (false), by its .drv path.
  std::function<void(const std::string&, bool)> build;
  // Nix starts substituting this store path.
  std::function<void(const std::string&)> substitute;
  // Fetching the derivation's or output's missing closure: from a pull cache,
  // or the built-in cache for what no pull cache serves.
  CacheTransferReport fetch;
};

// What a cleanup of the store did.
struct StoreCollected {
  uint64_t roots = 0, paths = 0, build_directories = 0, bytes = 0;
};

// Store operations only: remote workers never construct a NixEvaluator.
class RemoteWorkerStore {
 public:
  // Realises the derivation's output and roots it at `root`, a symlink in the
  // job's scratch that the invocation removes when it ends, so a cleanup
  // keeps what the Card still uses.
  static auto realise(const DerivationClosureTransport& transport,
                      const Tsugumi::RemoteWorker::CacheSettingsT& caches,
                      CacheRelay::Exchange relay,
                      const std::filesystem::path& store_root,
                      const std::filesystem::path& root,
                      const workerd::NixBuildLimits& limits,
                      const WorkerDerivation& derivation,
                      const std::function<void(const std::string&)>& log,
                      uint64_t timeout_ms = 0,
                      const StoreProgress& progress = {}) -> WorkerStoreResult;
  // Deletes every store path no job root keeps, and the build directories
  // left by stopped builds, when a person asks for it.
  // It waits for the invocations realising now (`waiting` when it must) and
  // holds off new ones until it is done; `collecting` gives the roots kept.
  static auto collect_garbage(const std::filesystem::path& store_root,
                              const std::function<void()>& waiting,
                              const std::function<void(uint64_t)>& collecting)
      -> StoreCollected;
  // Uploads the part of the output's closure that neither a pull cache nor
  // the target has. Called after the Card ran, in the process that realised
  // the derivation; it never throws, and a failure is in the outcome.
  static auto push(const Tsugumi::RemoteWorker::CacheSettingsT& caches,
                   CacheRelay::Exchange relay,
                   const std::filesystem::path& store_root,
                   const WorkerDerivation& derivation,
                   const CacheTransferReport& report) -> CachePushOutcome;
};

}  // namespace tsugumi
