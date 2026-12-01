// Removes secret values from text the Agent keeps or shows.
#pragma once

#include <string>
#include <vector>

namespace tsugumi::agent {
// JSON keeps its protocol keys and enum values; only data strings can hold a
// copied credential. Other text is redacted as it is.
auto ScrubSecrets(std::string raw, const std::vector<std::string>& secrets)
    -> std::string;
}  // namespace tsugumi::agent
