#pragma once

// The environment service's shared state. Only hostd/src/environment*.cc
// include this header.

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "host/environment.hh"

namespace tsugumi::host {
namespace H = Tsugumi::Host;

struct FileIdentity {
  dev_t device;
  ino_t inode;

  auto operator==(const FileIdentity&) const -> bool = default;

  static auto Read(const std::filesystem::path& path)
      -> std::optional<FileIdentity> {
    struct stat file{};
    if (::lstat(path.c_str(), &file) != 0) return std::nullopt;
    return FileIdentity{file.st_dev, file.st_ino};
  }

  auto Remove(const std::filesystem::path& path) const -> void {
    const auto name = path.filename();
    const int dir =
        ::open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return;
    struct stat file{};
    if (::fstatat(dir, name.c_str(), &file, AT_SYMLINK_NOFOLLOW) == 0 &&
        *this == FileIdentity{file.st_dev, file.st_ino})
      ::unlinkat(dir, name.c_str(), 0);
    ::close(dir);
  }
};

// Every VM project slot is held; holders names what holds each one.
struct NoProjectSlot : EnvironmentFailure {
  std::vector<H::SlotHolderT> holders;
  NoProjectSlot(std::string message, std::vector<H::SlotHolderT> held)
      : EnvironmentFailure(std::move(message), ""), holders(std::move(held)) {}
};

struct Environments::Impl {
  struct Entry {
    std::mutex mutex;
    std::mutex start_mutex;
    std::optional<std::stop_source> start_stop;
    std::atomic<bool> starting = false;
    std::atomic<uint64_t> start_generation = 0;
    State state;
    std::optional<Tsugumi::RPC::ProjectHostRequirementsT> requirements;
    std::vector<EnvironmentMount> mounted;
    std::vector<std::string> folders;
    std::vector<std::string> origins;
    std::optional<FileIdentity> control_directory;
    std::optional<FileIdentity> ready_file;
    std::optional<FileIdentity> capability_file;
    std::filesystem::path capability_path;
    int64_t pid = 0;
    bool child = false;
    bool removed = false;
    std::atomic<bool> deleting = false;
    // The last request about it: a start that finds every slot held stops
    // the least recently used idle project first.
    std::chrono::steady_clock::time_point used{};

    auto CheckPresent() const -> void {
      if (removed) throw std::runtime_error("Project environment was removed");
    }
    auto CancelStart() -> void {
      std::lock_guard lock(start_mutex);
      if (start_stop) start_stop->request_stop();
    }
  };
  EnvironmentOptions options;
  EnvironmentAuthorization authorization;
  Changed changed;
  Progress progress;
  std::mutex mutex;
  std::map<std::string, std::shared_ptr<Entry>> entries;
  std::shared_mutex operations;
  std::atomic<bool> maintaining = false;
  std::stop_source shutdown;
  std::jthread observer;

  Impl(EnvironmentOptions o, EnvironmentAuthorization a, Changed c, Progress p);
  ~Impl();

  // environment.cc: entries, readiness, failures and state reports.
  static auto PrivateDirectory(const std::filesystem::path& path) -> void;
  auto BeginOperation() -> std::shared_lock<std::shared_mutex>;
  auto Snapshot() -> std::vector<std::shared_ptr<Entry>>;
  auto Shutdown() -> void;
  auto EntryFor(const std::string& project)
      -> std::pair<std::shared_ptr<Entry>, std::string>;
  auto EntryForKey(const std::string& key, const std::string& project = "")
      -> std::shared_ptr<Entry>;
  auto Notify(Entry& entry) -> void;
  auto Stage(const Entry& entry, H::EnvironmentStage stage) -> void;
  auto LogTail(const Entry& entry) -> std::string;
  auto Revoke(Entry& entry) -> void;
  static auto ClearFailure(State& state) -> void;
  auto ClearEndpoint(Entry& entry) -> void;
  auto Failed(
      Entry& entry, const std::string& message,
      H::EnvironmentFailureCode code = H::EnvironmentFailureCode::LaunchFailed,
      const std::exception* cause = nullptr) -> void;
  auto Alive(int64_t pid, bool child) -> bool;
  auto CheckDeath(Entry& entry) -> bool;
  auto ReadReady(Entry& entry, std::string* moved_state = nullptr) -> bool;
  auto Authorize(Entry& entry) -> H::ExecutionAuthorizationT;

  // environment_start.cc: the launch plan, starting and stopping.
  // A guest reads the folders the project asks for from its running core.
  auto RefreshRequirements(Entry& entry) -> void;
  // RefreshRequirements of a core that reads as ready; false when the core
  // turns out to have exited (its exit was reported while it was waited for).
  auto RefreshRunningRequirements(Entry& entry) -> bool;
  auto WriteBindings(const Entry& entry,
                     const Tsugumi::State::HostPathBindingsT& bindings) -> void;
  auto WriteDeviceBindings(const Entry& entry) -> void;
  auto PrepareControl(const Entry& entry) -> void;
  // The mounts the environment runs with, or would start with.
  auto CurrentMounts(const Entry& entry) -> std::vector<EnvironmentMount>;
  auto Plan(const Entry& entry) -> EnvironmentLaunch;
  auto Start(Entry& entry, const H::EnvironmentRequestT& request,
             std::string* moved_state = nullptr) -> void;
  // A guest launch whose reply was lost may have left a process this entry
  // holds no pid for. Adopt it once it is ready, or learn that nothing runs,
  // so that the caller can judge its mounts and stop it.
  auto Rediscover(Entry& entry) -> void;
  auto Stop(Entry& entry, bool shutting_down = false) -> void;

  // environment_folders.cc: attached folders.
  auto WriteFolders(Entry& entry, const std::vector<std::string>& folders)
      -> void;
  auto ChangeFolders(Entry& entry, const H::EnvironmentRequestT& request)
      -> void;

  // environment_slots.cc: project slots of the shared VM.
  // The VM refuses a start when every project slot is held. Stop the least
  // recently used environment that nothing holds and nothing runs in, and
  // start again once the guest has let its slot go.
  auto LaunchInSlot(Entry& entry, const EnvironmentLaunch& launch) -> int64_t;
  auto Unused(Entry& entry) -> bool;
  auto Others(const Entry& entry) -> std::vector<std::shared_ptr<Entry>>;
  auto FreeSlot(const Entry& starting) -> bool;
  auto Holders(const Entry& starting) -> std::vector<H::SlotHolderT>;
};
}  // namespace tsugumi::host
