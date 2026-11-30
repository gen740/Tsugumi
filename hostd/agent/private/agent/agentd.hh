// tsugumi-agentd: the Agent process. hostd starts it with one end of a
// socket pair and relays Agent RPC to it; it runs model turns, helpers and
// conversation files, and reaches the host's projects, settings, approvals
// and tool executor over the same link (docs/design/Agent.md#the-agent-process).
#pragma once

#include <filesystem>
#include <string>

namespace tsugumi::agent {
struct AgentOptions {
  int fd = -1;                          // the link to hostd
  std::filesystem::path home_sessions;  // Home conversations
  std::string application = "tsugumi-hostd";
};
auto RunAgent(AgentOptions options) -> int;
auto AgentMain(int argc, char** argv) -> int;
}  // namespace tsugumi::agent
