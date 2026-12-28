// Minimal RAII wrapper over sqlite3.
#pragma once

#include <sqlite3.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tsugumi::sql {

class Error : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class StaleSchema : public Error {
 public:
  StaleSchema(std::string database, std::vector<std::string> tables);
  std::string database;
  std::vector<std::string> tables;
};

class Stmt {
 public:
  Stmt(sqlite3* db, std::string_view sql);
  Stmt(const Stmt&) = delete;
  Stmt& operator=(const Stmt&) = delete;
  Stmt(Stmt&& o) noexcept
      : db_(o.db_), s_(o.s_), cached_(std::move(o.cached_)) {
    o.s_ = nullptr;
  }
  ~Stmt();

  Stmt& bind(int i, int64_t v);
  Stmt& bind(int i, uint64_t v) { return bind(i, static_cast<int64_t>(v)); }
  Stmt& bind(int i, int v) { return bind(i, static_cast<int64_t>(v)); }
  Stmt& bind(int i, bool v) { return bind(i, static_cast<int64_t>(v ? 1 : 0)); }
  Stmt& bind(int i, std::string_view v);
  Stmt& bind(int i, const std::string& v) {
    return bind(i, std::string_view(v));
  }
  Stmt& bind(int i, const char* v) { return bind(i, std::string_view(v)); }
  Stmt& bind_blob(int i, std::string_view v);
  Stmt& bind_null(int i);
  template <class T>
  Stmt& bind(int i, const std::optional<T>& v) {
    if (v) return bind(i, *v);
    return bind_null(i);
  }

  // Returns true when a row is available.
  bool step();
  void run() {
    while (step()) {
    }
  }
  void reset();

  bool is_null(int c) const;
  int64_t i64(int c) const;
  uint64_t u64(int c) const { return static_cast<uint64_t>(i64(c)); }
  std::optional<int64_t> opt_i64(int c) const;
  std::optional<uint64_t> opt_u64(int c) const;
  std::string text(int c) const;
  std::string blob(int c) const;

 private:
  friend class Db;
  Stmt(sqlite3* db, const std::shared_ptr<sqlite3_stmt>& cached)
      : db_(db), s_(cached.get()), cached_(cached) {}
  sqlite3* db_;
  sqlite3_stmt* s_ = nullptr;
  std::shared_ptr<sqlite3_stmt> cached_;
};

class Db {
 public:
  explicit Db(const std::string& path, bool readonly = false);
  Db(const Db&) = delete;
  Db& operator=(const Db&) = delete;
  ~Db();
  sqlite3* get() const { return db_; }
  void exec(std::string_view sql);
  // Compare the existing tables to the same schema built in memory. Only
  // names from the application schema can be confirmed for discard.
  using Schema = void (*)(Db&);
  enum class MissingTables { Create, Report };
  auto inspect_schema(Schema schema, MissingTables missing)
      -> std::pair<bool, std::vector<std::string>>;
  auto initialize(Schema schema, const std::vector<std::string>& discard = {},
                  MissingTables missing = MissingTables::Create) -> void;
  Stmt prepare(std::string_view sql) { return Stmt(db_, sql); }
  // For frequently repeated SQL. Only idle statements are reused, with all
  // bindings cleared. The cache belongs to this connection.
  Stmt prepare_cached(std::string_view sql);
  int changes() const { return sqlite3_changes(db_); }

 private:
  sqlite3* db_ = nullptr;
  std::map<std::string, std::shared_ptr<sqlite3_stmt>, std::less<>> statements_;
};

// BEGIN IMMEDIATE / COMMIT, rolls back on destruction without commit.
class Transaction {
 public:
  explicit Transaction(Db& db, bool write = true);
  ~Transaction();
  void commit();

 private:
  Db& db_;
  bool done_ = false;
};

}  // namespace tsugumi::sql
