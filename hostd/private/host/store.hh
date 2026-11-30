#pragma once

#include <filesystem>

#include "tsugumi/util/sqlite.hh"

namespace tsugumi::host {
// One connection for host state and Home conversations. Callers serialize all
// access with the shared StateGate, including cross-component transactions.
struct HostStore {
  enum class Open { Initialize, DeferSchemaCheck };
  explicit HostStore(const std::filesystem::path& directory,
                     Open mode = Open::Initialize);
  auto Initialize(const std::vector<std::string>& discard = {}) -> void;
  sql::Db db;
};
}  // namespace tsugumi::host
