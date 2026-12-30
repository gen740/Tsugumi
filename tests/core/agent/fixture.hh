#pragma once

// Behavior scenarios use the same native client as the CLI. Only public
// FlatBuffers requests, replies and notifications are inspected.
#include <flatbuffers/flatbuffers.h>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "../agent_fixture_server.hh"
#include "settings_values.hh"
#include "tsugumi/client/client.hh"
#include "tsugumi/protocol/agent_generated.h"
#include "view.hh"

namespace tsugumi::test {

namespace A = Tsugumi::Agent;
using namespace std::chrono_literals;
using Builder = flatbuffers::FlatBufferBuilder;
using Build = std::function<flatbuffers::Offset<void>(Builder&)>;

struct Reply {
  client::Bytes bytes;
  auto Value() const -> const A::Reply* {
    const auto* message = A::GetMessage(bytes.data());
    const auto* reply = message->payload_as_Reply();
    if (!reply) throw std::runtime_error("Agent returned no reply payload");
    return reply;
  }
  auto HostValue() const -> const H::Reply* {
    return H::GetMessage(bytes.data())->payload_as_Reply();
  }
  auto Failure() const -> const Tsugumi::Service::Failure* {
    return H::MessageBufferHasIdentifier(bytes.data())
               ? HostValue()->value_as_Failure()
               : Value()->value_as_Failure();
  }
  auto Code() const -> std::string {
    const auto* f = Failure();
    return f ? Tsugumi::Service::EnumNameFailureCode(f->code()) : "";
  }
  auto RequestId() const -> std::string {
    const auto* f = Failure();
    return f && f->request_id() ? f->request_id()->str() : "";
  }
  auto View() const -> std::string {
    if (const auto* f = Failure())
      throw std::runtime_error(
          std::string(Tsugumi::Service::EnumNameFailureCode(f->code())) + ": " +
          f->message()->str());
    if (H::MessageBufferHasIdentifier(bytes.data())) {
      const auto* r = HostValue();
      switch (r->value_type()) {
        case H::ReplyPayload::DemoPaths:
          return test::View(r->value_as_DemoPaths());
        case H::ReplyPayload::TextResult:
          return test::View(r->value_as_TextResult());
        case H::ReplyPayload::HelloResult:
          return test::View(r->value_as_HelloResult());
        case H::ReplyPayload::Acknowledgement:
          return test::View(r->value_as_Acknowledgement());
        case H::ReplyPayload::ProjectDefaults:
          return test::View(r->value_as_ProjectDefaults());
        case H::ReplyPayload::ProjectInfo:
          return test::View(r->value_as_ProjectInfo());
        case H::ReplyPayload::ProjectLocation:
          return test::View(r->value_as_ProjectLocation());
        case H::ReplyPayload::RecentProject:
          return test::View(r->value_as_RecentProject());
        case H::ReplyPayload::RecentList:
          return test::View(r->value_as_RecentList()->projects());
        case H::ReplyPayload::DemoList:
          return test::View(r->value_as_DemoList()->demos());
        default:
          throw std::runtime_error("Unexpected typed Host reply");
      }
    }
    const auto* r = Value();
    switch (r->value_type()) {
      case A::ReplyPayload::HelloResult:
        return test::View(r->value_as_HelloResult());
      case A::ReplyPayload::Acknowledgement:
        return test::View(r->value_as_Acknowledgement());
      case A::ReplyPayload::EventsPage:
        return test::View(r->value_as_EventsPage());
      case A::ReplyPayload::ToolCatalog:
        return test::View(r->value_as_ToolCatalog()->tools());
      case A::ReplyPayload::ToolResult:
        return test::View(r->value_as_ToolResult());
      case A::ReplyPayload::CallId:
        return test::View(r->value_as_CallId());
      case A::ReplyPayload::DecisionList:
        return test::View(r->value_as_DecisionList());
      case A::ReplyPayload::TextResult:
        return test::View(r->value_as_TextResult());
      default:
        throw std::runtime_error("Unexpected typed Agent reply");
    }
  }
};

inline auto Call(client::Connection& connection, A::RequestPayload type,
                 const Build& build) -> Reply {
  auto pending = connection.Call(
      [&](uint64_t id) {
        Builder builder;
        const auto value = build(builder);
        const auto request = A::CreateRequest(builder, type, value);
        A::FinishMessageBuffer(
            builder, A::CreateMessage(builder, id, A::Payload::Request,
                                      request.Union()));
        return client::Bytes(builder.GetBufferPointer(),
                             builder.GetBufferPointer() + builder.GetSize());
      },
      5s);
  auto result = pending.get();
  if (result.error)
    throw std::runtime_error("Agent transport: " + result.error.message);
  return {std::move(result.bytes)};
}

inline auto Call(client::Connection& connection, H::RequestPayload type,
                 const Build& build) -> Reply {
  auto result =
      connection
          .Call(
              [&](uint64_t id) {
                Builder b;
                const auto value = build(b);
                const auto request = H::CreateRequest(b, type, value);
                H::FinishMessageBuffer(
                    b, H::CreateMessage(b, id, H::Payload::Request,
                                        request.Union()));
                return client::Bytes(b.GetBufferPointer(),
                                     b.GetBufferPointer() + b.GetSize());
              },
              5s)
          .get();
  if (result.error)
    throw std::runtime_error("Host transport: " + result.error.message);
  return {std::move(result.bytes)};
}

class AgentFixture : public ::testing::Test {
 protected:
  auto SetUp() -> void override {
    Write(
        directory.path / "demos/ja/index.json",
        R"({"demos":[{"id":"example","path":"example","title":"Example","description":"A bundled demo."}]})");
    Write(directory.path / "demos/ja/example.json",
          R"({"example":"BUNDLED_DEMO"})");
    Write(directory.path / "private.json",
          R"({"secret":"PRIVATE_OUTSIDE_DEMO"})");
    std::filesystem::create_symlink(directory.path / "private.json",
                                    directory.path / "demos/escape.json");
    StartHost();
  }

