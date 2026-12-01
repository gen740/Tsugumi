#include "nix_call_scope.hh"

#include <chrono>
#include <nix/util/terminal.hh>

namespace tsugumi::nix_eval {

NixLogSink* g_logger = nullptr;

auto message(const nix::BaseError& e) -> std::string {
  return nix::filterANSIEscapes(e.what(), true);
}

auto interrupted(const NixCall& c, bool* timed_out) -> bool {
  if (c.cancel.stop_requested()) return true;
  if (c.deadline && std::chrono::steady_clock::now() >= *c.deadline) {
    if (timed_out) *timed_out = true;
    return true;
  }
  return false;
}

auto interruption(const NixCall& call) -> NixInterrupted {
  bool timed_out = false;
  interrupted(call, &timed_out);
  return {timed_out,
          timed_out ? "Nix exceeded buildTimeoutSeconds" : "Nix cancelled"};
}

}  // namespace tsugumi::nix_eval
