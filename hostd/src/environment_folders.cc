// Attached folders and host path bindings. A running guest keeps the shares
// of its start, so a change of its mounts starts the project again.
#include <algorithm>
#include <filesystem>
#include <mutex>

#include "host/environment_impl.hh"
#include "tsugumi/protocol/runtime_state_generated.h"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/fs.hh"

namespace tsugumi::host {

auto Environments::Impl::WriteFolders(Entry& entry,
                                      const std::vector<std::string>& folders)
    -> void {
  Tsugumi::State::AttachedT attached;
  attached.folders = folders;
  fs::write_atomic(
      std::filesystem::path(entry.state.control_dir) / "attached.bin",
      flat::encode<Tsugumi::State::Attached>(attached), 0600);
  entry.folders = folders;
  entry.state.folders = folders;
}
auto Environments::Impl::ChangeFolders(Entry& entry,
                                       const H::EnvironmentRequestT& request)
    -> void {
  PrepareControl(entry);
  const auto previous = CurrentMounts(entry);
  if (entry.state.phase == H::EnvironmentPhase::Ready)
    RefreshRequirements(entry);
  auto folders = entry.folders;
  for (const auto& folder : request.folders) {
    const auto found = std::find(folders.begin(), folders.end(), folder);
    if (request.action == H::EnvironmentAction::RemoveFolders) {
      if (found != folders.end()) folders.erase(found);
    } else if (found == folders.end())
      folders.push_back(folder);
  }
  WriteFolders(entry, folders);
  // A running guest sees the folders of its start (see Start).
  if (options.process->Guest() &&
      entry.state.phase == H::EnvironmentPhase::Ready &&
      Plan(entry).mounts != previous) {
    Stop(entry);
    H::EnvironmentRequestT restart = request;
    restart.origins = entry.origins;
    Start(entry, restart);
  }
  Notify(entry);
}
auto Environments::Attach(
    const H::AttachFoldersRequestT& request,
    const std::function<void(const State&, const std::vector<std::string>&)>&
        commit) -> State {
  if (impl_->shutdown.stop_requested())
    throw std::runtime_error("Host service is stopping");
  std::vector<std::string> selected;
  for (const auto& value : request.folders) {
    const auto path = std::filesystem::path(value).lexically_normal();
    if (!path.is_absolute() || !std::filesystem::is_directory(path))
      throw std::runtime_error("Folder not found: " + value);
    const auto folder = path.string();
    if (!std::ranges::contains(selected, folder)) selected.push_back(folder);
  }
  if (selected.empty()) throw std::runtime_error("Select at least one folder");
  auto operation = impl_->BeginOperation();
  auto [entry, project] = impl_->EntryFor(request.project);
  std::lock_guard lock(entry->mutex);
  entry->CheckPresent();
  entry->state.project = std::move(project);
  impl_->CheckDeath(*entry);
  if (!entry->pid) impl_->ReadReady(*entry);
  const auto original = entry->folders;
  const bool was_ready = entry->state.phase == H::EnvironmentPhase::Ready;
  if (was_ready) impl_->RefreshRequirements(*entry);
  const auto previous_mounts = impl_->CurrentMounts(*entry);
  auto folders = original;
  for (const auto& folder : selected)
    if (!std::ranges::contains(folders, folder)) folders.push_back(folder);
  impl_->PrepareControl(*entry);
  H::EnvironmentRequestT start;
  start.project = entry->state.project;
  start.origins = entry->origins;
  try {
    impl_->WriteFolders(*entry, folders);
    if (was_ready && impl_->options.process->Guest() &&
        impl_->Plan(*entry).mounts != previous_mounts)
      impl_->Stop(*entry);
    impl_->Start(*entry, start);
    if (entry->state.phase != H::EnvironmentPhase::Ready)
      throw std::runtime_error(entry->state.message);
    commit(entry->state, selected);
    return entry->state;
  } catch (const std::exception& error) {
    auto message = std::string("Could not attach folders: ") + error.what();
    try {
      impl_->WriteFolders(*entry, original);
      impl_->Rediscover(*entry);
      if (impl_->options.process->Guest() && entry->pid &&
          impl_->Plan(*entry).mounts != entry->mounted)
        impl_->Stop(*entry);
      if (!was_ready && entry->pid) impl_->Stop(*entry);
      if (was_ready) {
        impl_->Start(*entry, start);
        if (entry->state.phase != H::EnvironmentPhase::Ready)
          throw std::runtime_error(entry->state.message);
      }
      impl_->Notify(*entry);
    } catch (const std::exception& recovery) {
      message += "; could not restore the environment: " +
                 std::string(recovery.what());
    }
    throw std::runtime_error(message);
  }
}
auto Environments::ChangeHostPaths(const std::string& project,
                                   const std::function<std::string()>& change)
    -> std::string {
  auto operation = impl_->BeginOperation();
  auto [entry, path] = impl_->EntryFor(project);
  std::lock_guard lock(entry->mutex);
  entry->CheckPresent();
  entry->state.project = std::move(path);
  impl_->CheckDeath(*entry);
  const bool ready = impl_->ReadReady(*entry);
  if (ready && impl_->options.process->Busy(entry->state))
    throw std::runtime_error(
        "Stop the active run before changing shared host folders");
  auto reply = change();
  const auto* result = H::GetMessage(reply.data())->payload_as_Reply();
  if (ready && result && result->value_as_HostPathBindings()) {
    H::EnvironmentRequestT restart;
    restart.project = entry->state.project;
    restart.action = H::EnvironmentAction::Start;
    restart.origins = entry->origins;
    impl_->Start(*entry, restart);
    if (entry->state.phase != H::EnvironmentPhase::Ready)
      throw std::runtime_error(
          "Host path binding saved; could not refresh the project: " +
          entry->state.message);
  }
  return reply;
}
auto Environments::ChangeHostDevices(const std::string& project) -> void {
  auto operation = impl_->BeginOperation();
  auto [entry, path] = impl_->EntryFor(project);
  std::lock_guard lock(entry->mutex);
  entry->CheckPresent();
  entry->state.project = std::move(path);
  impl_->CheckDeath(*entry);
  if (impl_->ReadReady(*entry)) impl_->WriteDeviceBindings(*entry);
}
}  // namespace tsugumi::host
