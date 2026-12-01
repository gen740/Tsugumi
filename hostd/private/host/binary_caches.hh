#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "tsugumi/protocol/host_generated.h"

namespace tsugumi::host {
// Host-owned settings (SUPPORT/binary-caches.bin, protocol/binary_caches.fbs)
// and the immutable configuration supplied at guest boot.
struct BinaryCacheSnapshot {
  std::string configuration;
  std::string netrc;
  std::string problem;
};
struct BinaryCachePull {
  std::string endpoint, public_key, host, user, secret;
};
auto LoadBinaryCachePulls(const std::filesystem::path& support)
    -> std::vector<BinaryCachePull>;
// The stored list as the settings screens see it: never a password.
auto LoadBinaryCaches(const std::filesystem::path& support)
    -> Tsugumi::Host::BinaryCachesT;
// Validates and stores the whole list; an entry with a username and no
// password keeps the password stored for its id. Returns what was stored.
auto SaveBinaryCaches(const std::filesystem::path& support,
                      const Tsugumi::Host::BinaryCachesPutRequestT& request)
    -> Tsugumi::Host::BinaryCachesT;
auto PrepareBinaryCaches(const std::filesystem::path& support)
    -> BinaryCacheSnapshot;
}  // namespace tsugumi::host
