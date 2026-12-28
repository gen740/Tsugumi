#include "tsugumi/util/sqlite.hh"

#include <set>
#include <tuple>

namespace tsugumi::sql {

namespace {
[[noreturn]] void fail(sqlite3* db, const std::string& what) {
  throw Error(what + ": " + (db ? sqlite3_errmsg(db) : "sqlite error"));
}
auto compile(sqlite3* db, std::string_view sql, unsigned flags)
    -> sqlite3_stmt* {
  sqlite3_stmt* statement = nullptr;
  if (sqlite3_prepare_v3(db, sql.data(), static_cast<int>(sql.size()), flags,
                         &statement, nullptr) != SQLITE_OK)
    fail(db, "prepare " + std::string(sql.substr(0, 60)));
  return statement;
}
}  // namespace

Stmt::Stmt(sqlite3* db, std::string_view sql)
    : db_(db), s_(compile(db, sql, 0)) {}

Stmt::~Stmt() {
  if (cached_)
    reset();
  else if (s_)
    sqlite3_finalize(s_);
}

Stmt& Stmt::bind(int i, int64_t v) {
  if (sqlite3_bind_int64(s_, i, v) != SQLITE_OK) fail(db_, "bind");
  return *this;
}

Stmt& Stmt::bind(int i, std::string_view v) {
  if (sqlite3_bind_text(s_, i, v.data(), static_cast<int>(v.size()),
                        SQLITE_TRANSIENT) != SQLITE_OK)
    fail(db_, "bind");
  return *this;
}

Stmt& Stmt::bind_blob(int i, std::string_view v) {
  if (sqlite3_bind_blob(s_, i, v.data(), static_cast<int>(v.size()),
                        SQLITE_TRANSIENT) != SQLITE_OK)
    fail(db_, "bind");
  return *this;
}

Stmt& Stmt::bind_null(int i) {
  if (sqlite3_bind_null(s_, i) != SQLITE_OK) fail(db_, "bind");
  return *this;
}

bool Stmt::step() {
  int rc = sqlite3_step(s_);
  if (rc == SQLITE_ROW) return true;
  if (rc == SQLITE_DONE) return false;
  fail(db_, "step");
}

void Stmt::reset() {
  sqlite3_reset(s_);
  sqlite3_clear_bindings(s_);
}

bool Stmt::is_null(int c) const {
  return sqlite3_column_type(s_, c) == SQLITE_NULL;
}
int64_t Stmt::i64(int c) const { return sqlite3_column_int64(s_, c); }
std::optional<int64_t> Stmt::opt_i64(int c) const {
  if (is_null(c)) return std::nullopt;
  return i64(c);
}
std::optional<uint64_t> Stmt::opt_u64(int c) const {
  if (is_null(c)) return std::nullopt;
  return u64(c);
}
std::string Stmt::text(int c) const {
  const auto* p = reinterpret_cast<const char*>(sqlite3_column_text(s_, c));
  return p ? std::string(p, static_cast<size_t>(sqlite3_column_bytes(s_, c)))
           : std::string();
}
std::string Stmt::blob(int c) const {
  const auto* p = static_cast<const char*>(sqlite3_column_blob(s_, c));
  return p ? std::string(p, static_cast<size_t>(sqlite3_column_bytes(s_, c)))
           : std::string();
}

Db::Db(const std::string& path, bool readonly) {
  int flags = readonly ? SQLITE_OPEN_READONLY
                       : (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
  flags |= SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_URI;  // file:...?mode=ro attaches
  if (sqlite3_open_v2(path.c_str(), &db_, flags, nullptr) != SQLITE_OK) {
    std::string msg = db_ ? sqlite3_errmsg(db_) : "open failed";
    if (db_) sqlite3_close(db_);
    db_ = nullptr;
    throw Error("open " + path + ": " + msg);
  }
  // SQLite exposes no cross-process lock-release or cancellation event here.
  // Bound how long it can hold this call when the lock owner makes no progress.
  sqlite3_busy_timeout(db_, 10000);
  // A database may come from a copied project: no schema-defined code runs
  // and its schema cannot be written around SQLite.
  sqlite3_db_config(db_, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr);
  sqlite3_db_config(db_, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr);
}

Db::~Db() {
  statements_.clear();
  if (db_) sqlite3_close_v2(db_);
}

Stmt Db::prepare_cached(std::string_view sql) {
  constexpr size_t kMaxStatements = 32;
  auto it = statements_.find(sql);
  if (it == statements_.end()) {
    if (statements_.size() >= kMaxStatements) return prepare(sql);
    std::shared_ptr<sqlite3_stmt> statement(
        compile(db_, sql, SQLITE_PREPARE_PERSISTENT), sqlite3_finalize);
    it = statements_.emplace(sql, std::move(statement)).first;
  }
  // A nested call must leave the outer cursor and its bindings untouched.
  if (it->second.use_count() != 1) return prepare(sql);
  return Stmt(db_, it->second);
}

void Db::exec(std::string_view sql) {
  char* err = nullptr;
  std::string s(sql);
  if (sqlite3_exec(db_, s.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
    std::string msg = err ? err : "exec failed";
    sqlite3_free(err);
    throw Error(msg);
  }
}

namespace {
auto columns(Db& db, const std::string& name) {
  auto query = db.prepare(
      "SELECT name,upper(type),[notnull],dflt_value,pk,hidden "
      "FROM pragma_table_xinfo(?) ORDER BY cid");
  query.bind(1, name);
  std::vector<std::tuple<std::string, std::string, int64_t, std::string,
                         int64_t, int64_t>>
      result;
  while (query.step())
    result.emplace_back(query.text(0), query.text(1), query.i64(2),
                        query.text(3), query.i64(4), query.i64(5));
  return result;
}

// UNIQUE constraints and the row storage mode also affect the meaning of
// inserts, even when all column names and declared types are unchanged.
auto keys(Db& db, const std::string& name) {
  std::multiset<std::vector<std::tuple<std::string, std::string, int64_t>>>
      result;
  auto indices = db.prepare(
      "SELECT name FROM pragma_index_list(?) WHERE origin IN ('u','pk')");
  indices.bind(1, name);
  while (indices.step()) {
    auto info = db.prepare(
        "SELECT name,coll,desc FROM pragma_index_xinfo(?) WHERE key ORDER BY "
        "seqno");
    info.bind(1, indices.text(0));
    std::vector<std::tuple<std::string, std::string, int64_t>> key;
    while (info.step())
      key.emplace_back(info.text(0), info.text(1), info.i64(2));
    result.insert(std::move(key));
  }
  return result;
}

auto table_mode(Db& db, const std::string& name) {
  auto info = db.prepare(
      "SELECT type,wr,strict FROM pragma_table_list WHERE schema='main' AND "
      "name=?");
  info.bind(1, name);
  if (!info.step()) return std::tuple<std::string, int64_t, int64_t>{};
  return std::make_tuple(info.text(0), info.i64(1), info.i64(2));
}

auto description(const std::string& database,
                 const std::vector<std::string>& tables) -> std::string {
  std::string message = "Saved state in " + database +
                        " is in an older format and cannot be read: ";
  for (const auto& table : tables) {
    if (table != tables.front()) message += ", ";
    message += table;
  }
  return message;
}
}  // namespace

StaleSchema::StaleSchema(std::string file, std::vector<std::string> names)
    : Error(description(file, names)),
      database(std::move(file)),
      tables(std::move(names)) {}

auto Db::inspect_schema(Schema schema, MissingTables missing)
    -> std::pair<bool, std::vector<std::string>> {
  const bool fresh = !prepare(
                          "SELECT 1 FROM sqlite_schema WHERE type='table' "
                          "AND name NOT GLOB 'sqlite_*' LIMIT 1")
                          .step();
  std::vector<std::string> stale;
  if (!fresh) {
    Db expected(":memory:");
    schema(expected);
    auto tables = expected.prepare(
        "SELECT name FROM sqlite_schema WHERE type='table' "
        "AND name NOT GLOB 'sqlite_*' ORDER BY name");
    while (tables.step()) {
      const auto name = tables.text(0);
      const auto actual = columns(*this, name);
      if (actual.empty() && missing == MissingTables::Create) continue;
      if (actual != columns(expected, name) ||
          table_mode(*this, name) != table_mode(expected, name) ||
          keys(*this, name) != keys(expected, name))
        stale.push_back(name);
    }
  }
  return {fresh, std::move(stale)};
}

auto Db::initialize(Schema schema, const std::vector<std::string>& discard,
                    MissingTables missing) -> void {
  Transaction transaction(*this);
  auto [fresh, stale] = inspect_schema(schema, missing);
  if (!fresh || !discard.empty()) {
    if (stale != discard || (!discard.empty() && fresh)) {
      if (stale.empty() || !discard.empty())
        throw Error("Saved state changed. Check its format again.");
      const std::filesystem::path path = sqlite3_db_filename(db_, "main");
      throw StaleSchema(path.filename().string(), std::move(stale));
    }
    for (const auto& table : stale)
      exec("DROP TABLE IF EXISTS \"" + table + "\"");
  }
  schema(*this);
  transaction.commit();
}

Transaction::Transaction(Db& db, bool write) : db_(db) {
  db_.exec(write ? "BEGIN IMMEDIATE" : "BEGIN");
}

Transaction::~Transaction() {
  if (!done_) {
    try {
      db_.exec("ROLLBACK");
    } catch (...) {
    }
  }
}

void Transaction::commit() {
  db_.exec("COMMIT");
  done_ = true;
}

}  // namespace tsugumi::sql
