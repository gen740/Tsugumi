#pragma once

#include "launch.hh"

namespace tsugumi::cli {
// A project observes its own approvals. Settings owns a sign-in attempt.
void DesktopEvents(const Launch& launch, const std::string& project);
}  // namespace tsugumi::cli
