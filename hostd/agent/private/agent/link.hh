// The private link between tsugumi-hostd and tsugumi-agentd
// (protocol/agent_link.fbs). Either side calls the other's methods; calls
// run concurrently and a call can be cancelled. When the peer goes away,
// every waiting call fails with "unavailable".
#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

#include "tsugumi/protocol/agent_link_generated.h"
#include "tsugumi/protocol/service_common_generated.h"

namespace tsugumi::agent {
class Link {
 public:
  using Method = Tsugumi::AgentLink::Method;
  // Runs one call from the peer and returns its result. Throwing
  // host::Failure replies with its code; other exceptions reply with
  // "internal_error".
  using Handler = std::function<std::string(
      Method method, const std::string& body, std::stop_token)>;

  // Takes ownership of fd.
  Link(int fd, Handler handler);
  ~Link();
  Link(const Link&) = delete;
  auto operator=(const Link&) -> Link& = delete;

  // Called when the link closes, before its waiting calls fail, so that their
  // callers see the closing first. Close may call it more than once.
  std::function<void()> closing;
  // Called once on the reader thread when the peer has gone away.
  std::function<void()> closed;
  auto Start() -> void;
  auto Call(Method method, std::string body,
            std::stop_token stop = {}) -> std::string;
  auto Open() const -> bool;
  // Shuts the socket down; waiting calls fail and the reader ends.
  auto Close() -> void;

 private:
  struct Pending {
    bool done = false;
    bool failed = false;
    Tsugumi::Service::FailureCode code{};
    std::string body;
    std::string request;
  };
  auto Send(uint64_t id, uint8_t kind, Method method,
            std::string_view body, Tsugumi::Service::FailureCode code = {},
            std::string_view message = {}, std::string_view request = {})
      -> void;
  auto Read() -> void;
  auto Serve(uint64_t id, Method method, std::string body) -> void;

  int fd_;
  Handler handler_;
  mutable std::mutex mutex_;
  std::mutex write_;
  std::condition_variable changed_;
  bool open_ = true;
  uint64_t next_ = 1;
  std::map<uint64_t, std::shared_ptr<Pending>> pending_;
  std::map<uint64_t, std::shared_ptr<std::stop_source>> serving_;
  size_t active_ = 0;  // calls from the peer still running
  std::jthread reader_;
};
}  // namespace tsugumi::agent
