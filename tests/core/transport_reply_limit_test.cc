// Ordering, coalescing and reply limits on the transport's output queue.
#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <string>

#include "host/wire_endpoint.hh"
#include "tsugumi/client/client.hh"
#include "tsugumi/protocol/agent_generated.h"
#include "tsugumi/rpc/frame.hh"
#include "tsugumi/rpc/lanes.hh"
#include "tsugumi/rpc/unix_socket.hh"

namespace tsugumi::test {
namespace {
using namespace std::chrono_literals;
namespace A = Tsugumi::Agent;
namespace S = Tsugumi::Service;

constexpr uint32_t kLimit = 4096;

TEST(TransportNotes, ReplacesInPlaceAndForgetsSentOrClearedKeys) {
  struct Sink : RequestSink {
    std::promise<ConnId> connected;
    auto hello(const RequestIn& request)
        -> std::pair<std::string, bool> override {
      connected.set_value(request.conn);
      return {"ready", true};
    }
    void dispatch(RequestIn) override {}
    void disconnected(ConnId) override {}
  } sink;
  ServerOptions options;
  options.unix_path = (std::filesystem::temp_directory_path() /
                       ("notes-" + std::to_string(::getpid())))
                          .string();
  options.codec.inspect = [](auto, auto) { return FrameInfo{1, true}; };
  options.codec.completed = [](auto) { return 0; };
  TransportServer server(options, &sink);
  server.start();
  const auto address = unix_socket::Address(options.unix_path);
  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  ASSERT_GE(fd, 0);
  const timeval timeout{5, 0};
  ASSERT_EQ(::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout),
            0);
  ASSERT_EQ(::connect(fd, reinterpret_cast<const sockaddr*>(&address),
                      sizeof address),
            0);
  rpc::frame::Write(fd, "hello", kLimit);
  ASSERT_EQ(rpc::frame::Read(fd, kLimit), "ready");
  const auto id = sink.connected.get_future().get();
  auto send = [&](std::string key, std::string value) {
    PendingMessage note;
    note.coalesce_key = std::move(key);
    note.build = [value](const PendingMessage::Emit& emit) { emit(value); };
    server.send_note(id, std::move(note));
  };
  // One ordered action guarantees all replacements precede the first write.
  server.ordered(id, [&] {
    send("x", "stale");
    server.send(id, "reply");
    server.clear_notes(id);
    send("x", "early");
    send("y", "other");
    send("x", "latest");
    send("", "first final");
    send("", "second final");
  });
  for (auto value : {"reply", "latest", "other", "first final", "second final"})
    EXPECT_EQ(rpc::frame::Read(fd, kLimit), value);
  server.ordered(id, [&] { send("x", "again"); });
  EXPECT_EQ(rpc::frame::Read(fd, kLimit), "again");
  ::close(fd);
  server.stop();
}

// Replies to a ToolCallRequest with a text as long as its arguments ask.
class EchoSink final : public RequestSink {
 public:
  TransportServer* server = nullptr;
  auto hello(const RequestIn& request) -> std::pair<std::string, bool> override {
    return {Reply(request.request_id, ""), true};
  }
  auto dispatch(RequestIn request) -> void override {
    const auto* call = A::GetMessage(request.frame->data())
                           ->payload_as_Request()
                           ->value_as_ToolCallRequest();
    const auto size = call ? std::stoul(call->arguments_json()->str()) : 0;
    if (size == 1) throw std::runtime_error("private dispatch detail");
    if (size == 2) {
      request.submit(lane_, [] { throw 17; });
      return;
    }
    server->reply(request.conn,
                  Reply(request.request_id, std::string(size, 'x')));
  }
  auto disconnected(ConnId) -> void override {}

