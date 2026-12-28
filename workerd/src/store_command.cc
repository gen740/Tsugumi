// `tsugumi-workerd store gc`: a person's cleanup of the worker's private Nix
// store. Nothing starts it but a person, from the CLI or the dashboard.
#include "store_command.hh"

#include <fcntl.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <format>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

#include "tsugumi/util/fd.hh"
#include "journal.hh"
#include "nix_store.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/text.hh"

extern char** environ;

namespace tsugumi::workerd {
namespace {
namespace D = Tsugumi::WorkerDashboard;

constexpr std::string_view kUsage =
    "usage: tsugumi-workerd store gc [--state-dir DIR]\n";

// Held by the cleanup's process for its whole life.
auto RunLock(const stdfs::path& root) -> stdfs::path {
  return root / "store" / "collection.lock";
}
auto RecordPath(const stdfs::path& root) -> stdfs::path {
  return root / "store" / "collection.fb";
}

auto OpenRunLock(const stdfs::path& root) -> Fd {
  Fd fd(::open(RunLock(root).c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW,
               0600));
  if (fd.value < 0)
    throw std::runtime_error("cannot open the Nix store cleanup lock");
  return fd;
}
// Whether a cleanup's process holds its lock now.
auto Running(const stdfs::path& root) -> bool {
  const auto fd = OpenRunLock(root);
  if (::flock(fd.value, LOCK_SH | LOCK_NB) == 0) return false;
  return errno == EWOULDBLOCK;
}

auto FreeBytes(const stdfs::path& root) -> uint64_t {
  struct statvfs fs{};
  if (::statvfs(root.c_str(), &fs) != 0) return 0;
  return static_cast<uint64_t>(fs.f_bavail) * fs.f_frsize;
}
auto Size(uint64_t bytes) -> std::string {
  constexpr const char* units[] = {"B", "KB", "MB", "GB", "TB"};
  double value = static_cast<double>(bytes);
  size_t unit = 0;
  while (value >= 1000 && unit + 1 < std::size(units)) {
    value /= 1000;
    ++unit;
  }
  return std::format("{:.1f} {}", value, units[unit]);
}

auto Save(const stdfs::path& root, const D::StoreCollectionT& record) -> void {
  fs::write_atomic(RecordPath(root), flat::encode<D::StoreCollection>(record),
                   0600);
}

// The cleanup itself, in this process. Returns the exit code.
auto Collect(const stdfs::path& root) -> int {
  private_directory(root / "store");
  const auto lock = OpenRunLock(root);
  if (::flock(lock.value, LOCK_EX | LOCK_NB) != 0)
    throw std::runtime_error(
        "a cleanup of this worker's Nix store is already running");
  D::StoreCollectionT record;
  record.state = D::StoreCollectionState::waiting;
  record.started = text::utc(std::chrono::floor<std::chrono::seconds>(
      std::chrono::system_clock::now()));
  record.free_before = FreeBytes(root);
  Save(root, record);
  try {
    const auto collected = RemoteWorkerStore::collect_garbage(
        root / "store",
        [] {
          std::cout << "Waiting for the jobs preparing their Nix environment "
                       "to finish it.\n"
                    << std::flush;
        },
        [&](uint64_t roots) {
          record.state = D::StoreCollectionState::collecting;
          record.kept_roots = roots;
          Save(root, record);
          std::cout << "Cleaning up the Nix store, keeping what " << roots
                    << " running job" << (roots == 1 ? "" : "s") << " use.\n"
                    << std::flush;
        });
    record.state = D::StoreCollectionState::done;
    record.deleted_paths = collected.paths;
    record.build_directories = collected.build_directories;
    record.freed_bytes = collected.bytes;
    record.free_after = FreeBytes(root);
    record.finished = text::utc(std::chrono::floor<std::chrono::seconds>(
        std::chrono::system_clock::now()));
    Save(root, record);
    std::cout << "Deleted " << collected.paths << " store paths and "
              << collected.build_directories
              << " left-over build directories and freed "
              << Size(collected.bytes) << ". Free space "
              << Size(record.free_before) << " -> " << Size(record.free_after)
              << ".\n";
    return 0;
  } catch (const std::exception& error) {
    record.state = D::StoreCollectionState::failed;
    record.error = error.what();
    record.free_after = FreeBytes(root);
    record.finished = text::utc(std::chrono::floor<std::chrono::seconds>(
        std::chrono::system_clock::now()));
    Save(root, record);
    throw;
  }
}
}  // namespace

auto store_collection(const stdfs::path& root) -> D::StoreCollectionT {
  D::StoreCollectionT record;
  record.state = D::StoreCollectionState::none;
  const auto bytes = fs::read_file(RecordPath(root));
  if (!bytes) return record;
  auto saved = flat::decode<D::StoreCollection>(*bytes);
  if (!saved) {
    record.state = D::StoreCollectionState::failed;
    record.error = "the record of the last cleanup is unreadable";
    return record;
  }
  if ((saved->state == D::StoreCollectionState::waiting ||
       saved->state == D::StoreCollectionState::collecting) &&
      !Running(root))
    saved->state = D::StoreCollectionState::interrupted;
  return std::move(*saved);
}

auto start_store_collection(const stdfs::path& root,
                            const std::string& executable) -> void {
  private_directory(root / "store");
  if (Running(root))
    throw std::runtime_error(
        "a cleanup of this worker's Nix store is already running");
  std::vector<std::string> args{executable, "store", "gc", "--state-dir",
                                root.string()};
  std::vector<char*> argv;
  for (auto& arg : args) argv.push_back(arg.data());
  argv.push_back(nullptr);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_addopen(&actions, 1,
                                   (root / "store" / "collection.log").c_str(),
                                   O_WRONLY | O_CREAT | O_TRUNC, 0600);
  posix_spawn_file_actions_adddup2(&actions, 1, 2);
  posix_spawnattr_t attr;
  posix_spawnattr_init(&attr);
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
  pid_t pid = -1;
  const int rc =
      ::posix_spawn(&pid, argv[0], &actions, &attr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  posix_spawnattr_destroy(&attr);
  if (rc != 0)
    throw std::runtime_error("cannot start the Nix store cleanup: " +
                             std::string(std::strerror(rc)));
}

auto store_main(stdfs::path root, std::span<char*> args) -> int {
  if (args.empty() || std::string_view(args[0]) != "gc") {
    std::cerr << kUsage;
    return 2;
  }
  for (size_t i = 1; i < args.size(); ++i) {
    if (std::string_view(args[i]) == "--state-dir" && i + 1 < args.size()) {
      root = args[++i];
    } else {
      std::cerr << kUsage;
      return 2;
    }
  }
  if (!root.is_absolute())
    throw std::runtime_error("the state directory must be an absolute path");
  if (!stdfs::is_directory(root))
    throw std::runtime_error("no remote worker state in " + root.string());
  return Collect(root);
}

}  // namespace tsugumi::workerd
