// Agent-only save policy. The project service transports metadata as bytes.
#pragma once
#include <functional>

#include "host/comments.hh"
#include "host/save.hh"
#include "host/save_plan.hh"

namespace tsugumi::agent {
struct AgentSave {
  host::SavePlan plan;
  std::vector<comments::Change> comments;
};
auto PrepareAgentSave(host::SavePlan plan, const host::SaveBase& base,
                      const host::SaveRead& read,
                      const comments::ReserveComment& reserve = {},
                      const host::SourcePatches& patches = {}) -> AgentSave;
}  // namespace tsugumi::agent
