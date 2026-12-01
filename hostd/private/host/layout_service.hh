#pragma once

#include <set>
#include <stdexcept>
#include <string>

#include "host/layout.hh"
#include "tsugumi/protocol/host_generated.h"

namespace tsugumi::host {
struct LayoutFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};
auto ValidateLayout(const std::string& text,
                    const std::set<std::string>& removed = {}) -> std::string;
auto CompletePositions(const Tsugumi::Host::LayoutCompleteRequest& request)
    -> Tsugumi::Host::LayoutCompletedT;
auto LayoutHandles(Tsugumi::Host::RequestPayload type) -> bool;
auto LayoutHandle(const Tsugumi::Host::Request& request, uint64_t id)
    -> std::string;
auto MeasuredScene(const Tsugumi::Host::LayoutSceneT& scene) -> layout::Scene;
auto VersionCanvas(const Tsugumi::Host::VersionCanvasRequest& request)
    -> Tsugumi::Host::VersionCanvasT;
}  // namespace tsugumi::host