 private:
  Lane lane_{1};
  static auto Reply(uint64_t id, const std::string& text) -> std::string {
    flatbuffers::FlatBufferBuilder b;
    flatbuffers::Offset<void> value;
    A::ReplyPayload type;
    if (text.empty()) {
      type = A::ReplyPayload::HelloResult;
      value = S::CreateHelloResult(b, b.CreateString("test"),
                                    S::Principal::external_agent)
                  .Union();
    } else {
      type = A::ReplyPayload::ToolResult;
      value = A::CreateToolResult(b, b.CreateString(text)).Union();
    }
    auto reply = A::CreateReply(b, type, value);
    A::FinishMessageBuffer(
        b, A::CreateMessage(b, id, A::Payload::Reply, reply.Union()));
    return {reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()};
  }
};

auto Request(uint64_t id, flatbuffers::FlatBufferBuilder& b,
             flatbuffers::Offset<void> value, A::RequestPayload type)
    -> client::Bytes {
  auto request = A::CreateRequest(b, type, value);
  A::FinishMessageBuffer(
      b, A::CreateMessage(b, id, A::Payload::Request, request.Union()));
  return {b.GetBufferPointer(), b.GetBufferPointer() + b.GetSize()};
}

auto ToolCall(client::Connection& connection, size_t bytes) -> client::Result {
  return connection
      .Call(
          [bytes](uint64_t id) {
            flatbuffers::FlatBufferBuilder b;
            auto value = A::CreateToolCallRequest(
                b, b.CreateString("c"), 0, b.CreateString("t"),
                b.CreateString(std::to_string(bytes)), b.CreateString("op"));
            return Request(id, b, value.Union(),
                           A::RequestPayload::ToolCallRequest);
          },
          5s)
      .get();
}

TEST(TransportReplyLimit, OversizedReplyFailsOnlyItsRequest) {
  char pattern[] = "/tmp/t-limit-XXXXXX";
  ASSERT_NE(::mkdtemp(pattern), nullptr);
  const std::filesystem::path directory = pattern;
  EchoSink sink;
  ServerOptions listen;
  AgentEndpoint(listen);
  listen.unix_path = (directory / "a").string();
  listen.limits.max_frame_bytes = kLimit;
  TransportServer server(listen, &sink);
  sink.server = &server;
  server.start();
  {
    client::Options options;
    options.endpoint = "unix:" + listen.unix_path;
    options.protocol = client::Protocol::Agent;
    client::Connection connection(options);
    ASSERT_FALSE(connection.Start().get());
    const auto hello =
        connection
            .Call(
                [](uint64_t id) {
                  flatbuffers::FlatBufferBuilder b;
                  auto value = S::CreateHelloRequest(b, b.CreateString("token"));
                  return Request(id, b, value.Union(),
                                 A::RequestPayload::HelloRequest);
                },
                5s)
            .get();
    ASSERT_FALSE(hello.error) << hello.error.message;

    const auto large = ToolCall(connection, kLimit * 2);
    ASSERT_FALSE(large.error) << large.error.message;
    const auto* failure = A::GetMessage(large.bytes.data())
                              ->payload_as_Reply()
                              ->value_as_Failure();
    ASSERT_NE(failure, nullptr);
    EXPECT_EQ(failure->code(), Tsugumi::Service::FailureCode::resource_limit);

    for (auto size : {1, 2}) {
      const auto failed = ToolCall(connection, size);
      ASSERT_FALSE(failed.error) << failed.error.message;
      const auto* error = A::GetMessage(failed.bytes.data())
                              ->payload_as_Reply()
                              ->value_as_Failure();
      ASSERT_NE(error, nullptr);
      EXPECT_EQ(error->code(), Tsugumi::Service::FailureCode::internal_error);
      EXPECT_EQ(error->message()->str(),
                "The service could not complete the request");
    }

    const auto small = ToolCall(connection, 16);
    ASSERT_FALSE(small.error) << small.error.message;
    const auto* result = A::GetMessage(small.bytes.data())
                             ->payload_as_Reply()
                             ->value_as_ToolResult();
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(result->text()->size(), 16u);
  }
  server.stop();
  std::filesystem::remove_all(directory);
}

}  // namespace
}  // namespace tsugumi::test
