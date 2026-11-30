// The writer publishes file ends in the same SQLite transaction as their
// owners.
#pragma once

#include <filesystem>
#include <functional>
#include <shared_mutex>
#include <string>
#include <string_view>

#include "tsugumi/util/sqlite.hh"

namespace tsugumi::history_files {

auto owns_directory(std::string_view name) -> bool;

// The SQL work has committed when this error is reported. Never replay it.
class ReclamationError : public sql::Error {
 public:
  using sql::Error::Error;
};

auto initialize(sql::Db& db) -> void;
auto recover(sql::Db& db) -> void;
auto write(sql::Db& db, std::shared_mutex& readers,
           const std::function<void()>& work) -> void;
auto append(sql::Db& db, const std::string& path, std::string_view data,
            std::string_view run, int category) -> uint64_t;
auto create(sql::Db& db, const std::string& path, std::string_view data,
            std::string_view run = "", int category = -1) -> void;
auto retire(sql::Db& db, std::string_view path) -> void;
auto read(sql::Db& db, const std::string& path, uint64_t size,
          uint64_t offset = 0, uint64_t limit = UINT64_MAX) -> std::string;
auto read_registered(sql::Db& db, const std::string& path) -> std::string;
auto file_path(sql::Db& db, const std::string& relative)
    -> std::filesystem::path;
}  // namespace tsugumi::history_files
