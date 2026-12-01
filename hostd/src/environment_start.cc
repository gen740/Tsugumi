// Starting and stopping a project's environment, and the mounts and host
// path bindings it starts with.
#include <signal.h>
#include <sys/stat.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <thread>

#include "host/environment_impl.hh"
#include "tsugumi/document/host_requirements.hh"
#include "tsugumi/protocol/runtime_state_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/workerd/scratch_policy.hh"

namespace tsugumi::host {
namespace {
auto ProjectStatePath(const std::string& project,
                      const std::filesystem::path& name)
    -> std::filesystem::path {
  namespace f = std::filesystem;
  const auto directory = f::path(project) / ".tsugumi";
  if (f::is_symlink(f::symlink_status(directory)))
    throw std::runtime_error(
        "Project state directory must not be a symbolic link");
  for (const auto* suffix : {"", "-journal", "-wal", "-shm"})
    if (f::is_symlink(f::symlink_status(directory / (name.string() + suffix))))
      throw std::runtime_error("Project state must not be a symbolic link");
  return directory / name;
}
}  // namespace

auto Environments::Impl::RefreshRequirements(Entry& entry) -> void {
  if (options.process->Guest())
    entry.requirements = options.process->Requirements(entry.state);
}
auto Environments::Impl::RefreshRunningRequirements(Entry& entry) -> bool {
  using namespace std::chrono_literals;
  try {
    RefreshRequirements(entry);
    return true;
  } catch (const std::exception&) {
    // A core that has just died still looks ready until its exit is
    // reported: in the shared VM the exit reaches this host through the
    // helper after the core's clients saw their connections close (and come
    // back to start it again). Wait for that report before giving up.
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < deadline) {
      if (CheckDeath(entry)) return false;
      std::this_thread::sleep_for(50ms);
    }
    throw;
  }
}
auto Environments::Impl::WriteBindings(
    const Entry& entry, const Tsugumi::State::HostPathBindingsT& bindings)
    -> void {
  fs::write_atomic(
      std::filesystem::path(entry.state.control_dir) / "host-path-bindings.bin",
      flat::encode<Tsugumi::State::HostPathBindings>(bindings),
      options.process->Guest() ? 0644 : 0600);
}
auto Environments::Impl::WriteDeviceBindings(const Entry& entry) -> void {
  Tsugumi::State::HostDeviceBindingsT bindings;
  const auto id = fs::read_file(std::filesystem::path(entry.state.project) /
                                ".tsugumi/project-id");
  if (options.host_devices && !options.process->Guest() && id &&
      crypto::is_short_id(*id))
    for (const auto& binding : options.host_devices(*id).bindings) {
      auto value = std::make_unique<Tsugumi::State::HostDeviceBindingT>();
      value->key = binding->scope + binding->name;
      value->kind = binding->kind;
      value->device = binding->device;
      bindings.bindings.push_back(std::move(value));
    }
  fs::write_atomic(std::filesystem::path(entry.state.control_dir) /
                       "host-device-bindings.bin",
                   flat::encode<Tsugumi::State::HostDeviceBindings>(bindings),
                   0600);
}
auto Environments::Impl::PrepareControl(const Entry& entry) -> void {
  PrivateDirectory(
      std::filesystem::path(entry.state.control_dir).parent_path());
  PrivateDirectory(entry.state.control_dir);
}
auto Environments::Impl::CurrentMounts(const Entry& entry)
    -> std::vector<EnvironmentMount> {
  return entry.mounted.empty() ? Plan(entry).mounts : entry.mounted;
}
auto Environments::Impl::Plan(const Entry& entry) -> EnvironmentLaunch {
  EnvironmentLaunch launch;
  launch.key = entry.state.key;
  launch.project = entry.state.project;
  launch.control = entry.state.control_dir;
  launch.origins = entry.origins;
  launch.folders = entry.folders;
  launch.mounts = {{"project", launch.project, false},
                   {"control", launch.control, false}};
  std::map<std::string, std::string> paths;
  const auto bind = [&](const std::string& key, std::string path, bool write) {
    auto binding = std::make_unique<Tsugumi::State::HostPathBindingT>();
    binding->key = key;
    binding->path = std::move(path);
    binding->write = write;
    launch.host_path_bindings.bindings.push_back(std::move(binding));
  };
  if (options.host_paths) {
    const auto id = fs::read_file(std::filesystem::path(launch.project) /
                                  ".tsugumi/project-id");
    if (id && crypto::is_short_id(*id)) {
      for (const auto& binding : options.host_paths(*id).bindings) {
        std::error_code ec;
        if (std::filesystem::canonical(binding->path, ec) == binding->path &&
            std::filesystem::is_directory(binding->path, ec))
          paths.emplace(binding->scope + binding->name, binding->path);
      }
    }
  }
  if (options.process->Guest()) {
    std::map<std::string, bool> host_folders;
    if (entry.requirements)
      for (const auto& folder : entry.requirements->folders) {
        const auto key = folder->scope + folder->name;
        if (const auto it = paths.find(key); it != paths.end())
          host_folders[it->second] |= folder->write;
      }
    // A name may already be bound when a new Card first grants it. Ship
    // the name with an empty tag until the environment mounts its folder.
    for (const auto& [key, path] : paths) {
      const auto mount = host_folders.find(path);
      bind(key,
           mount == host_folders.end() ? ""
                                       : crypto::sha256_hex(path).substr(0, 16),
           mount != host_folders.end() && mount->second);
    }
    for (const auto& [path, write] : host_folders)
      launch.mounts.push_back(
          {"host-" + crypto::sha256_hex(path).substr(0, 16), path, !write});
    for (const auto& path : entry.folders)
      if (path.starts_with("/") && std::filesystem::is_directory(path))
        launch.mounts.push_back(
            {"chat-" + crypto::sha256_hex(path).substr(0, 16), path, true});
  } else {
    for (const auto& [key, path] : paths) bind(key, path, true);
  }
  return launch;
}
auto Environments::Impl::Start(Entry& entry,
                               const H::EnvironmentRequestT& request,
                               std::string* moved_state) -> void {
  std::stop_source start_stop;
  {
    std::lock_guard lock(entry.start_mutex);
    if (maintaining)
      throw std::runtime_error("Environment maintenance is in progress");
    if (entry.deleting)
      throw std::runtime_error("Project environment deletion is in progress");
    entry.start_stop = start_stop;
    entry.starting = true;
    ++entry.start_generation;
  }
  std::stop_callback shutting_down(shutdown.get_token(),
                                   [&] { start_stop.request_stop(); });
  struct Finished {
    Entry& entry;
    std::function<void()> release_identity;
    ~Finished() {
      if (release_identity) release_identity();
      std::lock_guard lock(entry.start_mutex);
      entry.start_stop.reset();
      entry.starting = false;
    }
  } finished{entry, {}};
  PrepareControl(entry);
  if (options.process->Guest()) ::chmod(entry.state.control_dir.c_str(), 0755);
  if (options.process->Guest()) {
    for (const auto& origin : request.origins)
      if (!std::ranges::contains(entry.origins, origin))
        entry.origins.push_back(origin);
    std::sort(entry.origins.begin(), entry.origins.end());
  } else
    entry.origins = request.origins;
  Tsugumi::State::OriginsT origins;
  origins.origins = entry.origins;
  fs::write_atomic(std::filesystem::path(entry.state.control_dir) / "origins",
                   flat::encode<Tsugumi::State::Origins>(origins), 0600);
  WriteFolders(entry, entry.folders);
  CheckDeath(entry);
  if (ReadReady(entry)) {
    const auto previous = CurrentMounts(entry);
    if (RefreshRunningRequirements(entry)) {
      const auto next = Plan(entry);
      // The guest keeps the folders of its start: replacing the shares of a
      // running project leaves it with files it can no longer reach, so a
      // different plan starts the project again.
      if (options.process->Guest() && next.mounts != previous) {
        if (options.process->Busy(entry.state))
          throw std::runtime_error(
              "Stop the active run before changing shared host folders");
        Stop(entry);
      } else {
        WriteBindings(entry, next.host_path_bindings);
        WriteDeviceBindings(entry);
        entry.mounted = next.mounts;
        Authorize(entry);
        Notify(entry);
        return;
      }
    }
  }
  // A previously known process with an unresponsive endpoint still owns the
  // project. Do not spawn a second one or destroy its control files.
  if (entry.pid && Alive(entry.pid, entry.child))
    throw std::runtime_error(
        "tsugumid is alive but its endpoint is "
        "unavailable; stop it before retrying");
  if (options.reserve_project_identity)
    finished.release_identity =
        options.reserve_project_identity(entry.state.project);
  options.process->GuardStart(entry.state.key);
  entry.state.phase = H::EnvironmentPhase::Starting;
  entry.state.message = "Starting tsugumid";
  ClearFailure(entry.state);
  Notify(entry);
  Stage(entry, H::EnvironmentStage::starting_daemon);
  try {
    const auto control = std::filesystem::path(entry.state.control_dir);
    const auto sockets = options.socket_directory / entry.state.key;
    PrivateDirectory(sockets);
    for (const auto* file : {"server.ready", "server.startup-error"})
      std::filesystem::remove(control / file);
    std::filesystem::remove(sockets / "s");
    const auto roots = options.directory.parent_path() / "build-roots";
    const auto scratch = options.run_scratch_directory.empty()
                             ? run_scratch_root()
                             : options.run_scratch_directory;
    ProjectStatePath(entry.state.project, "sessions");
    if (options.process->Guest() && !entry.requirements)
      entry.requirements = load_host_requirements(entry.state.project);
    auto launch = Plan(entry);
    launch.arguments = {
        options.tsugumid.string(),
        "--project",
        entry.state.project,
        "--listen",
        "127.0.0.1:0",
        "--unix",
        (sockets / "s").string(),
        "--control-dir",
        control.string(),
        "--worker",
        options.worker.string(),
        "--nix-dir",
        options.nix_dir.string(),
        "--cpus",
        std::to_string(std::max(1u, std::thread::hardware_concurrency())),
        "--run-scratch-dir",
        (scratch / entry.state.key).string(),
        "--gcroots-dir",
        (roots / entry.state.key).string(),
        "--usage-roots-dir",
        roots.string()};
    if (request.action == H::EnvironmentAction::MoveAsideAndOpen) {
      launch.move_old_state = true;
      launch.arguments.emplace_back("--move-old-state");
    }
    // Temporaries stay in the system's temporary folder unless the caller
    // selected its own run storage; then they go beside the control files.
    if (!options.run_scratch_directory.empty()) {
      launch.arguments.push_back("--scratch-dir");
      launch.arguments.push_back((control / "scratch").string());
    }
    for (const auto& origin : request.origins) {
      launch.arguments.push_back("--allow-origin");
      launch.arguments.push_back(origin);
    }
    launch.log = control / "server.log";
    launch.authorization = Authorize(entry);
    Tsugumi::State::MountedFoldersT mounted;
    for (const auto& mount : launch.mounts) {
      auto folder = std::make_unique<Tsugumi::State::MountedFolderT>();
      folder->name = mount.name;
      folder->path = mount.path;
      folder->read_only = mount.read_only;
      mounted.mounts.push_back(std::move(folder));
    }
    fs::write_atomic(control / "mounted-folders.bin",
                     flat::encode<Tsugumi::State::MountedFolders>(mounted),
                     0600);
    // Recorded before the launch: a launch that fails after the process has
    // started (its reply was lost) leaves a process holding these mounts.
    WriteBindings(entry, launch.host_path_bindings);
    WriteDeviceBindings(entry);
    entry.mounted = launch.mounts;
    launch.stop = start_stop.get_token();
    if (!launch.stop.stop_requested()) entry.pid = LaunchInSlot(entry, launch);
    entry.child = true;
    Stage(entry, H::EnvironmentStage::connecting);
    bool ready = false;
    if (entry.pid)
      options.process->WaitForReady(
          entry.state.ready_file, entry.state.key, entry.pid,
          start_stop.get_token(), [&] {
            if (CheckDeath(entry)) return ready = true;
            if (!ReadReady(entry, moved_state)) return false;
            if (options.process->Guest()) {
              RefreshRequirements(entry);
              const auto accepted = Plan(entry);
              if (launch.mounts != accepted.mounts ||
                  launch.host_path_bindings != accepted.host_path_bindings)
                throw std::runtime_error(
                    "Host requirements changed during "
                    "startup; retry the environment");
            }
            Notify(entry);
            return ready = true;
          });
    if (ready) return;
    Stop(entry);
    Failed(entry, "Environment start cancelled",
           H::EnvironmentFailureCode::Cancelled);
  } catch (const std::exception& error) {
    if (entry.pid) Stop(entry);
    if (start_stop.stop_requested())
      Failed(entry, "Environment start cancelled",
             H::EnvironmentFailureCode::Cancelled);
    else
      Failed(entry, error.what(), H::EnvironmentFailureCode::LaunchFailed,
             &error);
  }
}
auto Environments::Impl::Rediscover(Entry& entry) -> void {
  if (entry.pid || !options.process->Guest()) return;
  options.process->WaitForReady(entry.state.ready_file, entry.state.key, 0,
                                shutdown.get_token(), [&] {
                                  ReadReady(entry);
                                  return true;
                                });
}
auto Environments::Impl::Stop(Entry& entry, bool shutting_down) -> void {
  // On shutdown, never discover and stop a service from a replacement
  // readiness file. The explicit Stop request can still adopt a service.
  if (shutting_down) {
    const auto ready = FileIdentity::Read(entry.state.ready_file);
    if (!entry.pid ||
        FileIdentity::Read(entry.state.control_dir) !=
            entry.control_directory ||
        (ready && ready != entry.ready_file))
      return;
  }
  // State/Stop can be the first operation after an hostd restart.
  if (!entry.pid) ReadReady(entry);
  Revoke(entry);
  if (entry.pid && !entry.child && !options.process->Guest() &&
      !options.process->Verify(entry.state))
    entry.pid = 0;
  if (entry.pid) {
    options.process->Signal(entry.pid, SIGTERM);
    options.process->WaitForExit(entry.pid, entry.child);
  }
  entry.pid = 0;
  entry.child = false;
  if (entry.ready_file) {
    entry.ready_file->Remove(entry.state.ready_file);
    entry.ready_file.reset();
  }
  ClearEndpoint(entry);
  entry.state.phase = H::EnvironmentPhase::Stopped;
  entry.state.message.clear();
  ClearFailure(entry.state);
  Notify(entry);
}
}  // namespace tsugumi::host
