#include "tsugumi/util/sqlite.hh"
#include "fixture.hh"

namespace tsugumi::test {
namespace {
inline auto SettingsGet(client::Connection& host,
                        const std::string& profile = "desktop") -> Reply {
  return Call(host, H::RequestPayload::SettingsGetRequest, [&](Builder& b) {
    return H::CreateSettingsGetRequest(b, b.CreateString(profile)).Union();
  });
}
inline auto SettingsPatch(client::Connection& host, const std::string& profile,
                          const std::map<std::string, std::string>& change)
    -> Reply {
  const auto before = SettingsGet(host, profile);
  const auto revision =
      before.HostValue()->value_as_Settings()->revision()->str();
  return Call(host, H::RequestPayload::SettingsUpdateRequest, [&](Builder& b) {
    std::vector<flatbuffers::Offset<H::Setting>> changes;
    for (const auto& [k, v] : change)
      changes.push_back(H::CreateSetting(b, b.CreateString(k),
                                         b.CreateVector(SettingBytes(v))));
    return H::CreateSettingsUpdateRequest(b, b.CreateString(profile),
                                          b.CreateString(revision),
                                          b.CreateVector(changes))
        .Union();
  });
}

TEST_F(AgentFixture, RetiredPermissionSettingCannotBeReadOrWritten) {
  constexpr auto key = "agent.permissions.allowed";
  {
    sql::Db db((directory.path / "state/host.sqlite").string());
    const auto bytes = SettingBytes(R"(["network"])");
    db.prepare(
          "INSERT INTO setting_values VALUES('', 'agent.permissions.allowed', "
          "?)")
        .bind_blob(1,
                   {reinterpret_cast<const char*>(bytes.data()), bytes.size()})
        .run();
  }
  const auto expect_absent = [&] {
    const auto reply = SettingsGet(*host);
    ASSERT_TRUE(reply.Code().empty());
    const auto* settings = reply.HostValue()->value_as_Settings();
    for (const auto* entry : *settings->values())
      EXPECT_NE(entry->key()->str(), key);
  };
  expect_absent();
  EXPECT_EQ(SettingsPatch(*host, "desktop", {{key, "[]"}}).Code(),
            "invalid_request");
  expect_absent();
}

TEST_F(AgentFixture,
       ConcurrentSettingsUpdatesRejectStaleRevisionsWithoutLosingFields) {
  const auto before = SettingsGet(*host);
  const auto revision =
      before.HostValue()->value_as_Settings()->revision()->str();
  auto websocket = ConnectHost();
  auto update = [&](client::Connection& c, const std::string& key,
                    const std::string& value) {
    return Call(c, H::RequestPayload::SettingsUpdateRequest, [&](Builder& b) {
      const auto entry = H::CreateSetting(b, b.CreateString(key),
                                          b.CreateVector(SettingBytes(value)));
      return H::CreateSettingsUpdateRequest(
                 b,
                 b.CreateString(key == "agent.animateWork" ? "desktop" : "web:test"),
                 b.CreateString(revision), b.CreateVector(std::vector{entry}))
          .Union();
    });
  };
  auto first = std::async(std::launch::async, [&] {
    return update(*host, "agent.animateWork", "false");
  });
  auto second = std::async(std::launch::async, [&] {
    return update(*websocket, "app.language", Quote("en"));
  });
  const auto a = first.get(), b = second.get();
  EXPECT_TRUE((a.Code().empty() && b.Code() == "conflict") ||
              (b.Code().empty() && a.Code() == "conflict"));
  ASSERT_TRUE(
      SettingsPatch(*host, "desktop",
                    {{a.Code().empty() ? "app.language" : "agent.animateWork",
                      a.Code().empty() ? Quote("en") : "false"}})
          .Code()
          .empty());
  const auto after = SettingsGet(*host);
  EXPECT_NE(after.HostValue()->value_as_Settings()->revision()->str(),
            revision);
  for (const auto* entry : *after.HostValue()->value_as_Settings()->values()) {
    const auto value = SettingText({entry->value()->data(), entry->value()->size()});
    if (entry->key()->str() == "app.language") EXPECT_EQ(value, Quote("en"));
    if (entry->key()->str() == "agent.animateWork") EXPECT_EQ(value, "false");
  }
}
TEST_F(AgentFixture, MixedSettingsPatchSharesHostValuesAndIsolatesSkillFolders) {
  constexpr auto folders = R"([{"path":"/skills","enabled":true}])";
  const auto initial = SettingsGet(*host);
  const auto patch = SettingsPatch(
      *host, "web:test", {{"agent.skillFolders", folders},
                           {"agent.animateWork", "false"}});
  ASSERT_TRUE(patch.Code().empty());
  const auto before =
      initial.HostValue()->value_as_Settings()->revision()->str();
  const auto desktop = SettingsGet(*host);
  const auto web = SettingsGet(*host, "web:test");
  const auto value = [](const Reply& reply, const std::string& key) {
    for (const auto* entry : *reply.HostValue()->value_as_Settings()->values())
      if (entry->key()->str() == key)
        return SettingText({entry->value()->data(), entry->value()->size()});
    return std::string{};
  };
  const auto updated =
      patch.HostValue()->value_as_Settings()->revision()->str();
  EXPECT_NE(updated, before);
  EXPECT_EQ(desktop.HostValue()->value_as_Settings()->revision()->str(),
            updated);
  EXPECT_EQ(web.HostValue()->value_as_Settings()->revision()->str(), updated);
  EXPECT_EQ(value(desktop, "agent.animateWork"), "false");
  EXPECT_EQ(value(desktop, "agent.skillFolders"), "[]");
  EXPECT_EQ(value(web, "agent.skillFolders"), folders);
}

}  // namespace
}  // namespace tsugumi::test
