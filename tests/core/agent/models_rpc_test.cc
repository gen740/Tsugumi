#include <set>

#include "fixture.hh"
#include "tsugumi/protocol/host_state_generated.h"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/sqlite.hh"

namespace tsugumi::test {
namespace {
using Tsugumi::Service::ProviderId;
class ModelsFixture : public AgentFixture {
 protected:
  // Each profile is its own connection: key and catalog. A refresh reads the
  // local fixture provider, which `server` stands in for.
  auto Models(ProviderId id, const ModelServer* server = nullptr,
              std::string profile = "desktop") -> Reply {
    if (server &&
        !Settings({{"agent.fixturePort", std::to_string(server->Port())}})
             .Code()
             .empty())
      throw std::runtime_error("cannot point the fixture at the catalog");
    return Call(*host, H::RequestPayload::ModelsListRequest, [&](Builder& b) {
      return H::CreateModelsListRequest(b, id, server != nullptr,
                                        b.CreateString(profile))
          .Union();
    });
  }
};
TEST_F(ModelsFixture,
       RefreshPersistsDisplayNamesAndEmptyOrFailedRefreshKeepsThem) {
  const auto before = Models(ProviderId::fixture);
  ASSERT_TRUE(before.Code().empty());
  EXPECT_EQ(before.View(), "[]");
  // A stored API key never reaches a saved catalog.
  ASSERT_TRUE(StoreKey(ProviderId::anthropic, "MODEL_KEY_SENTINEL")
                  .Code()
                  .empty());
  ModelServer provider;
  provider.QueueHTTP(
      R"({"data":[{"id":"model-a","display_name":"Model A","max_input_tokens":1000000},{"id":"model-b","max_input_tokens":null},{"id":"model-MODEL_KEY_SENTINEL","display_name":"{\"type\":\"MODEL_KEY_SENTINEL\"}"}]})");
  const auto fresh = Models(ProviderId::fixture, &provider);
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
  EXPECT_EQ(Models(ProviderId::fixture).View(), saved);
  EXPECT_EQ(provider.Requests().size(), 1u);
  EXPECT_EQ(Models(ProviderId::anthropic).View(), "[]");
  provider.QueueHTTP(R"({"data":[]})");
  EXPECT_EQ(Models(ProviderId::fixture, &provider).View(), saved);
  provider.QueueHTTP(R"({"error":{"message":"offline"}})", 503);
  EXPECT_FALSE(Models(ProviderId::fixture, &provider).Code().empty());
  EXPECT_EQ(Models(ProviderId::fixture).View(), saved);
}
TEST_F(ModelsFixture, ConcurrentRefreshesKeepSeparateConnectionCatalogs) {
  ModelServer provider;
  provider.QueueHTTP(R"({"data":[{"id":"a","display_name":"A"}]})");
  provider.QueueHTTP(R"({"data":[{"id":"b","display_name":"B"}]})");
  ASSERT_TRUE(
      Settings({{"agent.fixturePort", std::to_string(provider.Port())}})
          .Code()
          .empty());
  auto refresh = [&](const std::string& profile) {
    return Call(*host, H::RequestPayload::ModelsListRequest, [&](Builder& b) {
      return H::CreateModelsListRequest(b, ProviderId::fixture, true,
                                        b.CreateString(profile))
          .Union();
    });
  };
  auto a = std::async(std::launch::async, [&] { return refresh("first"); });
  auto b = std::async(std::launch::async, [&] { return refresh("second"); });
  ASSERT_TRUE(a.get().Code().empty());
  ASSERT_TRUE(b.get().Code().empty());
  const auto one =
      JsonString(Models(ProviderId::fixture, nullptr, "first").View(), "/0/id");
  const auto two = JsonString(
      Models(ProviderId::fixture, nullptr, "second").View(), "/0/id");
  EXPECT_EQ((std::set<std::string>{one, two}),
            (std::set<std::string>{"a", "b"}));
}

TEST_F(ModelsFixture, SameProviderConnectionsKeepTheirOwnCatalogs) {
  ModelServer provider;
  provider.QueueHTTP(
      R"({"data":[{"id":"shared","display_name":"First connection","max_input_tokens":1000000}]})");
  ASSERT_TRUE(Models(ProviderId::fixture, &provider, "first").Code().empty());
  provider.QueueHTTP(
      R"({"data":[{"id":"shared","display_name":"Second connection","max_input_tokens":128000}]})");
  ASSERT_TRUE(Models(ProviderId::fixture, &provider, "second").Code().empty());
  EXPECT_EQ(
      JsonString(Models(ProviderId::fixture, nullptr, "first").View(),
                 "/0/name"),
      "First connection");
  EXPECT_EQ(
      JsonString(Models(ProviderId::fixture, nullptr, "second").View(),
                 "/0/name"),
      "Second connection");
  EXPECT_EQ(Models(ProviderId::fixture).View(), "[]");
  host.reset();
  external.reset();
  human.reset();
  service.Stop();
  StartHost();
  EXPECT_EQ(
      JsonString(Models(ProviderId::fixture, nullptr, "first").View(),
                 "/0/name"),
      "First connection");
  EXPECT_EQ(
      JsonString(Models(ProviderId::fixture, nullptr, "second").View(),
                 "/0/name"),
      "Second connection");
}
}  // namespace
}  // namespace tsugumi::test