  auto TearDown() -> void override {
    host.reset();
    external.reset();
    human.reset();
    service.Stop();
  }

  std::vector<std::string> extra_host_arguments;

  auto StartHost() -> void {
    std::filesystem::remove(directory.path / "state/host.ready");
    std::vector<std::string> arguments{
        TSUGUMI_HOST_BINARY,
        "--state-dir",
        (directory.path / "state").string(),
        "--application-name",
        "Tsugumi RPC fixture",
        "--unix",
        (directory.path / "agent.sock").string(),
        "--socket-dir",
        (directory.path / "broker").string(),
        "--run-scratch-root",
        (directory.path / "run-scratch").string(),
        "--demos-dir",
        (directory.path / "demos").string(),
        "--listen",
        "127.0.0.1:0"};
    arguments.insert(arguments.end(), extra_host_arguments.begin(),
                     extra_host_arguments.end());
    service.Start(arguments, directory.path / "host.log");
    ready = Readiness(service, directory.path / "state/host.ready",
                      directory.path / "host.log");
    human = Connect(true);
    external = Connect(false);
    host = ConnectHost();
  }

  auto CrashHost() -> void { service.Stop(true); }

  auto Connect(bool user, bool websocket = false)
      -> std::unique_ptr<client::Connection> {
    client::Options options;
    options.protocol = client::Protocol::Agent;
    options.endpoint = websocket ? JsonString(ready, "/endpoint")
                                 : "unix:" + JsonString(ready, "/unix_socket");
    auto connection = std::make_unique<client::Connection>(options);
    auto opened = connection->Start();
    if (auto error = opened.get()) throw std::runtime_error(error.message);
    auto hello =
        Call(*connection, A::RequestPayload::HelloRequest, [&](Builder& b) {
          return Tsugumi::Service::CreateHelloRequest(
                     b, b.CreateString(JsonString(
                            ready, user ? "/user_token" : "/external_token")))
              .Union();
        });
    if (!hello.Value()->value_as_HelloResult())
      throw std::runtime_error("Agent rejected a valid client credential");
    return connection;
  }

