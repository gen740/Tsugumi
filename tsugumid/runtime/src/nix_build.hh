// Nix builds outside the evaluator: the private build client mode of the
// core's executable, which builds one derivation with its own daemon
// connection and build options, and the host-side realisation of a Card plan.
#pragma once

#include <cstddef>
#include <nix/store/store-api.hh>
#include <string>
#include <vector>

#include "nix_eval.hh"

namespace tsugumi::nix_eval {

// The end of a build log kept for a failed expression build.
inline constexpr size_t kBuildLogTail = 256u << 10;

// Builds `drv` in a build client process. Returns whether it built anything.
auto build_derivation(const NixCall& c, const std::string& drv,
                      bool sandboxed = false) -> bool;

auto runtime_closure(nix::Store& store, const nix::StorePath& out)
    -> std::vector<std::string>;

auto realise_native(const NixCall& c, NixResult r) -> NixResult;

}  // namespace tsugumi::nix_eval
