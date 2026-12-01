// Which store paths cross to and from Tsugumi's binary caches. A path that a
// pull cache (the store's configured substituters: cache.nixos.org, the
// project's pull caches, Attic) serves never goes through Tsugumi: a worker
// substitutes it from there itself, and nothing uploads it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace nix {
class Store;
}

namespace tsugumi {

// A transfer's status: `done` of `total` paths and of their NAR bytes, and
// the path now in flight.
struct CacheTransferProgress {
  size_t done = 0;
  size_t total = 0;
  uint64_t bytes_done = 0;
  uint64_t bytes_total = 0;
  std::string path;
};
using CacheTransferReport = std::function<void(const CacheTransferProgress&)>;

// The part of a closure to upload, references first.
struct CachePushPlan {
  std::vector<std::string> paths;
  uint64_t bytes = 0;
};

// Plans the upload of `root`'s closure in `source`: everything except what a
// pull cache serves with a trusted signature and what `target` (when given)
// already holds.
auto plan_cache_push(nix::Store& source, const std::string& root,
                     nix::Store* target) -> CachePushPlan;

// Makes `root`'s closure valid in `store`. A path a pull cache serves is
// substituted from it, the rest is copied from `own` (the built-in cache, when
// given). A path that is nowhere stays missing, for Nix to build.
auto fetch_closure(nix::Store& store, const std::string& root, nix::Store* own,
                   const CacheTransferReport& report) -> void;

}  // namespace tsugumi
