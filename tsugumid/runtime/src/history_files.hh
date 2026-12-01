// The writer publishes file ends in the same SQLite transaction as their
// owners. A history file is recorded by its kind and the integer keys of what
// owns it; its path is derived from them in one place (history_files.cc), and
// every operation goes through that path.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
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

// What a run's deletion controls remove.
enum class Category { values, logs, views };

auto initialize(sql::Db& db) -> void;
// The folder the connection's files live in (.tsugumi), kept with the
// connection; without one, the database's own folder. The database itself
// may live elsewhere (the shared VM's own disk).
auto set_root(sql::Db& db, const std::filesystem::path* folder) -> void;
auto recover(sql::Db& db) -> void;
auto write(sql::Db& db, std::shared_mutex& readers,
           const std::function<void()>& work) -> void;
auto append(sql::Db& db, const std::string& path, std::string_view data)
    -> uint64_t;
auto create(sql::Db& db, const std::string& path, std::string_view data)
    -> void;
auto retire(sql::Db& db, std::string_view path) -> void;
// Retires a run's files: all of them, or one deletion category's.
auto retire_run(sql::Db& db, int64_t run, std::optional<Category> category)
    -> void;
// The committed size of a run's files.
auto run_size(sql::Db& db, int64_t run) -> uint64_t;
// The committed end of a recorded file.
auto size(sql::Db& db, const std::string& path) -> std::optional<uint64_t>;
auto read(sql::Db& db, const std::string& path, uint64_t size,
          uint64_t offset = 0, uint64_t limit = UINT64_MAX) -> std::string;
auto read_registered(sql::Db& db, const std::string& path) -> std::string;
auto file_path(sql::Db& db, const std::string& relative)
    -> std::filesystem::path;

// A UUID's text (lowercase, with dashes) and its 16 bytes.
auto uuid_bytes(std::string_view text) -> std::string;
auto uuid_text(std::string_view bytes) -> std::string;
}  // namespace tsugumi::history_files
