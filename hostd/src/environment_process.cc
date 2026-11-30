// What every environment adapter shares unless it overrides it.
#include <chrono>
#include <filesystem>
#include <thread>

#include "host/environment.hh"

namespace tsugumi::host {
namespace H = Tsugumi::Host;
namespace {
using namespace std::chrono_literals;
}  // namespace

auto EnvironmentProcess::Runtime(const H::HostRuntimeRequestT& request)
    -> H::HostRuntimeT {
  if (request.action != H::RuntimeAction::State)
    throw std::runtime_error("This operation requires the VM runtime");
  H::HostRuntimeT runtime;
  runtime.vm_state = "unavailable";
  runtime.store_path = "/nix/store";
  runtime.store_exists = std::filesystem::is_directory(runtime.store_path);
  return runtime;
}
auto EnvironmentProcess::Observe(std::stop_token stop,
                                 const std::function<void()>& check) -> void {
  // Native process observation retains its existing cadence.
  while (!stop.stop_requested()) {
    check();
    std::this_thread::sleep_for(100ms);
  }
}
auto EnvironmentProcess::WaitForReady(const std::filesystem::path&,
                                      const std::string&, int64_t,
                                      std::stop_token stop,
                                      const std::function<bool()>& done)
    -> void {
  if (!stop.stop_requested()) done();
}
auto EnvironmentProcess::WaitForExit(int64_t pid, bool child) -> void {
  while (!Poll(pid, child)) std::this_thread::sleep_for(50ms);
}
auto EnvironmentProcess::Terminal(const H::HostTerminalRequestT&)
    -> H::HostTerminalT {
  throw std::runtime_error("This terminal requires the VM runtime");
}
}  // namespace tsugumi::host
