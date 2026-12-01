// Runtime and terminal requests: build cache clears, environment deletion and
// the maintenance (shutdown, reset, store verification) that stops every
// project first.
#include <atomic>
#include <filesystem>
#include <mutex>

#include "host/environment_impl.hh"
#include "host/vm_process.hh"

namespace tsugumi::host {

auto Environments::Runtime(const H::HostRuntimeRequestT& request)
    -> H::HostRuntimeT {
  auto input = request;
  if (input.action == H::RuntimeAction::ClearProjectBuildCache) {
    auto operation = impl_->BeginOperation();
    const auto& key = input.project_id;
    if (key.size() != 16 ||
        key.find_first_not_of("0123456789abcdef") != key.npos)
      throw std::runtime_error("Invalid project key");
    const auto entry = impl_->EntryForKey(key);
    std::lock_guard lock(entry->mutex);
    entry->CheckPresent();
    impl_->CheckDeath(*entry);
    if (entry->state.phase == H::EnvironmentPhase::Ready ||
        impl_->ReadReady(*entry)) {
      // Use the core even after all UI windows are closed. It owns the run
      // and worker checks and advances the cache clear operation atomically.
      auto result = impl_->options.process->Runtime(H::HostRuntimeRequestT{});
      result.build_cache =
          std::make_unique<Tsugumi::RPC::ProjectCacheClearResultT>(
              impl_->options.process->ClearBuildCache(entry->state));
      return result;
    }
    // The guest supervisor refuses this if the project is still running
    // (including a core that cannot be authenticated or is still starting).
    return impl_->options.process->Runtime(input);
  }
  if (input.action == H::RuntimeAction::DeleteEnvironment) {
    auto operation = impl_->BeginOperation();
    auto [entry, project] = impl_->EntryFor(input.project);
    if (entry->deleting.exchange(true))
      throw std::runtime_error("Project environment deletion is in progress");
    struct FinishDelete {
      Impl::Entry& entry;
      ~FinishDelete() { entry.deleting = false; }
    } finish{*entry};
    entry->CancelStart();
    std::lock_guard lock(entry->mutex);
    entry->CheckPresent();
    entry->state.project = std::move(project);
    impl_->Stop(*entry);
    input.project_id = entry->state.key;
    input.action = H::RuntimeAction::ForgetProject;
    auto result = impl_->options.process->Runtime(input);
    std::filesystem::remove_all(
        std::filesystem::path(entry->state.control_dir).parent_path());
    entry->removed = true;
    std::lock_guard registry(impl_->mutex);
    impl_->entries.erase(entry->state.key);
    return result;
  }
  if (input.action != H::RuntimeAction::Shutdown &&
      input.action != H::RuntimeAction::Reset &&
      input.action != H::RuntimeAction::VerifyStore) {
    auto operation = impl_->BeginOperation();
    auto result = impl_->options.process->Runtime(input);
    DescribeVMReset(result);
    return result;
  }
  if (impl_->maintaining.exchange(true))
    throw std::runtime_error("Environment maintenance is in progress");
  struct FinishMaintenance {
    std::atomic<bool>& running;
    ~FinishMaintenance() { running = false; }
  } finish{impl_->maintaining};
  for (const auto& entry : impl_->Snapshot()) entry->CancelStart();
  // Starts are cancelled before waiting for their shared operation locks.
  // Keep new mutations out until the adapter and control state agree again.
  std::unique_lock maintenance(impl_->operations);
  const auto entries = impl_->Snapshot();
  const bool stop_guest = impl_->options.process->Guest() &&
                          input.action != H::RuntimeAction::VerifyStore;
  for (const auto& entry : entries) {
    std::lock_guard lock(entry->mutex);
    if (entry->removed) continue;
    if (stop_guest)
      impl_->Revoke(*entry);
    else
      impl_->Stop(*entry);
  }
  auto result = impl_->options.process->Runtime(input);
  if (stop_guest) {
    // Vmd stops all projects concurrently before powering off.
    for (const auto& entry : entries) {
      std::lock_guard entry_lock(entry->mutex);
      if (entry->removed) continue;
      entry->pid = 0;
      entry->child = false;
      impl_->ClearEndpoint(*entry);
      entry->state.phase = H::EnvironmentPhase::Stopped;
      impl_->Notify(*entry);
    }
  }
  DescribeVMReset(result);
  if (input.action == H::RuntimeAction::Reset) {
    for (const auto& entry :
         std::filesystem::directory_iterator(impl_->options.directory)) {
      if (!entry.path().filename().string().starts_with(".")) {
        std::filesystem::remove_all(entry.path());
        ++result.environments;
      }
    }
    std::lock_guard lock(impl_->mutex);
    impl_->entries.clear();
  }
  return result;
}
auto Environments::Terminal(const H::HostTerminalRequestT& request)
    -> H::HostTerminalT {
  auto input = request;
  if (input.action == H::TerminalAction::Open) {
    H::EnvironmentRequestT state;
    state.project = input.project;
    {
      std::lock_guard lock(impl_->mutex);
      if (const auto found = impl_->entries.find(input.project);
          found != impl_->entries.end())
        state.project = found->second->state.project;
    }
    const auto ready = Handle(state);
    if (ready.phase != H::EnvironmentPhase::Ready)
      throw std::runtime_error("The project's environment is not running");
    input.project = impl_->options.process->Guest() ? ready.key : ready.project;
  }
  return impl_->options.process->Terminal(input);
}
}  // namespace tsugumi::host
