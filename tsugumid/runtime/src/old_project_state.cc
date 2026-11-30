#include "old_project_state.hh"

#include <unistd.h>

#include <cstdlib>
#include <ctime>
#include <format>
#include <set>

#include "history.hh"
#include "history_files.hh"
#include "store.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/log.hh"
#include "versions.hh"

namespace tsugumi {
namespace {
namespace f = std::filesystem;

constexpr const char* kIntent = ".old-state-intent";
constexpr const char* kNotice = ".old-state-notice";
constexpr const char* kStaging = ".move-old-state";
constexpr const char* kSidecars[] = {"", "-wal", "-shm", "-journal"};

auto present(const f::path& path) -> bool {
  return f::exists(f::symlink_status(path));
}

enum class Unit { independent, document, runs };
auto owner(const std::string& name) -> Unit {
  for (const auto* suffix : kSidecars) {
    if (name == std::string("document.sqlite") + suffix) return Unit::document;
    if (name == std::string("runs.sqlite") + suffix) return Unit::runs;
  }
  if (name == "document-files" || name == "checkout.bin" ||
      Versions::checkout_scratch_name(name))
    return Unit::document;
  if (history_files::owns_directory(name) || name == "artifacts" ||
      name == "artifact-invocations" || name == "logs")
    return Unit::runs;
  return Unit::independent;
}

// An older store can still have a readable file index. Only its named
// payloads belong to history. Project documents, other core/host stores and
// earlier archives cannot become history through a path in a database.
auto private_root(std::string name) -> bool {
  // macOS project volumes commonly fold ASCII case.
  for (char& c : name)
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  return name.starts_with('.') || name.starts_with("old-") ||
         name.starts_with("checkout-") || name.find(".sqlite") != name.npos ||
         name == "project-id" || name == "card-ids" ||
         name == "tsugumid.lock" || name == "agent.lock" ||
         name == "sessions" || name == "view" || name == "cache" ||
         name == "uploads" || name == "layout.bin" ||
         owner(name) == Unit::document;
}

auto collect_file_references(sql::Db& db, std::set<f::path>& extra) -> void {
  for (const auto* table :
       {"history_files", "pending_file_unlinks", "artifacts", "ivalues",
        "view_pictures", "last_inputs", "receipts"}) {
    const std::string column =
        std::string_view(table) == "artifacts" ? "location" : "path";
    auto column_exists = db.prepare(
        "SELECT 1 FROM pragma_table_list t JOIN pragma_table_xinfo(t.name) c "
        "WHERE t.schema='main' AND t.type='table' AND t.name=? AND c.name=?");
    if (!column_exists.bind(1, table).bind(2, column).step()) continue;
    auto files = db.prepare("SELECT DISTINCT " + column + " FROM " + table +
                            " WHERE " + column + " IS NOT NULL");
    while (files.step()) {
      auto name = files.text(0);
      if (name.starts_with(".tsugumi/")) name.erase(0, 9);
      if (name.empty()) continue;
      if (!fs::valid_relative_path(name))
        throw fs::Error("Invalid saved history path");
      const f::path path(name);
      const auto root = path.begin()->string();
      if (private_root(root))
        throw fs::Error("History references private state: " + name);
      if (owner(root) != Unit::runs) extra.insert(path);
    }
  }
}

// immutable=1 prevents even read-only SQLite from creating shared-memory
// files for a clean WAL-mode database. It ignores journals, so inspect a
// private snapshot instead when a writer left a journal behind.
auto inspect(const f::path& path, sql::Db::Schema schema,
             std::set<f::path>* extra) -> std::vector<std::string> {
  if (!present(path)) return {};
  for (const auto* suffix : kSidecars) {
    const auto status = f::symlink_status(path.string() + suffix);
    if (f::exists(status) && !f::is_regular_file(status))
      throw fs::Error("Invalid project database file: " + path.string() +
                      suffix);
  }
  const auto check = [&](sql::Db& db) {
    auto stale =
        db.inspect_schema(schema, sql::Db::MissingTables::Report).second;
    if (!stale.empty() && extra) collect_file_references(db, *extra);
    return stale;
  };
  if (!present(path.string() + "-wal") &&
      !present(path.string() + "-journal")) {
    std::string uri = "file:";
    for (unsigned char c : path.string()) {
      if (c == '%' || c == '?' || c == '#')
        uri += std::format("%{:02X}", c);
      else
        uri += static_cast<char>(c);
    }
    sql::Db db(uri + "?immutable=1", true);
    return check(db);
  }
  auto temp = (f::temp_directory_path() / "tsugumi-schema-XXXXXX").string();
  if (!::mkdtemp(temp.data()))
    throw std::system_error(errno, std::generic_category(), "schema snapshot");
  struct Cleanup {
    f::path dir;
    ~Cleanup() {
      std::error_code error;
      f::remove_all(dir, error);
    }
  } cleanup{temp};
  const auto copy = cleanup.dir / path.filename();
  for (const auto* suffix : {"", "-wal", "-journal"}) {
    if (!present(path.string() + suffix)) continue;
    const f::path snapshot = copy.string() + suffix;
    f::copy_file(path.string() + suffix, snapshot);
    // SQLite may need to replay a journal even for a read-only original.
    f::permissions(snapshot, f::perms::owner_write, f::perm_options::add);
  }
  sql::Db db(copy.string());
  return check(db);
}

// The directory itself is the undo log. A crash before publication leaves
// exactly the names still to restore. Never inspect a published archive.
auto undo(const f::path& state, const f::path& stage) -> void {
  if (!f::is_directory(f::symlink_status(stage)))
    throw fs::Error("Invalid project state staging directory");
  const auto restore = [&](const auto& self, const f::path& from,
                           const f::path& to) -> void {
    if (!present(to)) {
      f::rename(from, to);
    } else {
      if (!f::is_directory(f::symlink_status(from)) ||
          !f::is_directory(f::symlink_status(to)))
        throw fs::Error("Cannot restore staged project state: " + to.string());
      for (const auto& child : f::directory_iterator(from))
        self(self, child.path(), to / child.path().filename());
      f::remove(from);
    }
    fs::fsync_dir(to.parent_path());
    fs::fsync_dir(from.parent_path());
  };
  for (const auto& entry : f::directory_iterator(stage)) {
    const auto name = entry.path().filename();
    if (owner(name.string()) == Unit::independent &&
        private_root(name.string()))
      throw fs::Error("Invalid staged project state: " + name.string());
    restore(restore, entry.path(), state / name);
  }
  f::remove(stage);
  fs::fsync_dir(state);
}
}  // namespace

auto check_project_stores(const f::path& state, bool move_aside,
                          const std::string& fault) -> std::string {
  const auto stage = state / kStaging;
  if (present(stage)) {
    fs::remove_file_durable(state / kIntent);
    undo(state, stage);
  } else if (present(state / kIntent)) {
    // Publication committed before the process stopped. Deliver its notice.
    f::rename(state / kIntent, state / kNotice);
    fs::fsync_dir(state);
  }
  std::set<Unit> affected;
  std::set<f::path> extra;
  std::string diagnostic;
  const auto probe = [&](auto unit, auto file, sql::Db::Schema schema) {
    auto tables = inspect(state / file, schema,
                          move_aside && unit == Unit::runs ? &extra : nullptr);
    if (tables.empty()) return;
    affected.insert(unit);
    if (!diagnostic.empty()) diagnostic += "\n";
    diagnostic += sql::StaleSchema(file, std::move(tables)).what();
  };
  probe(Unit::document, "document.sqlite", Store::init_schema);
  probe(Unit::runs, "runs.sqlite", History::init_schema);
  if (affected.empty()) return {};
  if (!move_aside) throw OldProjectState(diagnostic);
  if (present(state / kNotice)) pending_project_move(state);

  std::set<f::path> names;
  for (const auto& entry : f::directory_iterator(state)) {
    const auto name = entry.path().filename();
    if (affected.contains(owner(name.string()))) names.insert(name);
  }
  for (const auto& path : extra) {
    auto parent = state;
    for (const auto& component : path.parent_path()) {
      parent /= component;
      if (f::is_symlink(f::symlink_status(parent)))
        throw fs::Error("Symbolic link in saved history path: " +
                        path.string());
    }
    if (!present(state / path)) continue;
    bool covered = false;
    for (auto prefix = path.parent_path(); !prefix.empty();
         prefix = prefix.parent_path())
      if (names.contains(prefix)) covered = true;
    if (!covered) names.insert(path);
  }
  auto now = fault == "old_state_clock" ? std::time_t{} : std::time(nullptr);
  std::tm utc{};
  char stamp[32];
  if (!gmtime_r(&now, &utc) ||
      !std::strftime(stamp, sizeof stamp, "%Y%m%dT%H%M%SZ", &utc))
    throw fs::Error("Cannot timestamp the old project state");
  const std::string prefix = std::string("old-") + stamp;
  auto target = state / prefix;
  for (unsigned n = 1; present(target); ++n)
    target = state / (prefix + "-" + std::to_string(n));
  const auto relative = (state.filename() / target.filename()).string();
  if (!f::create_directory(stage))
    throw fs::Error("Cannot stage old project state");
  try {
    fs::fsync_dir(state);
    for (const auto& name : names) {
      auto directory = stage;
      for (const auto& component : name.parent_path()) {
        directory /= component;
        if (f::create_directory(directory))
          fs::fsync_dir(directory.parent_path());
      }
      f::rename(state / name, stage / name);
      fs::fsync_dir(directory);
      fs::fsync_dir((state / name).parent_path());
      if (fault == "old_state_crash") ::_exit(97);
    }
    fs::fsync_dir(stage);
    fs::fsync_dir(state);
    fs::write_atomic(state / kIntent, target.filename().string(), 0600);
    if (fault == "old_state_move") throw fs::Error("Injected move failure");
    f::rename(stage, target);
    try {
      fs::fsync_dir(state);
      f::rename(state / kIntent, state / kNotice);
    } catch (...) {
      f::rename(target, stage);
      throw;
    }
  } catch (...) {
    if (present(state / kIntent)) fs::remove_file_durable(state / kIntent);
    undo(state, stage);
    throw;
  }
  // The archive and its intent are durable. If the notice rename is lost,
  // startup completes it from the intent.
  try {
    fs::fsync_dir(state);
  } catch (const std::exception& error) {
    log::warn(error.what());
  }
  return relative;
}
auto pending_project_move(const f::path& state) -> std::string {
  if (!present(state / kNotice)) return {};
  // Only display the saved relative name, never resolve it or enter it.
  if (!f::is_regular_file(f::symlink_status(state / kNotice)))
    throw fs::Error("Invalid old project state notice");
  auto notice = fs::read_range_inside(state, state / kNotice, 0, 128);
  if (!notice || notice->size > 128 || !notice->bytes.starts_with("old-") ||
      notice->bytes.find_first_not_of("old-0123456789TZ") != std::string::npos)
    throw fs::Error("Invalid old project state notice");
  return (state.filename() / notice->bytes).string();
}
auto acknowledge_project_move(const f::path& state) -> void {
  fs::remove_file_durable(state / kNotice);
}
}  // namespace tsugumi
