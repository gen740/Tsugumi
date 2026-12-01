#include "history_copy.hh"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <optional>
#include <string>
#include <system_error>

#include "tsugumi/util/fs.hh"
#include "tsugumi/util/log.hh"
#include "tsugumi/util/sqlite.hh"

namespace tsugumi::history_copy {
namespace {
namespace stdfs = std::filesystem;

constexpr char kDatabase[] = "runs.sqlite";
// In the database's folder: the newest mark, written after the last copy
// when the environment stopped.
constexpr char kCopied[] = "runs.sqlite.copied";

auto sibling(const stdfs::path& database, std::string_view suffix)
    -> stdfs::path {
  auto path = database;
  path += suffix;
  return path;
}

// Whether the database keeps marks: one in an older format may not, and
// the schema check reports it when the history opens.
auto keeps_marks(sql::Db& db) -> bool {
  return db
      .prepare("SELECT 1 FROM sqlite_schema WHERE type='table' AND "
               "name='history_copies'")
      .step();
}

// The newest mark a database holds; none for a missing one or one without
// marks. A database that cannot be read is an error.
auto newest_mark(const stdfs::path& database) -> std::optional<std::string> {
  if (!stdfs::exists(database)) return std::nullopt;
  sql::Db db(database.string());
  if (!keeps_marks(db)) return std::nullopt;
  auto row =
      db.prepare("SELECT token FROM history_copies ORDER BY seq DESC LIMIT 1");
  if (row.step()) return row.blob(0);
  return std::nullopt;
}

auto holds(const stdfs::path& database, const std::string& mark) -> bool {
  if (!stdfs::exists(database)) return false;
  sql::Db db(database.string());
  return keeps_marks(db) &&
         db.prepare("SELECT 1 FROM history_copies WHERE token=?")
             .bind_blob(1, mark)
             .step();
}

auto sync_file(const stdfs::path& path) -> void {
  const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) throw std::system_error(errno, std::generic_category(), path);
  int result;
  do {
    result = ::fsync(fd);
  } while (result < 0 && errno == EINTR);
  const int error = errno;
  ::close(fd);
  if (result < 0) throw std::system_error(error, std::generic_category(), path);
}

// A database file's companions belong to the file they were made for.
auto remove_companions(const stdfs::path& database) -> void {
  for (const auto* suffix : {"-wal", "-shm", "-journal"})
    stdfs::remove(sibling(database, suffix));
}

}  // namespace

auto write(const stdfs::path& database, const stdfs::path& target) -> void {
  const auto writing = sibling(target, ".writing");
  stdfs::remove(writing);
  remove_companions(writing);
  {
    sql::Db source(database.string());
    source.prepare("VACUUM INTO ?").bind(1, writing.string()).run();
  }
  sync_file(writing);
  remove_companions(target);
  stdfs::rename(writing, target);
  fs::fsync_dir(target.parent_path());
}

auto settle(const stdfs::path& state, const stdfs::path& folder) -> void {
  if (folder.empty()) return;
  const auto copy = state / kDatabase;
  const auto database = folder / kDatabase;
  const auto mark = newest_mark(copy);
  if (!mark || fs::read_file(folder / kCopied) == *mark ||
      !holds(database, *mark))
    return;
  log::info("history: the project's copy lags the database; copying");
  write(database, copy);
}

auto place(const stdfs::path& state, const stdfs::path& folder)
    -> HistoryPlace {
  const auto copy = state / kDatabase;
  if (folder.empty()) return {copy, state, {}};
  stdfs::create_directories(folder);
  const auto database = folder / kDatabase;
  stdfs::remove(sibling(database, ".writing"));
  stdfs::remove(sibling(copy, ".writing"));
  if (!stdfs::exists(copy)) {
    // No copy: a new project, or its history was moved aside.
    remove_companions(database);
    stdfs::remove(database);
  } else if (const auto mark = newest_mark(copy);
             !mark || !holds(database, *mark)) {
    log::info("history: opening from the project's copy");
    write(copy, database);
  }
  fs::remove_file_durable(folder / kCopied);
  return {database, state, copy};
}

auto mark_copied(const HistoryPlace& place) -> void {
  if (const auto mark = newest_mark(place.database))
    fs::write_atomic(place.database.parent_path() / kCopied, *mark, 0600);
}

}  // namespace tsugumi::history_copy
