#include "fixture.hh"
#include "tsugumi/protocol/host_state_generated.h"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/sqlite.hh"

namespace tsugumi::test {
namespace {
class ModelsFixture : public AgentFixture {
 protected:
  // Each profile is its own connection: endpoint, key and catalog.
  auto Models(std::string id, const ModelServer* server = nullptr,
              bool websocket = false, std::string profile = "desktop")
      -> Reply {
    if (server) {
      const auto configured =
          Call(*host, H::RequestPayload::ProviderSetRequest, [&](Builder& b) {
            Tsugumi::Host::ProviderInputT config;
            config.endpoint = server->URL();
            config.api_key = "MODEL_KEY_SENTINEL";
            return H::CreateProviderSetRequest(
                       b, b.CreateString(profile), b.CreateString(id),
                       Tsugumi::Host::ProviderInput::Pack(b, &config))
                .Union();
          });
      if (!configured.Code().empty())
        throw std::runtime_error("cannot configure model catalog");
    }
    auto connection = websocket ? ConnectHost(true) : nullptr;
    return Call(connection ? *connection : *host,
                H::RequestPayload::ModelsListRequest, [&](Builder& b) {
                  return H::CreateModelsListRequest(b, b.CreateString(id),
                                                    server != nullptr,
                                                    b.CreateString(profile))
                      .Union();
                });
  }
};
TEST_F(ModelsFixture,
       RefreshPersistsDisplayNamesAndEmptyOrFailedRefreshKeepsThem) {
  const auto before = Models("anthropic", nullptr, true);
  ASSERT_TRUE(before.Code().empty());
  EXPECT_EQ(before.View(), "[]");
  ModelServer provider;
  provider.QueueHTTP(
      R"({"data":[{"id":"model-a","display_name":"Model A","max_input_tokens":1000000},{"id":"model-b","max_input_tokens":null},{"id":"model-MODEL_KEY_SENTINEL","display_name":"{\"type\":\"MODEL_KEY_SENTINEL\"}"}]})");
  const auto fresh = Models("anthropic", &provider);
  ASSERT_TRUE(fresh.Code().empty());
  EXPECT_EQ(JsonString(fresh.View(), "/0/name"), "Model A");
  EXPECT_EQ(JsonString(fresh.View(), "/1/name"), "model-b");
  {
    namespace HS = Tsugumi::HostState;
    sql::Db db((directory.path / "state/host.sqlite").string(), true);
    auto row = db.prepare("SELECT typeof(models),models FROM model_lists");
    ASSERT_TRUE(row.step());
    EXPECT_EQ(row.text(0), "blob");
    const auto bytes = row.blob(1);
    EXPECT_FALSE(bytes.contains("MODEL_KEY_SENTINEL"));
    const auto catalog = flat::decode<HS::ModelCatalog>(bytes);
    ASSERT_TRUE(catalog);
    ASSERT_EQ(catalog->models.size(), 3u);
    EXPECT_EQ(catalog->models[0]->context_window_tokens, 1000000u);
    EXPECT_EQ(catalog->models[1]->context_window_tokens, 0u);
    EXPECT_EQ(catalog->models[2]->id, "model-[redacted]");
    EXPECT_EQ(catalog->models[2]->name, R"({"type":"[redacted]"})");
  }
  const auto saved = fresh.View();
  EXPECT_EQ(Models("anthropic").View(), saved);
  EXPECT_EQ(provider.Requests().size(), 1u);
  EXPECT_EQ(Models("openai").View(), "[]");
  provider.QueueHTTP(R"({"data":[]})");
  EXPECT_EQ(Models("anthropic", &provider, true).View(), saved);
  provider.QueueHTTP(R"({"error":{"message":"offline"}})", 503);
  EXPECT_FALSE(Models("anthropic", &provider).Code().empty());
  EXPECT_EQ(Models("anthropic").View(), saved);
}
TEST_F(ModelsFixture, ConcurrentRefreshesKeepSeparateProviderCatalogs) {
  ModelServer first, second;
  first.QueueHTTP(R"({"data":[{"id":"a","display_name":"A"}]})");
  second.QueueHTTP(R"({"data":[{"id":"b","display_name":"B"}]})");
  auto a = std::async(std::launch::async,
                      [&] { return Models("anthropic", &first, true); });
  auto b = std::async(std::launch::async,
                      [&] { return Models("openai", &second, true); });
  ASSERT_TRUE(a.get().Code().empty());
  ASSERT_TRUE(b.get().Code().empty());
  EXPECT_EQ(JsonString(Models("anthropic").View(), "/0/id"), "a");
  EXPECT_EQ(JsonString(Models("openai").View(), "/0/id"), "b");
}

TEST_F(ModelsFixture, SameProviderConnectionsKeepTheirOwnCatalogs) {
  ModelServer provider;
  provider.QueueHTTP(
      R"({"data":[{"id":"shared","display_name":"First connection","max_input_tokens":1000000}]})");
  ASSERT_TRUE(Models("anthropic", &provider, false, "first").Code().empty());
  provider.QueueHTTP(
      R"({"data":[{"id":"shared","display_name":"Second connection","max_input_tokens":128000}]})");
  ASSERT_TRUE(Models("anthropic", &provider, false, "second").Code().empty());
  EXPECT_EQ(
      JsonString(Models("anthropic", nullptr, true, "first").View(), "/0/name"),
      "First connection");
  EXPECT_EQ(JsonString(Models("anthropic", nullptr, true, "second").View(),
                       "/0/name"),
            "Second connection");
  EXPECT_EQ(Models("anthropic").View(), "[]");
  host.reset();
  external.reset();
  human.reset();
  service.Stop();
  StartHost();
  EXPECT_EQ(
      JsonString(Models("anthropic", nullptr, true, "first").View(), "/0/name"),
      "First connection");
  EXPECT_EQ(JsonString(Models("anthropic", nullptr, true, "second").View(),
                       "/0/name"),
            "Second connection");
}
}  // namespace
}  // namespace tsugumi::test
