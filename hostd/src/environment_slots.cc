// Project slots of the shared VM. A start that finds every slot held stops
// the least recently used idle project, or reports what holds each slot.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <thread>

#include "host/environment_impl.hh"
#include "host/projects.hh"

namespace tsugumi::host {
namespace {
using namespace std::chrono_literals;

auto NoSlotMessage(std::string vm, const std::vector<H::SlotHolderT>& holders)
    -> std::string {
  if (!vm.empty())
    vm[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(vm[0])));
  std::string list;
  for (const auto& holder : holders)
    list += (list.empty() ? "" : ", ") + holder.name + " (" +
            (holder.reason == Tsugumi::Service::Holder::page
                 ? "shown in a window or page"
             : holder.reason == Tsugumi::Service::Holder::session
                 ? "open in an MCP or command session"
                 : "running") +
            ")";
  return vm + ", and every slot is held" + (list.empty() ? "" : ": " + list) +
         ". To free one, close a window or page that shows one of them, "
         "close it in the session that opened it (tsugumi_close) or end that "
         "session, or wait for its run to end.";
}
}  // namespace

auto Environments::Impl::LaunchInSlot(Entry& entry,
                                      const EnvironmentLaunch& launch)
    -> int64_t {
  for (int waits = 0;; ++waits) {
    try {
      return options.process->Launch(launch);
    } catch (const EnvironmentFailure& failure) {
      if (failure.code != Tsugumi::VMHost::FailureCode::no_project_slot ||
          launch.stop.stop_requested())
        throw;
      if (waits % 30 == 0 && !FreeSlot(entry)) {
        auto holders = Holders(entry);
        auto message = NoSlotMessage(failure.what(), holders);
        throw NoProjectSlot(std::move(message), std::move(holders));
      }
    }
    std::this_thread::sleep_for(100ms);
  }
}
auto Environments::Impl::Unused(Entry& entry) -> bool {
  if (options.holder &&
      options.holder(entry.state.project) != Tsugumi::Service::Holder::none)
    return false;
  try {
    return !options.process->Busy(entry.state);
  } catch (const std::exception&) {
    return false;  // unknown activity counts as running
  }
}
auto Environments::Impl::Others(const Entry& entry)
    -> std::vector<std::shared_ptr<Entry>> {
  auto others = Snapshot();
  std::erase_if(others,
                [&](const auto& other) { return other.get() == &entry; });
  std::sort(others.begin(), others.end(),
            [](const auto& a, const auto& b) { return a->used < b->used; });
  return others;
}
auto Environments::Impl::FreeSlot(const Entry& starting) -> bool {
  // An entry locked by another request is in use; skipping it also keeps
  // two starts from waiting on each other.
  for (const auto& entry : Others(starting)) {
    std::unique_lock lock(entry->mutex, std::try_to_lock);
    if (!lock || entry->starting || entry->removed || !entry->pid ||
        entry->state.phase != H::EnvironmentPhase::Ready || !Unused(*entry))
      continue;
    Stop(*entry);
    return true;
  }
  return false;
}
auto Environments::Impl::Holders(const Entry& starting)
    -> std::vector<H::SlotHolderT> {
  std::vector<H::SlotHolderT> holders;
  for (const auto& entry : Others(starting)) {
    std::unique_lock lock(entry->mutex, std::try_to_lock);
    if (!lock || entry->removed || !entry->pid) continue;
    H::SlotHolderT holder;
    holder.project = entry->state.project;
    holder.name = ProjectDisplayName(entry->state.project);
    holder.reason = options.holder ? options.holder(holder.project)
                                   : Tsugumi::Service::Holder::none;
    if (holder.reason == Tsugumi::Service::Holder::none)
      holder.reason = Tsugumi::Service::Holder::busy;
    holders.push_back(std::move(holder));
  }
  return holders;
}
}  // namespace tsugumi::host
