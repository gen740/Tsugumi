#pragma once

#include "host/project_operations.hh"

namespace tsugumi::host {
// The simulated project stores in these tests accept model-shaped fixtures.
inline auto ExecuteTestOperation(
    const Tsugumi::Host::ProjectOperateRequestT& request,
    const OperationContext& context, const OperationCall& call)
    -> OperationReply {
  return ProjectOperations().Execute(
      request, context, call, [&](const SavePlan& plan) {
        return call("project_save", SaveArguments(plan));
      });
}
}  // namespace tsugumi::host
