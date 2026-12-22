#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "tsugumi/protocol/data_generated.h"

namespace tsugumi::workerd {

// Owns metadata and download processes. File contents live only in the
// selected worker's Nix store. Jobs are scoped to an authenticated project.
class PrefetchQueue {
 public:
  using Fetch = std::function<std::string(
      const std::string&, const std::string&, const std::atomic<bool>&)>;
  static auto private_store(std::filesystem::path root) -> Fetch;
  explicit PrefetchQueue(Fetch fetch = {});
  ~PrefetchQueue();
  auto request(const std::string& scope,
               const Tsugumi::Data::PrefetchBatchT& batch)
      -> Tsugumi::Data::PrefetchPageT;

 private:
  struct Job;
  std::mutex mutex_;
  Fetch fetch_;
  std::vector<std::unique_ptr<Job>> jobs_;
};
}  // namespace tsugumi::workerd
