#pragma once

#include <string_view>

#include "tsugumi/client/client.hh"

namespace tsugumi::client {

// Use an authenticated Host connection. The resulting frames contain
// ViewWindows or ViewActionResult, or a Host Failure.
auto ListViews(Connection& host, std::string_view project,
               std::chrono::milliseconds timeout = {}) -> std::future<Result>;
auto SnapshotView(Connection& host, std::string_view project,
                  std::string_view session,
                  std::chrono::milliseconds timeout = {})
    -> std::future<Result>;

}  // namespace tsugumi::client
