#include "history_files.hh"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <map>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <system_error>
#include <vector>

#include "tsugumi/util/fs.hh"
#include "tsugumi/util/log.hh"

namespace tsugumi::history_files {
namespace {
namespace stdfs = std::filesystem;
constexpr std::array kRoots{"runs", "last-inputs", "schemas", "receipts"};

auto root(sql::Db& db) -> stdfs::path {
  return stdfs::path(sqlite3_db_filename(db.get(), "main")).parent_path();
}

auto sync_file(const stdfs::path& path) -> void {
  const int fd = ::open(path.c_str(), O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) throw std::system_error(errno, std::generic_category(), path);
  int result;
  do {
    result = ::fsync(fd);
  } while (result < 0 && errno == EINTR);
  const int error = errno;
  ::close(fd);
  if (result < 0) throw std::system_error(error, std::generic_category(), path);
}

auto check_file(const stdfs::path& path, uint64_t size) -> uint64_t {
  if (!stdfs::is_regular_file(stdfs::symlink_status(path)) ||
      stdfs::hard_link_count(path) != 1)
    throw sql::Error("broken history file: " + path.string());
  const auto actual = stdfs::file_size(path);
  if (actual < size)
    throw sql::Error("history file shorter than committed end: " +
                     path.string());
  return actual;
}

struct Changes {
  std::map<stdfs::path, std::optional<uint64_t>> original;
  std::set<stdfs::path> dirty;
  bool retired = false;
};
// Only the ordered writer may create or extend a history file.
thread_local Changes* writing = nullptr;

auto prune(const stdfs::path& base, stdfs::path dir) -> void {
  while (dir != base && stdfs::is_directory(dir) && stdfs::is_empty(dir)) {
    stdfs::remove(dir);
    dir = dir.parent_path();
    fs::fsync_dir(dir);
  }
}

auto reclaim(sql::Db& db) -> void {
  // Make the removal of all old references durable before unlinking. This
  // also covers generations replaced during a normal (synchronous=NORMAL) run.
  auto check = db.prepare("PRAGMA wal_checkpoint(FULL)");
  if (!check.step() || check.i64(0) != 0)
    throw sql::Error("history checkpoint busy");
  check.reset();
  sql::Transaction transaction(db);
  auto pending = db.prepare(
      "SELECT path FROM pending_file_unlinks EXCEPT SELECT path FROM "
      "history_files");
  while (pending.step()) {
    const auto path = file_path(db, pending.text(0));
    fs::remove_file_durable(path);
    prune(root(db), path.parent_path());
  }
  db.exec("DELETE FROM pending_file_unlinks");
  transaction.commit();
}

auto register_file(sql::Db& db, const std::string& path, uint64_t size,
                   std::string_view run, int category) -> void {
  db.prepare(
        "INSERT INTO history_files VALUES(?,?,?,?) ON CONFLICT(path) DO UPDATE "
        "SET size=excluded.size")
      .bind(1, path)
      .bind(2, size)
      .bind(3, run)
      .bind(4, category)
      .run();
}
}  // namespace

auto file_path(sql::Db& db, const std::string& relative) -> stdfs::path {
  const stdfs::path rel(relative);
  if (!fs::valid_relative_path(relative) ||
      !std::ranges::contains(kRoots, rel.begin()->string()))
    throw sql::Error("invalid history file path: " + relative);
  auto current = root(db);
  for (const auto& part : rel) {
    current /= part;
    if (stdfs::is_symlink(stdfs::symlink_status(current)))
      throw sql::Error("symbolic link in history path: " + current.string());
  }
  return current;
}

auto initialize(sql::Db& db) -> void {
  db.exec(R"SQL(
CREATE TABLE IF NOT EXISTS history_files(
  path TEXT PRIMARY KEY, size INTEGER NOT NULL CHECK(size>=0), run_id TEXT NOT NULL,
  category INTEGER NOT NULL) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS pending_file_unlinks(path TEXT PRIMARY KEY) WITHOUT ROWID;
CREATE TRIGGER IF NOT EXISTS retire_history_file AFTER DELETE ON history_files BEGIN
  INSERT OR IGNORE INTO pending_file_unlinks VALUES(old.path);
END;
)SQL");
}

auto recover(sql::Db& db) -> void {
  reclaim(db);
  std::set<stdfs::path> keep;
  auto rows = db.prepare("SELECT path,size FROM history_files");
  while (rows.step()) {
    const auto path = file_path(db, rows.text(0));
    const auto end = rows.u64(1);
    if (check_file(path, end) > end) {
      stdfs::resize_file(path, end);
      sync_file(path);
    }
    keep.insert(path);
  }
  for (const auto* name : kRoots) {
    const auto dir = file_path(db, name);
    if (!stdfs::exists(dir)) continue;
    std::vector<stdfs::path> dirs;
    for (const auto& entry : stdfs::recursive_directory_iterator(dir)) {
      if (stdfs::is_directory(entry.symlink_status()))
        dirs.push_back(entry.path());
      else if (!keep.contains(entry.path()))
        fs::remove_file_durable(entry.path());
    }
    for (const auto& child : dirs | std::views::reverse)
      if (stdfs::is_empty(child)) stdfs::remove(child);
  }
}

auto write(sql::Db& db, std::shared_mutex& readers,
           const std::function<void()>& work) -> void {
  Changes changes;
  struct Reset {
    ~Reset() { writing = nullptr; }
  } reset;
  writing = &changes;
  try {
    sql::Transaction transaction(db);
    work();
    for (const auto& path : changes.dirty) sync_file(path);
    transaction.commit();
  } catch (...) {
    // SQLite rolled back. Restore every original end before the writer retries.
    for (const auto& [path, size] : changes.original) {
      if (size) {
        check_file(path, *size);
        stdfs::resize_file(path, *size);
        sync_file(path);
      } else {
        fs::remove_file_durable(path);
      }
    }
    throw;
  }
  if (changes.retired ||
      db.prepare("SELECT 1 FROM pending_file_unlinks LIMIT 1").step()) {
    try {
      std::unique_lock lock(readers);
      reclaim(db);
    } catch (const std::exception& error) {
      throw ReclamationError(error.what());
    }
  }
}

auto create(sql::Db& db, const std::string& relative, std::string_view data,
            std::string_view run, int category) -> void {
  const auto path = file_path(db, relative);
  if (!writing || stdfs::exists(path))
    throw sql::Error("history file already exists: " + relative);
  writing->original.emplace(path, std::nullopt);
  fs::write_atomic(path, data, 0600);
  register_file(db, relative, data.size(), run, category);
}

auto append(sql::Db& db, const std::string& relative, std::string_view data,
            std::string_view run, int category) -> uint64_t {
  auto row = db.prepare("SELECT size FROM history_files WHERE path=?");
  if (!row.bind(1, relative).step()) {
    create(db, relative, data, run, category);
    return 0;
  }
  const uint64_t end = row.u64(0);
  const auto path = file_path(db, relative);
  if (!writing || check_file(path, end) != end)
    throw sql::Error("unexpected history file end: " + relative);
  writing->original.try_emplace(path, end);
  writing->dirty.insert(path);
  const int fd = ::open(path.c_str(), O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) throw std::system_error(errno, std::generic_category(), path);
  uint64_t at = end;
  while (!data.empty()) {
    const auto count = ::pwrite(fd, data.data(), data.size(), at);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) {
      const auto error = errno;
      ::close(fd);
      throw std::system_error(error, std::generic_category(), path);
    }
    at += count;
    data.remove_prefix(count);
  }
  ::close(fd);
  register_file(db, relative, at, run, category);
  return end;
}

auto retire(sql::Db& db, std::string_view path) -> void {
  db.prepare("DELETE FROM history_files WHERE path=?").bind(1, path).run();
  writing->retired |= db.changes() != 0;
}

auto read(sql::Db& db, const std::string& relative, uint64_t size,
          uint64_t offset, uint64_t limit) -> std::string {
  const auto path = file_path(db, relative);
  check_file(path, size);
  const auto count = std::min(limit, size - std::min(size, offset));
  auto bytes = fs::read_range(path, offset, count);
  if (!bytes || bytes->size() != count)
    throw sql::Error("broken history file: " + relative);
  return std::move(*bytes);
}
auto read_registered(sql::Db& db, const std::string& path) -> std::string {
  auto row = db.prepare("SELECT size FROM history_files WHERE path=?");
  if (!row.bind(1, path).step())
    throw sql::Error("missing history file record: " + path);
  return read(db, path, row.u64(0));
}
}  // namespace tsugumi::history_files