  auto ConnectHost(bool user = true, bool accepted = true)
      -> std::unique_ptr<client::Connection> {
    client::Options options;
    options.protocol = client::Protocol::Host;
    options.endpoint = "unix:" + JsonString(ready, "/host_socket");
    auto connection = std::make_unique<client::Connection>(options);
    if (auto error = connection->Start().get())
      throw std::runtime_error(error.message);
    const auto hello =
        Call(*connection, H::RequestPayload::HelloRequest, [&](Builder& b) {
          return Tsugumi::Service::CreateHelloRequest(
                     b, b.CreateString(JsonString(
                            ready, user ? "/user_token" : "/external_token")))
              .Union();
        });
    if (accepted != (hello.HostValue()->value_as_HelloResult() != nullptr))
      throw std::runtime_error("Unexpected Host authentication result");
    return connection;
  }

  auto Session() const -> std::string { return "external-" + project_id; }

  auto Inspect(const std::string& conversation, std::string operation = {})
      -> Reply {
    if (operation.empty())
      operation = "inspect-" + std::to_string(++operation_id);
    return Call(*external, A::RequestPayload::ToolCallRequest, [&](Builder& b) {
      return A::CreateToolCallRequest(
                 b, b.CreateString(conversation), b.CreateString(project_id),
                 b.CreateString("project_inspect"),
                 b.CreateString(R"({"sections":["cards","wires","files","settings","notes","diagnostics","run","layout","definitions"]})"),
                 b.CreateString(operation))
          .Union();
    });
  }

  auto Tool(const std::string& conversation, const std::string& name,
            const std::string& arguments, std::string operation = {}) -> Reply {
    if (operation.empty()) operation = "tool-" + std::to_string(++operation_id);
    return Call(*external, A::RequestPayload::ToolCallRequest, [&](Builder& b) {
      return A::CreateToolCallRequest(
                 b, b.CreateString(conversation), b.CreateString(project_id),
                 b.CreateString(name), b.CreateString(arguments),
                 b.CreateString(operation))
          .Union();
    });
  }

  auto ScopedTool(const std::vector<std::string>& cards, const std::string& name,
                  const std::string& arguments) -> Reply {
    A::ToolCallRequestT request;
    request.project_id = project_id;
    request.conversation_id = Session() + "-helper-" + std::string(64, 'a');
    request.op_id = "scoped-" + std::to_string(++operation_id);
    request.name = name;
    request.arguments_json = arguments;
    request.scope = std::make_unique<A::HelperScopeT>();
    request.scope->read_cards = std::make_unique<A::HelperCardsT>();
    request.scope->write_cards = std::make_unique<A::HelperCardsT>();
    request.scope->run_cards = std::make_unique<A::HelperCardsT>();
    request.scope->read_cards->cards = request.scope->write_cards->cards = cards;
    return Call(*external, A::RequestPayload::ToolCallRequest, [&](Builder& b) {
      return A::ToolCallRequest::Pack(b, &request).Union();
    });
  }

  auto Settings(const std::map<std::string, std::string>& change) -> Reply {
    const auto current =
        Call(*host, H::RequestPayload::SettingsGetRequest, [](Builder& b) {
          return H::CreateSettingsGetRequest(b, b.CreateString("desktop"))
              .Union();
        });
    const auto revision =
        current.HostValue()->value_as_Settings()->revision()->str();
    return Call(*host, H::RequestPayload::SettingsUpdateRequest,
                [&](Builder& b) {
                  std::vector<flatbuffers::Offset<H::Setting>> items;
                  for (const auto& [key, value] : change)
                    items.push_back(H::CreateSetting(
                        b, b.CreateString(key),
                        b.CreateVector(SettingBytes(value))));
                  return H::CreateSettingsUpdateRequest(
                             b, b.CreateString("desktop"),
                             b.CreateString(revision), b.CreateVector(items))
                      .Union();
                });
  }

  // Stores an API key the host redacts from records and replies.
  auto Events(const std::string& conversation, bool user = true) -> Reply {
    return Call(user ? *human : *external, A::RequestPayload::EventsRequest,
                [&](Builder& b) {
                  return A::CreateEventsRequest(b, b.CreateString(conversation),
                                                0, 1000)
                      .Union();
                });
  }

  TemporaryDirectory directory;
  ChildProcess service;
  std::string ready;
  std::string project_id;
  std::unique_ptr<client::Connection> host;
  std::unique_ptr<client::Connection> human;
  std::unique_ptr<client::Connection> external;
  uint64_t operation_id = 0;
};

}  // namespace tsugumi::test
