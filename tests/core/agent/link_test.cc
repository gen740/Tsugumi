#include "agent/link.hh"

#include <gtest/gtest.h>
#include <sys/socket.h>

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace tsugumi::agent {
namespace {
using namespace std::chrono_literals;

TEST(AgentLink, CancellationImmediatelyFollowingACallReachesItsHandler) {
  int sockets[2];
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sockets), 0);
  Link client(sockets[0], {});
  Link server(sockets[1],
              [](Link::Method, const std::string& body, std::stop_token stop) {
                if (body == "next")
                  return stop.stop_requested() ? "cancelled" : "ok";
                std::mutex mutex;
                std::unique_lock lock(mutex);
                std::condition_variable_any changed;
                changed.wait_for(lock, stop, 2s, [] { return false; });
                return stop.stop_requested() ? "cancelled" : "timed out";
              });
  server.Start();
  client.Start();
  // Registration of a callback on an already stopped token sends Cancel
  // immediately after Call, even if the peer's handler has not started.
  std::stop_source stop;
  stop.request_stop();
  for (int i = 0; i < 8; ++i)
    ASSERT_EQ(client.Call(Link::Method::tool_run, "wait", stop.get_token()),
              "cancelled");
  EXPECT_EQ(client.Call(Link::Method::tool_run, "next"), "ok");
}
}  // namespace
}  // namespace tsugumi::agent
