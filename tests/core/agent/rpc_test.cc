#include "project_fixture.hh"
#include "tsugumi/protocol/tsugumi_generated.h"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::test {
namespace {
namespace R = Tsugumi::RPC;
TEST_F(AgentFixture, UnixAndWebSocketExposeTheSameAgentProtocol) {
  auto websocket = Connect(false, true);
  namespace J = ::tsugumi::json;
  const auto catalog = [](auto& client) {
    const auto reply =
        Call(client, A::RequestPayload::ToolCatalogRequest,
             [](Builder& b) { return A::CreateToolCatalogRequest(b).Union(); });
    EXPECT_TRUE(reply.Code().empty());
    std::map<std::string, J::Members> tools;
    for (const auto& raw : J::Array(reply.View())) {
      auto tool = J::Object(raw);
      const auto name = J::Text(tool, "name");
      EXPECT_TRUE(tools.emplace(name, std::move(tool)).second) << name;
    }
    return tools;
  };
  const auto unix_tools = catalog(*external);
  EXPECT_EQ(unix_tools, catalog(*websocket));
  for (const auto* name : {"project_inspect", "read", "tools"})
    EXPECT_TRUE(unix_tools.contains(name)) << name;
  for (const auto* name : {"run_latest_invocations", "version_diff", "delegate", "guide_show"})
    EXPECT_FALSE(unix_tools.contains(name)) << name;
  for (const auto& entry : unix_tools)
    EXPECT_FALSE(entry.first.starts_with("guide_")) << entry.first;
  EXPECT_FALSE(unix_tools.contains("project_save"));
}

TEST_F(AgentFixture, ProjectProtocolCannotBeUsedOnTheAgentSocket) {
  client::Options options;
  options.protocol = client::Protocol::Project;
  options.endpoint = "unix:" + JsonString(ready, "/unix_socket");
  client::Connection wrong(options);
  ASSERT_FALSE(wrong.Start().get());
  auto result =
      wrong
          .Call(
              [](uint64_t id) {
                Builder b;
                const auto hello = R::CreateSessionHelloRequest(b);
                const auto request = R::CreateRequest(
                    b, R::RequestPayload::SessionHelloRequest, hello.Union());
                R::FinishMessageBuffer(
                    b, R::CreateMessage(b, id, R::Payload::Request,
                                        request.Union()));
                return client::Bytes(b.GetBufferPointer(),
                                     b.GetBufferPointer() + b.GetSize());
              },
              2s)
          .get();
  EXPECT_TRUE(result.error);
  EXPECT_TRUE(service.Alive());
  EXPECT_TRUE(
      Call(*external, A::RequestPayload::ToolCatalogRequest,
           [](Builder& b) { return A::CreateToolCatalogRequest(b).Union(); })
          .Code()
          .empty());
}

TEST_F(AgentProjectFixture, BundledDemosAreReadableButSymlinksAndTraversalAreNot) {
  StartProject();
  const auto conversation = Session();
  const auto listed = Tool(conversation, "demo_list", "{}");
  ASSERT_TRUE(listed.Code().empty());
  EXPECT_EQ(
      listed.Value()->value_as_ToolResult()->text()->str(),
      R"([{"description":"A bundled demo.","name":"Example","path":"ja/example"}])");
  const auto tool =
      Tool(conversation, "demo_read", R"({"path":"ja/example.json"})");
  ASSERT_TRUE(tool.Code().empty());
  EXPECT_TRUE(tool.Value()->value_as_ToolResult()->text()->str().contains(
      "BUNDLED_DEMO"));
  const auto paths =
      Call(*host, H::RequestPayload::DemoListRequest,
           [](Builder& b) { return H::CreateDemoListRequest(b).Union(); });
  ASSERT_NE(paths.HostValue()->value_as_DemoPaths(), nullptr);
  EXPECT_TRUE(paths.View().contains("ja/example.json"));
  const auto good =
      Call(*host, H::RequestPayload::DemoReadRequest, [](Builder& b) {
        return H::CreateDemoReadRequest(b, b.CreateString("ja/example.json"))
            .Union();
      });
  EXPECT_TRUE(good.View().contains("BUNDLED_DEMO"));
  for (const auto* path : {"../private.json", "escape.json", "/private.json"}) {
    SCOPED_TRACE(path);
    const auto reply =
        Call(*host, H::RequestPayload::DemoReadRequest, [&](Builder& b) {
          return H::CreateDemoReadRequest(b, b.CreateString(path)).Union();
        });
    EXPECT_FALSE(reply.Code().empty());
    EXPECT_FALSE(std::string(reinterpret_cast<const char*>(reply.bytes.data()),
                             reply.bytes.size())
                     .contains("PRIVATE_OUTSIDE_DEMO"));
  }
}
}  // namespace
}  // namespace tsugumi::test
