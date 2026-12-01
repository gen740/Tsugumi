#include "host/environment.hh"

#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <ranges>
#include <shared_mutex>
#include <thread>

#include "host/environment_impl.hh"
#include "host/failure.hh"
#include "host/projects.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/protocol/runtime_state_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/fs.hh"

namespace tsugumi::host {
auto Environments::Impl::PrivateDirectory(const std::filesystem::path& path)
    -> void {
  std::filesystem::create_directories(path);
  struct stat st{};
  if (::lstat(path.c_str(), &st) || !S_ISDIR(st.st_mode) ||
      st.st_uid != ::getuid())
    throw std::runtime_error(
        "Environment directory must belong to this user: " + path.string());
  if (::chmod(path.c_str(), 0700))
    throw std::runtime_error("Cannot make environment directory private: " +
                             path.string());
}
Environments::Impl::Impl(EnvironmentOptions o, EnvironmentAuthorization a,
                         Changed c, Progress p)
    : options(std::move(o)),
      authorization(std::move(a)),
      changed(std::move(c)),
      progress(std::move(p)) {
  if (!options.process) options.process = NativeEnvironmentProcess();
  PrivateDirectory(options.directory);
  PrivateDirectory(options.socket_directory);
  observer = std::jthread([this](std::stop_token stop) {
    options.process->Observe(stop, [&] {
      for (const auto& entry : Snapshot()) {
        std::unique_lock lock(entry->mutex, std::try_to_lock);
        if (options.process->Guest() && !lock.owns_lock()) lock.lock();
        if (lock.owns_lock() &&
            entry->state.phase == H::EnvironmentPhase::Ready) {
          try {
            CheckDeath(*entry);
          } catch (const std::exception& error) {
            std::fprintf(stderr, "Cannot observe environment %s: %s\n",
                         entry->state.key.c_str(), error.what());
          }
        }
      }
    });
  });
}
Environments::Impl::~Impl() { Shutdown(); }
auto Environments::Impl::BeginOperation()
    -> std::shared_lock<std::shared_mutex> {
  const auto check = [&] {
    if (shutdown.stop_requested())
      throw std::runtime_error("Host service is stopping");
    if (maintaining)
      throw std::runtime_error("Environment maintenance is in progress");
  };
  check();
  std::shared_lock lock(operations);
  check();
  return lock;
}
auto Environments::Impl::Snapshot() -> std::vector<std::shared_ptr<Entry>> {
  std::lock_guard lock(mutex);
  std::vector<std::shared_ptr<Entry>> result;
  for (const auto& [_, entry] : entries) result.push_back(entry);
  return result;
}
auto Environments::Impl::Shutdown() -> void {
  if (!shutdown.request_stop()) return;
  observer.request_stop();
  // Close adapter calls before joining the observer, which can be waiting
  // for a project operation to release its entry lock.
  options.process->Shutdown();
  if (observer.joinable()) observer.join();
  if (!options.process->Guest()) {
    for (const auto& entry : Snapshot()) {
      std::lock_guard entry_lock(entry->mutex);
      try {
        Stop(*entry, true);
      } catch (const std::exception&) {
      }
    }
  }
}
auto Environments::Impl::EntryFor(const std::string& project)
    -> std::pair<std::shared_ptr<Entry>, std::string> {
  const auto path = std::filesystem::canonical(project);
  struct stat st{};
  if (::stat(path.c_str(), &st) || !S_ISDIR(st.st_mode) ||
      !std::filesystem::is_regular_file(path / "tsugumi.json"))
    throw std::runtime_error("Not a Tsugumi project: " + path.string());
  const auto key = crypto::sha256_hex(std::to_string(st.st_dev) + ":" +
                                      std::to_string(st.st_ino))
                       .substr(0, 16);
  return {EntryForKey(key, path.string()), path.string()};
}
auto Environments::Impl::EntryForKey(const std::string& key,
                                     const std::string& project)
    -> std::shared_ptr<Entry> {
  std::lock_guard lock(mutex);
  auto& entry = entries[key];
  if (!entry) {
    entry = std::make_shared<Entry>();
    entry->state.key = key;
    entry->state.project = project;
    entry->state.control_dir = (options.directory / key / "control").string();
    entry->state.ready_file =
        (std::filesystem::path(entry->state.control_dir) / "server.ready")
            .string();
    const auto control = std::filesystem::path(entry->state.control_dir);
    if (const auto raw = fs::read_file(control / "origins"))
      if (const auto list = flat::decode<Tsugumi::State::Origins>(*raw))
        entry->origins = list->origins;
    if (const auto raw = fs::read_file(control / "attached.bin"))
      if (const auto attached = flat::decode<Tsugumi::State::Attached>(*raw))
        entry->folders = attached->folders;
    entry->state.folders = entry->folders;
    // A State query may rediscover a resident daemon after hostd restarts.
  }
  return entry;
}
auto Environments::Impl::Notify(Entry& entry) -> void {
  entry.state.attached_roots.clear();
  if (entry.state.phase == H::EnvironmentPhase::Ready) {
    for (const auto& mount : entry.mounted) {
      if (!mount.name.starts_with("chat-")) continue;
      auto root = std::make_unique<H::AttachedRootT>();
      root->host_path = mount.path;
      root->execution_path = "/run/tsugumi/chat/" + mount.name.substr(5);
      entry.state.attached_roots.push_back(std::move(root));
    }
    if (!options.process->Guest())
      for (const auto& folder : entry.folders) {
        auto root = std::make_unique<H::AttachedRootT>();
        root->host_path = folder;
        root->execution_path = folder;
        entry.state.attached_roots.push_back(std::move(root));
      }
  }
  changed(entry.state);
}
auto Environments::Impl::Stage(const Entry& entry, H::EnvironmentStage stage)
    -> void {
  H::EnvironmentProgressT event;
  event.project = entry.state.project;
  event.key = entry.state.key;
  event.stage = stage;
  progress(event);
}
auto Environments::Impl::LogTail(const Entry& entry) -> std::string {
  const auto log = std::filesystem::path(entry.state.control_dir) /
                   (options.process->Guest() ? "tsugumid.log" : "server.log");
  std::error_code error;
  const auto size = std::filesystem::file_size(log, error);
  if (error) return "";
  constexpr size_t limit = 65536;
  return fs::read_range(log, size > limit ? size - limit : 0, limit)
      .value_or("");
}
auto Environments::Impl::Revoke(Entry& entry) -> void {
  authorization.revoke(entry.state.key);
  if (entry.capability_file) {
    entry.capability_file->Remove(
        std::filesystem::path(entry.state.control_dir) /
        "execution-broker-capability");
    entry.capability_file.reset();
  }
}
auto Environments::Impl::ClearFailure(State& state) -> void {
  state.log.clear();
  state.startup_error.reset();
  state.slot_holders.clear();
  state.failure_code = H::EnvironmentFailureCode::None;
}
auto Environments::Impl::ClearEndpoint(Entry& entry) -> void {
  entry.state.endpoint.clear();
  entry.state.token.clear();
  entry.state.project_id.clear();
  entry.state.unix_socket.clear();
  entry.state.pid = 0;
}
auto Environments::Impl::Failed(Entry& entry, const std::string& message,
                                H::EnvironmentFailureCode code,
                                const std::exception* cause) -> void {
  Revoke(entry);
  ClearEndpoint(entry);
  entry.state.phase = H::EnvironmentPhase::Failed;
  entry.state.failure_code = code;
  const auto* failure = dynamic_cast<const EnvironmentFailure*>(cause);
  entry.state.log = failure ? failure->log : LogTail(entry);
  if (entry.state.log.size() > 65536)
    entry.state.log.erase(0, entry.state.log.size() - 65536);
  entry.state.message = message;
  if (!entry.state.log.empty()) {
    const auto& log = entry.state.log;
    entry.state.message +=
        "\n" + log.substr(log.size() > 4096 ? log.size() - 4096 : 0);
  }
  entry.state.startup_error.reset();
  entry.state.slot_holders.clear();
  if (const auto* full = dynamic_cast<const NoProjectSlot*>(cause)) {
    entry.state.failure_code = H::EnvironmentFailureCode::NoProjectSlot;
    for (const auto& holder : full->holders)
      entry.state.slot_holders.push_back(
          std::make_unique<H::SlotHolderT>(holder));
  }
  auto out = std::make_unique<H::StartupErrorT>();
  if (const auto* document = dynamic_cast<const DocumentError*>(cause);
      document && document->code == "invalid_document") {
    // The host validates the files while planning the guest's mounts.
    out->kind = Tsugumi::State::StartupErrorKind::invalid_document;
    out->message = document->what();
    if (const auto path = document->args.find("path");
        path != document->args.end())
      out->path = path->second;
    if (const auto missing = document->args.find(
            std::string(kMissingRunSettingsArgument));
        missing != document->args.end()) {
      out->kind = Tsugumi::State::StartupErrorKind::missing_run_settings;
      for (const auto name : std::views::split(missing->second, ','))
        out->missing_run_settings.emplace_back(std::string_view(name));
    }
  } else if (const auto raw =
                 fs::read_file(std::filesystem::path(entry.state.control_dir) /
                               "server.startup-error")) {
    if (const auto error = flat::decode<Tsugumi::State::StartupError>(*raw)) {
      out->kind = error->kind;
      out->message = error->message;
      out->path = error->path;
      out->missing_run_settings = error->missing_run_settings;
    }
  }
  if (out->kind != Tsugumi::State::StartupErrorKind::unspecified)
    entry.state.startup_error = std::move(out);
  Notify(entry);
}
auto Environments::Impl::Alive(int64_t pid, bool child) -> bool {
  return !options.process->Poll(pid, child).has_value();
}
auto Environments::Impl::CheckDeath(Entry& entry) -> bool {
  if (!entry.pid) return false;
  const auto status = options.process->Poll(entry.pid, entry.child);
  if (!status) return false;
  if (entry.state.phase == H::EnvironmentPhase::Ready &&
      (*status >= 0 &&
       ((WIFEXITED(*status) && WEXITSTATUS(*status) == 0) ||
        (WIFSIGNALED(*status) && WTERMSIG(*status) == SIGTERM)))) {
    Revoke(entry);
    ClearEndpoint(entry);
    entry.state.phase = H::EnvironmentPhase::Stopped;
    entry.state.message.clear();
    Notify(entry);
  } else {
    // A native child reports the daemon's exit code. Guest status may
    // establish that the process disappeared without reporting its exit code.
    if (*status >= 0 && WIFEXITED(*status) && WEXITSTATUS(*status) == 4) {
      Failed(entry, "tsugumid could not acquire the project lock.",
             H::EnvironmentFailureCode::ProcessExit);
    } else {
      Failed(entry, "tsugumid exited.", H::EnvironmentFailureCode::ProcessExit);
    }
  }
  entry.pid = 0;
  entry.child = false;
  return true;
}
auto Environments::Impl::ReadReady(Entry& entry, std::string* moved_state)
    -> bool {
  try {
    const auto control = FileIdentity::Read(entry.state.control_dir);
    const auto identity = FileIdentity::Read(entry.state.ready_file);
    if (!control || !identity) return false;
    const auto raw = fs::read_file(entry.state.ready_file);
    const auto file =
        raw ? flat::decode<Tsugumi::State::ServerReady>(*raw) : std::nullopt;
    if (!file) return false;
    State ready(entry.state);
    ready.pid = file->pid;
    ready.endpoint = file->endpoint;
    ready.token = file->token;
    ready.project_id = file->project_id;
    ready.unix_socket = file->unix_socket;
    const auto handle = options.process->Inspect(ready);
    if (!handle || FileIdentity::Read(entry.state.ready_file) != identity ||
        FileIdentity::Read(entry.state.control_dir) != control)
      return false;
    if (options.process->Guest() && entry.mounted.empty()) {
      // Restore actual shares after a hostd restart, never guess from paths
      // currently present in either filesystem.
      const auto raw =
          fs::read_file(std::filesystem::path(entry.state.control_dir) /
                        "mounted-folders.bin");
      const auto saved =
          raw ? flat::decode<Tsugumi::State::MountedFolders>(*raw)
              : std::nullopt;
      if (!saved) return false;
      std::vector<EnvironmentMount> mounted;
      for (const auto& mount : saved->mounts)
        mounted.push_back({mount->name, mount->path, mount->read_only});
      entry.mounted = std::move(mounted);
    }
    entry.pid = *handle;
    entry.control_directory = control;
    entry.ready_file = identity;
    ready.phase = H::EnvironmentPhase::Ready;
    ready.message.clear();
    ready.log.clear();
    ready.startup_error.reset();
    ready.failure_code = H::EnvironmentFailureCode::None;
    if (moved_state) *moved_state = file->moved_state;
    entry.state = std::move(ready);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}
auto Environments::Impl::Authorize(Entry& entry) -> H::ExecutionAuthorizationT {
  auto grant = authorization.authorize(entry.state.key, entry.state.project,
                                       entry.state.control_dir);
  entry.control_directory = FileIdentity::Read(entry.state.control_dir);
  entry.capability_file = FileIdentity::Read(grant.capability_file);
  entry.state.execution_scope_unavailable = !grant.available;
  return grant;
}

Environments::Environments(EnvironmentOptions options,
                           EnvironmentAuthorization authorization,
                           Changed changed, Progress progress)
    : impl_(std::make_unique<Impl>(std::move(options), std::move(authorization),
                                   std::move(changed), std::move(progress))) {}
Environments::~Environments() = default;
auto Environments::Shutdown() -> void { impl_->Shutdown(); }
auto Environments::Busy() -> bool {
  for (const auto& entry : impl_->Snapshot()) {
    std::unique_lock lock(entry->mutex, std::try_to_lock);
    if (!lock || entry->starting) return true;
    if (entry->pid && !impl_->CheckDeath(*entry) &&
        impl_->options.process->Busy(entry->state))
      return true;
  }
  return false;
}
auto Environments::StopUnused(const std::string& project) -> bool {
  auto operation = impl_->BeginOperation();
  auto [entry, path] = impl_->EntryFor(project);
  if (entry->starting) return false;
  std::lock_guard lock(entry->mutex);
  entry->CheckPresent();
  impl_->CheckDeath(*entry);
  if (!entry->pid) impl_->ReadReady(*entry);
  if (entry->state.phase != H::EnvironmentPhase::Ready ||
      !impl_->Unused(*entry))
    return false;
  impl_->Stop(*entry);
  return true;
}

auto Environments::List() -> H::EnvironmentListT {
  H::EnvironmentListT result;
  for (const auto& entry : impl_->Snapshot()) {
    std::lock_guard lock(entry->mutex);
    if (entry->state.phase == H::EnvironmentPhase::Stopped) continue;
    auto item = std::make_unique<H::EnvironmentEntryT>();
    item->name = ProjectDisplayName(entry->state.project);
    item->state = std::make_unique<State>(entry->state);
    result.environments.push_back(std::move(item));
  }
  return result;
}

auto Environments::Handle(const H::EnvironmentRequestT& request) -> State {
  auto operation = impl_->BeginOperation();
  auto [entry, project] = impl_->EntryFor(request.project);
  const auto generation = entry->start_generation.load();
  const bool joining_start = entry->starting.load();
  if (request.action == H::EnvironmentAction::Stop) entry->CancelStart();
  std::lock_guard lock(entry->mutex);
  entry->CheckPresent();
  entry->used = std::chrono::steady_clock::now();
  // Concurrent callers share a failed attempt too. A later explicit retry
  // starts again; a ready result may still refresh origins and folder grants.
  if (request.action == H::EnvironmentAction::Start &&
      (joining_start || entry->start_generation.load() != generation) &&
      entry->state.phase != H::EnvironmentPhase::Ready)
    return entry->state;
  const bool renamed = entry->state.project != project;
  entry->state.project = std::move(project);
  std::string moved;
  switch (request.action) {
    case H::EnvironmentAction::MoveAsideAndOpen:
    case H::EnvironmentAction::Start:
      if (entry->state.phase != H::EnvironmentPhase::Ready)
        entry->requirements.reset();
      impl_->Start(*entry, request, &moved);
      break;
    case H::EnvironmentAction::AddRunSettingsAndOpen: {
      // Only the answer to the failure the person sees, and only while no
      // daemon has the project open: that start ended before the core opened
      // the project.
      impl_->CheckDeath(*entry);
      const auto* error = entry->state.startup_error.get();
      if (entry->state.phase != H::EnvironmentPhase::Failed || entry->pid ||
          !error ||
          error->kind != Tsugumi::State::StartupErrorKind::missing_run_settings)
        throw Failure(FailureCode::conflict,
                      "The project did not fail to open for missing run "
                      "settings; start it again to see why it fails now");
      AddProjectRunSettings(entry->state.project, error->path);
      entry->requirements.reset();
      impl_->Start(*entry, request, &moved);
      break;
    }
    case H::EnvironmentAction::Stop:
      impl_->Stop(*entry);
      break;
    case H::EnvironmentAction::AddFolders:
    case H::EnvironmentAction::RemoveFolders:
      impl_->ChangeFolders(*entry, request);
      break;
    case H::EnvironmentAction::State:
      if (!impl_->CheckDeath(*entry)) {
        if (!entry->pid) {
          if (impl_->ReadReady(*entry)) {
            impl_->RefreshRequirements(*entry);
            impl_->Authorize(*entry);
            impl_->Notify(*entry);
          } else if (entry->state.phase == H::EnvironmentPhase::Stopped) {
            impl_->Revoke(*entry);
            impl_->Notify(*entry);
          }
        } else if (renamed &&
                   entry->state.phase == H::EnvironmentPhase::Ready) {
          impl_->Notify(*entry);
        }
      }
      break;
    default:
      throw std::runtime_error("Unknown environment action");
  }
  entry->state.folders = entry->folders;
  State reply(entry->state);
  reply.moved_state = std::move(moved);
  return reply;
}
}  // namespace tsugumi::host
