// hostd's side of tsugumi-agentd: starts it with one end of a socket pair,
// calls it over the private link (agent/link.hh), and starts it again on the
// next call after it has stopped. Stopping hostd stops it.
#pragma once

#include <sys/types.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>

#include "agent/link.hh"

namespace tsugumi::host {
class AgentProcess {
 public:
  struct Options {
    std::filesystem::path executable;
    std::filesystem::path home_sessions;
    std::string application;
  };
  // handler serves the Agent's calls to the host; exited runs when a started
  // Agent process has gone away.
  AgentProcess(Options options, agent::Link::Handler handler,
               std::function<void()> exited);
  ~AgentProcess();
  AgentProcess(const AgentProcess&) = delete;
  auto operator=(const AgentProcess&) -> AgentProcess& = delete;

  // Starts the Agent if it is not running.
  auto Start() -> void;
  // Calls the Agent, starting it first when it is not running.
  auto Call(agent::Link::Method method, std::string body = "{}",
            std::stop_token stop = {}) -> std::string;
  // Calls the Agent only if it is running; nullopt otherwise.
  auto CallRunning(agent::Link::Method method, std::string body = "{}")
      -> std::optional<std::string>;
  // Closes the link and waits for the Agent to end its turns and exit.
  auto Stop() -> void;
  auto Pid() const -> pid_t;

 private:
  auto Ensure() -> std::shared_ptr<agent::Link>;
  auto Reap() -> void;

  Options options_;
  agent::Link::Handler handler_;
  std::function<void()> exited_;
  mutable std::mutex mutex_;
  bool stopped_ = false;
  pid_t pid_ = -1;
  std::shared_ptr<agent::Link> link_;
};
}  // namespace tsugumi::host
