#include "history_files.hh"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <map>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <system_error>
#include <vector>

#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"

namespace tsugumi::history_files {
namespace {
namespace stdfs = std::filesystem;
constexpr std::array kRoots{"runs", "last-inputs", "schemas", "receipts"};

constexpr char kRootClient[] = "tsugumi.history_files.root";

auto root(sql::Db& db) -> stdfs::path {
  if (const auto* folder = static_cast<const stdfs::path*>(
          sqlite3_get_clientdata(db.get(), kRootClient)))
    return *folder;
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

// A history file's record: its kind and the integer keys of its owner, with
// `name` holding a digest or UUID where the file is named by one.
enum Kind : int {
  kValue = 1,       // runs/<run>/values/<card>/@<invocation>/<in|out>/<port>.fb[.<generation>]
  kLog = 2,         // runs/<run>/logs/<stream>.log
  kLogTail = 3,     // runs/<run>/logs/<stream>.log.partial-<uuid>
  kPicture = 4,     // runs/<run>/pictures/<session>.png
  kDiagnostic = 5,  // runs/<run>/diagnostics/<sha256>.txt
  kSchema = 6,      // schemas/<sha256>.bfbs
  kLastInput = 7,   // last-inputs/<uuid>
  kReceipt = 8,     // receipts/<uuid>
};

struct Key {
  int kind = 0;
  int64_t run = 0, card = 0, invocation = 0;
  // kValue: generation << 33 | port << 1 | side; a log's stream.
  int64_t key = 0;
  std::string name;
};

constexpr std::array kStreams{"output", "build", "journal"};

auto parse_number(std::string_view text) -> int64_t {
  int64_t value = 0;
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || end != text.data() + text.size() || value < 0 ||
      (text.size() > 1 && text.front() == '0'))
    throw sql::Error("invalid history file name");
  return value;
}

auto hex_bytes(std::string_view hex) -> std::string {
  if (hex.size() % 2 || hex.find_first_not_of("0123456789abcdef") != hex.npos)
    throw sql::Error("invalid history file name");
  std::string bytes(hex.size() / 2, '\0');
  for (size_t i = 0; i < bytes.size(); ++i)
    std::from_chars(hex.data() + 2 * i, hex.data() + 2 * i + 2,
                    reinterpret_cast<uint8_t&>(bytes[i]), 16);
  return bytes;
}

auto stream_index(std::string_view name) -> int64_t {
  const auto found = std::ranges::find(kStreams, name);
  if (found == kStreams.end()) throw sql::Error("unknown history log");
  return found - kStreams.begin();
}

auto run_seq(sql::Db& db, const std::string& run_id) -> int64_t {
  auto row = db.prepare("SELECT seq FROM runs WHERE run_id=?");
  if (!row.bind(1, run_id).step())
    throw sql::Error("history file of an unknown run " + run_id);
  return row.i64(0);
}

auto run_id(sql::Db& db, int64_t run) -> std::string {
  auto row = db.prepare("SELECT run_id FROM runs WHERE seq=?");
  if (!row.bind(1, run).step()) throw sql::Error("history file of no run");
  return row.text(0);
}

auto key_of(sql::Db& db, std::string_view path) -> Key {
  std::vector<std::string> parts;
  for (const auto& part : stdfs::path(path)) parts.push_back(part.string());
  Key k;
  const auto ends = [](std::string_view text, std::string_view suffix) {
    return text.size() > suffix.size() && text.ends_with(suffix);
  };
  if (parts.size() == 2 && parts[0] == "schemas" && ends(parts[1], ".bfbs")) {
    k.kind = kSchema;
    k.name = hex_bytes(parts[1].substr(0, parts[1].size() - 5));
    return k;
  }
  if (parts.size() == 2 && parts[0] == "last-inputs") {
    k.kind = kLastInput;
    k.name = uuid_bytes(parts[1]);
    return k;
  }
  if (parts.size() == 2 && parts[0] == "receipts") {
    k.kind = kReceipt;
    k.name = uuid_bytes(parts[1]);
    return k;
  }
  if (parts.size() < 4 || parts[0] != "runs")
    throw sql::Error("invalid history file path " + std::string(path));
  k.run = run_seq(db, parts[1]);
  const auto& file = parts.back();
  if (parts[2] == "logs" && parts.size() == 4) {
    const auto dot = file.find('.');
    if (dot == std::string::npos) throw sql::Error("invalid history log");
    k.key = stream_index(std::string_view(file).substr(0, dot));
    const auto rest = std::string_view(file).substr(dot);
    if (rest == ".log") {
      k.kind = kLog;
    } else if (rest.starts_with(".log.partial-")) {
      k.kind = kLogTail;
      k.name = uuid_bytes(rest.substr(13));
    } else {
      throw sql::Error("invalid history log");
    }
    return k;
  }
  if (parts[2] == "pictures" && parts.size() == 4 && ends(file, ".png")) {
    k.kind = kPicture;
    k.name = uuid_bytes(std::string_view(file).substr(0, file.size() - 4));
    return k;
  }
  if (parts[2] == "diagnostics" && parts.size() == 4 && ends(file, ".txt")) {
    k.kind = kDiagnostic;
    k.name = hex_bytes(std::string_view(file).substr(0, file.size() - 4));
    return k;
  }
  if (parts[2] == "values" && parts.size() >= 7) {
    k.kind = kValue;
    const auto& side = parts[parts.size() - 2];
    const auto& at = parts[parts.size() - 3];
    if ((side != "in" && side != "out") || !at.starts_with("@"))
      throw sql::Error("invalid history value path");
    std::string card;
    for (size_t i = 3; i + 3 < parts.size(); ++i)
      card += (card.empty() ? "" : "/") + parts[i];
    auto row =
        db.prepare("SELECT card FROM run_cards WHERE run=? AND path=?");
    if (!row.bind(1, k.run).bind(2, card).step())
      throw sql::Error("history value of an unknown Card");
    k.card = row.i64(0);
    k.invocation = parse_number(std::string_view(at).substr(1));
    const auto fb = file.find(".fb");
    if (fb == std::string::npos) throw sql::Error("invalid history value");
    const auto port = parse_number(std::string_view(file).substr(0, fb));
    const auto tail = std::string_view(file).substr(fb + 3);
    const auto generation =
        tail.empty() ? 0
                     : (tail.front() == '.'
                            ? parse_number(tail.substr(1))
                            : throw sql::Error("invalid history value"));
    k.key = generation << 33 | port << 1 | (side == "out" ? 1 : 0);
    return k;
  }
  throw sql::Error("invalid history file path " + std::string(path));
}

auto path_of(sql::Db& db, const Key& k) -> std::string {
  switch (k.kind) {
    case kSchema:
      return "schemas/" + crypto::hex(k.name.data(), k.name.size()) + ".bfbs";
    case kLastInput:
      return "last-inputs/" + uuid_text(k.name);
    case kReceipt:
      return "receipts/" + uuid_text(k.name);
    default:
      break;
  }
  const auto base = "runs/" + run_id(db, k.run) + "/";
  switch (k.kind) {
    case kLog:
      return base + "logs/" + kStreams.at(k.key) + ".log";
    case kLogTail:
      return base + "logs/" + kStreams.at(k.key) + ".log.partial-" +
             uuid_text(k.name);
    case kPicture:
      return base + "pictures/" + uuid_text(k.name) + ".png";
    case kDiagnostic:
      return base + "diagnostics/" + crypto::hex(k.name.data(), k.name.size()) +
             ".txt";
    case kValue: {
      auto row =
          db.prepare("SELECT path FROM run_cards WHERE run=? AND card=?");
      if (!row.bind(1, k.run).bind(2, k.card).step())
        throw sql::Error("history value of an unknown Card");
      auto path = base + "values/" + row.text(0) + "/@" +
                  std::to_string(k.invocation) + (k.key & 1 ? "/out/" : "/in/") +
                  std::to_string((k.key >> 1) & 0xffffffff) + ".fb";
      if (const auto generation = k.key >> 33)
        path += "." + std::to_string(generation);
      return path;
    }
    default:
      throw sql::Error("invalid history file kind");
  }
}

constexpr const char* kKeyWhere =
    "kind=? AND run=? AND card=? AND invocation=? AND key=? AND name=?";

auto bind_key(sql::Stmt& st, int first, const Key& k) -> sql::Stmt& {
  return st.bind(first, k.kind)
      .bind(first + 1, k.run)
      .bind(first + 2, k.card)
      .bind(first + 3, k.invocation)
      .bind(first + 4, k.key)
      .bind_blob(first + 5, k.name);
}

auto key_row(const sql::Stmt& st, int first) -> Key {
  return {static_cast<int>(st.i64(first)), st.i64(first + 1),
          st.i64(first + 2),             st.i64(first + 3),
          st.i64(first + 4),             st.blob(first + 5)};
}

auto stored_size(sql::Db& db, const Key& k) -> std::optional<uint64_t> {
  auto row = db.prepare(std::string("SELECT size FROM history_files WHERE ") +
                        kKeyWhere);
  bind_key(row, 1, k);
  if (!row.step()) return std::nullopt;
  return row.u64(0);
}

struct Changes {
  std::map<stdfs::path, std::optional<uint64_t>> original;
  std::set<stdfs::path> dirty;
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
  auto pending = db.prepare("SELECT path FROM pending_file_unlinks");
  while (pending.step()) {
    // A retired path recorded again in the meantime stays.
    try {
      if (size(db, pending.text(0))) continue;
    } catch (const sql::Error&) {
    }
    const auto path = file_path(db, pending.text(0));
    fs::remove_file_durable(path);
    prune(root(db), path.parent_path());
  }
  db.exec("DELETE FROM pending_file_unlinks");
  transaction.commit();
}

auto register_file(sql::Db& db, const Key& k, uint64_t size) -> void {
  auto st = db.prepare(
      "INSERT INTO history_files VALUES(?,?,?,?,?,?,?) ON CONFLICT DO UPDATE "
      "SET size=excluded.size");
  bind_key(st, 1, k).bind(7, size).run();
}

// Removes the records and leaves their paths for reclamation after commit.
auto retire_rows(sql::Db& db, const std::string& where,
                 const std::function<void(sql::Stmt&)>& bind) -> void {
  std::vector<Key> keys;
  {
    auto rows = db.prepare(
        "SELECT kind, run, card, invocation, key, name FROM history_files "
        "WHERE " + where);
    bind(rows);
    while (rows.step()) keys.push_back(key_row(rows, 0));
  }
  auto pending =
      db.prepare("INSERT OR IGNORE INTO pending_file_unlinks VALUES(?)");
  auto remove =
      db.prepare(std::string("DELETE FROM history_files WHERE ") + kKeyWhere);
  for (const auto& k : keys) {
    pending.reset();
    pending.bind(1, path_of(db, k)).run();
    remove.reset();
    bind_key(remove, 1, k).run();
  }
}
}  // namespace

auto owns_directory(std::string_view name) -> bool {
  return std::ranges::contains(kRoots, name);
}

auto file_path(sql::Db& db, const std::string& relative) -> stdfs::path {
  const stdfs::path rel(relative);
  if (!fs::valid_relative_path(relative) ||
      !owns_directory(rel.begin()->string()))
    throw sql::Error("invalid history file path: " + relative);
  auto current = root(db);
  for (const auto& part : rel) {
    current /= part;
    if (stdfs::is_symlink(stdfs::symlink_status(current)))
      throw sql::Error("symbolic link in history path: " + current.string());
  }
  return current;
}

auto set_root(sql::Db& db, const stdfs::path* folder) -> void {
  sqlite3_set_clientdata(db.get(), kRootClient,
                         const_cast<stdfs::path*>(folder), nullptr);
}

auto initialize(sql::Db& db) -> void {
  // pending_file_unlinks holds the derived paths of files retired by a
  // committed transaction until they are reclaimed right after it.
  db.exec(R"SQL(
CREATE TABLE IF NOT EXISTS history_files(
  kind INTEGER NOT NULL, run INTEGER NOT NULL, card INTEGER NOT NULL,
  invocation INTEGER NOT NULL, key INTEGER NOT NULL, name BLOB NOT NULL,
  size INTEGER NOT NULL CHECK(size>=0),
  PRIMARY KEY(kind, run, card, invocation, key, name)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS pending_file_unlinks(path TEXT PRIMARY KEY) WITHOUT ROWID;
)SQL");
}

auto uuid_bytes(std::string_view text) -> std::string {
  if (!crypto::is_uuid(text)) throw sql::Error("invalid UUID");
  std::string hex;
  for (const auto c : text)
    if (c != '-') hex += c;
  return hex_bytes(hex);
}

auto uuid_text(std::string_view bytes) -> std::string {
  if (bytes.size() != 16) throw sql::Error("invalid UUID bytes");
  const auto h = crypto::hex(bytes.data(), bytes.size());
  return h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" +
         h.substr(16, 4) + "-" + h.substr(20, 12);
}

auto retire_run(sql::Db& db, int64_t run, std::optional<Category> category)
    -> void {
  std::string where = "run=?1";
  if (category == Category::values)
    where += " AND kind=" + std::to_string(kValue);
  else if (category == Category::views)
    where += " AND kind=" + std::to_string(kPicture);
  else if (category == Category::logs)
    where += " AND kind IN (" + std::to_string(kLog) + "," +
             std::to_string(kLogTail) + ") AND key=" +
             std::to_string(stream_index("output"));
  retire_rows(db, where, [&](sql::Stmt& st) { st.bind(1, run); });
}

auto run_size(sql::Db& db, int64_t run) -> uint64_t {
  auto row = db.prepare(
      "SELECT coalesce(sum(size),0) FROM history_files WHERE run=?");
  row.bind(1, run).step();
  return row.u64(0);
}

auto size(sql::Db& db, const std::string& path) -> std::optional<uint64_t> {
  return stored_size(db, key_of(db, path));
}

auto recover(sql::Db& db) -> void {
  reclaim(db);
  std::set<stdfs::path> keep;
  auto rows = db.prepare(
      "SELECT kind, run, card, invocation, key, name, size FROM history_files");
  while (rows.step()) {
    const auto path = file_path(db, path_of(db, key_row(rows, 0)));
    const auto end = rows.u64(6);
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
  try {
    if (db.prepare("SELECT 1 FROM pending_file_unlinks LIMIT 1").step()) {
      std::unique_lock lock(readers);
      reclaim(db);
    }
  } catch (const std::exception& error) {
    throw ReclamationError(error.what());
  }
}

auto create(sql::Db& db, const std::string& relative, std::string_view data)
    -> void {
  const auto k = key_of(db, relative);
  if (path_of(db, k) != relative)
    throw sql::Error("history file path is not canonical: " + relative);
  const auto path = file_path(db, relative);
  if (!writing || stdfs::exists(path))
    throw sql::Error("history file already exists: " + relative);
  writing->original.emplace(path, std::nullopt);
  fs::write_atomic(path, data, 0600);
  register_file(db, k, data.size());
}

auto append(sql::Db& db, const std::string& relative, std::string_view data)
    -> uint64_t {
  const auto k = key_of(db, relative);
  const auto stored = stored_size(db, k);
  if (!stored) {
    create(db, relative, data);
    return 0;
  }
  const uint64_t end = *stored;
  const auto path = file_path(db, relative);
  if (!writing) throw sql::Error("history append outside a writer transaction");
  if (check_file(path, end) > end) stdfs::resize_file(path, end);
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
  register_file(db, k, at);
  return end;
}

auto retire(sql::Db& db, std::string_view path) -> void {
  const auto k = key_of(db, path);
  retire_rows(db, kKeyWhere, [&](sql::Stmt& st) { bind_key(st, 1, k); });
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
  const auto stored = size(db, path);
  if (!stored) throw sql::Error("missing history file record: " + path);
  return read(db, path, *stored);
}
}  // namespace tsugumi::history_files
