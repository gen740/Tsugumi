// One way for every local caller (the tsugumi command, the Claude Code
// plugin's MCP server) to reach the same hostd: the launch arguments come
// from the same environment and defaults, and `tsugumi-hostd --ensure`
// either becomes the host or reports the one that already runs.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "tsugumi/client/client.hh"
#include "tsugumi/protocol/host_generated.h"

namespace tsugumi::cli {

struct Launch {
  std::filesystem::path root;      // checkout or installed runtime (VERSION)
  std::filesystem::path app;       // the Mac app this command is bundled in (else empty)
  std::string version;             // the app's CFBundleShortVersionString
  std::filesystem::path hostd;
  std::filesystem::path state;     // hostd's state folder
  std::filesystem::path web_root;  // the built page
  std::filesystem::path demos;     // --demos-dir (empty: hostd's own default)
  std::string application;
  int web_port = 0;                // 0: the usual one, or any free port
  std::vector<std::string> runtime;  // native binaries, or the shared Mac VM
  // The launchd label of the Mac app's own host (its launch agent), when the
  // command is bundled in that app and uses the app's state folder: launchd,
  // not this command, starts that hostd. Empty: the command starts hostd
  // itself (a checkout, an installed command, an isolated state folder).
  std::string agent;
};

/** host.ready: what hostd publishes to local clients of this user. */
using Ready = Tsugumi::Host::HostReadyT;

auto LaunchFromEnvironment(const std::filesystem::path& executable,
                           std::string application = "tsugumi") -> Launch;
/** Starts hostd detached (or its launch agent) when none runs, else reads
 *  the running one. */
auto EnsureHost(const Launch& launch) -> Ready;
// A read-only viewer may observe an existing host without starting one.
auto RunningHost(const Launch& launch) -> std::optional<Ready>;

auto ConnectUserHost(const Ready& ready) -> std::unique_ptr<client::Connection>;

/** The Agent socket after a successful Hello: as the user (the command's own
 *  requests) or as the external principal (the Claude Code plugin). */
auto ConnectAgent(const Ready& ready, bool user) -> std::unique_ptr<client::Connection>;

}  // namespace tsugumi::cli
