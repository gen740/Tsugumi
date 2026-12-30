// Skill discovery and selection use only the public Host/Agent contracts.
#include <sys/stat.h>

#include <set>
#include <sstream>

#include "project_fixture.hh"
#include "settings_values.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/sqlite.hh"

namespace tsugumi::test {
namespace {
class SkillsFixture : public AgentProjectFixture {
 protected:
  auto Roots(const std::vector<std::string>& folders) -> Reply {
    const auto before =
        Call(*host, H::RequestPayload::SettingsGetRequest, [](Builder& b) {
          return H::CreateSettingsGetRequest(b, b.CreateString("desktop"))
              .Union();
        });
    std::string encoded = "[";
    for (const auto& folder : folders) {
      if (encoded.size() > 1) encoded += ',';
      encoded += Quote(folder);
    }
    encoded += ']';
    return Call(
        *host, H::RequestPayload::SettingsUpdateRequest, [&](Builder& b) {
          const auto item =
              H::CreateSetting(b, b.CreateString("agent.trustedFolders"),
                               b.CreateVector(SettingBytes(encoded)));
          return H::CreateSettingsUpdateRequest(
                     b, b.CreateString("desktop"),
                     b.CreateString(before.HostValue()
                                        ->value_as_Settings()
                                        ->revision()
                                        ->str()),
                     b.CreateVector(std::vector{item}))
              .Union();
        });
  }
  auto Trust(const std::filesystem::path& path, bool web = false,
             H::ProjectTrustDecision decision =
                 H::ProjectTrustDecision::Unknown) -> H::ProjectTrustDecision {
    auto connection = web ? ConnectHost() : nullptr;
    const auto reply =
        Call(connection ? *connection : *host,
             H::RequestPayload::ProjectTrustRequest, [&](Builder& b) {
               return H::CreateProjectTrustRequest(
                          b, b.CreateString(path.string()), decision)
                   .Union();
             });
    if (!reply.Code().empty()) throw std::runtime_error(reply.Code());
    return reply.HostValue()->value_as_ProjectTrust()->decision();
  }
  auto Named(const auto* list, std::string_view name) {
    for (const auto* skill : *list)
      if (skill->name()->string_view() == name) return skill;
    throw std::runtime_error("Missing fixture Skill: " + std::string(name));
  }
  auto FileSkills(const H::SkillsList* result) {
    std::vector<const H::Skill*> files;
    for (const auto* skill : *result->skills())
      if (!skill->path()->string_view().starts_with("builtin:"))
        files.push_back(skill);
    return files;
  }
  auto List(const std::vector<std::string>& folders = {}, bool project = true,
            bool websocket = false)
      -> Reply {
    auto connection = websocket ? ConnectHost() : nullptr;
    return Call(
        connection ? *connection : *host, H::RequestPayload::SkillsListRequest,
        [&](Builder& b) {
          std::vector<flatbuffers::Offset<flatbuffers::String>> sources;
          for (const auto& folder : folders)
            sources.push_back(b.CreateString(folder));
          return H::CreateSkillsListRequest(
                     b,
                     project
                         ? b.CreateString((directory.path / "project").string())
                         : 0,
                     b.CreateVector(sources))
              .Union();
        });
  }
};
TEST_F(SkillsFixture,
       TrustedFoldersResolveLinksAndUsePathComponentsOnBothTransports) {
  const auto root = directory.path / "trusted";
  const auto nested = root / "nested/deep/project";
  const auto outside = directory.path / "trusted-sibling/project";
  Write(root / "tsugumi.json", "{}");
  Write(nested / "tsugumi.json", "{}");
  Write(outside / "tsugumi.json", "{}");
  std::filesystem::create_directory_symlink(
      root, directory.path / "registration-link");
  std::filesystem::create_directory_symlink(outside, root / "escape");
  std::filesystem::create_directory_symlink(nested, directory.path / "entry");
  ASSERT_TRUE(
      Roots({(directory.path / "registration-link").string(), root.string()})
          .Code()
          .empty());
  const auto settings =
      Call(*host, H::RequestPayload::SettingsGetRequest, [](Builder& b) {
        return H::CreateSettingsGetRequest(b, b.CreateString("desktop"))
            .Union();
      });
  for (const auto* item : *settings.HostValue()->value_as_Settings()->values())
    if (item->key()->str() == "agent.trustedFolders")
      EXPECT_EQ(SettingText({item->value()->data(), item->value()->size()}),
                "[" + Quote(std::filesystem::canonical(root).string()) + "]");
  for (const auto web : {false, true}) {
    EXPECT_EQ(Trust(root, web), H::ProjectTrustDecision::Trusted);
    EXPECT_EQ(Trust(nested, web), H::ProjectTrustDecision::Trusted);
    EXPECT_EQ(Trust(directory.path / "entry", web),
              H::ProjectTrustDecision::Trusted);
    EXPECT_EQ(Trust(outside, web), H::ProjectTrustDecision::Unknown);
    EXPECT_EQ(Trust(root / "escape", web), H::ProjectTrustDecision::Unknown);
  }
  host.reset();
  human.reset();
  external.reset();
  service.Stop();
  StartHost();
  EXPECT_EQ(Trust(nested), H::ProjectTrustDecision::Trusted);
  const auto individual = root / "individual";
  Write(individual / "tsugumi.json", "{}");
  EXPECT_EQ(Trust(individual, false, H::ProjectTrustDecision::Trusted),
            H::ProjectTrustDecision::Trusted);
  ASSERT_TRUE(Roots({}).Code().empty());
  for (const auto web : {false, true}) {
    EXPECT_EQ(Trust(nested, web), H::ProjectTrustDecision::Unknown);
    EXPECT_EQ(Trust(individual, web), H::ProjectTrustDecision::Trusted);
  }
}

TEST_F(SkillsFixture, ReplacingARegisteredRootWithALinkDoesNotTrustItsTarget) {
  const auto root = directory.path / "trusted";
  const auto outside = directory.path / "outside";
  Write(root / "project/tsugumi.json", "{}");
  Write(outside / "project/tsugumi.json", "{}");
  ASSERT_TRUE(Roots({root.string()}).Code().empty());
  std::filesystem::rename(root, directory.path / "moved");
  std::filesystem::create_directory_symlink(outside, root);
  EXPECT_EQ(Trust(root / "project"), H::ProjectTrustDecision::Unknown);
}

TEST_F(SkillsFixture, ReplacingARegisteredDirectoryRequiresNewTrust) {
  const auto root = directory.path / "trusted";
  Write(root / "project/tsugumi.json", "{}");
  ASSERT_TRUE(Roots({root.string()}).Code().empty());
  std::filesystem::rename(root, directory.path / "saved");
  Write(root / "project/tsugumi.json", "{}");
  EXPECT_EQ(Trust(root / "project"), H::ProjectTrustDecision::Unknown);
  ASSERT_TRUE(Roots({}).Code().empty());
  ASSERT_TRUE(Roots({root.string()}).Code().empty());
  EXPECT_EQ(Trust(root / "project"), H::ProjectTrustDecision::Trusted);
}

TEST_F(SkillsFixture, TrustIsUnknownUntilAnsweredAndPersistsAcrossHostRestart) {
  Write(directory.path / "project/tsugumi.json", "{}");
  auto trust = [&](H::ProjectTrustDecision decision =
                       H::ProjectTrustDecision::Unknown) {
    return Call(*host, H::RequestPayload::ProjectTrustRequest, [&](Builder& b) {
      return H::CreateProjectTrustRequest(
                 b, b.CreateString((directory.path / "project").string()),
                 decision)
          .Union();
    });
  };
  EXPECT_EQ(trust().HostValue()->value_as_ProjectTrust()->decision(),
            H::ProjectTrustDecision::Unknown);
  EXPECT_EQ(trust(H::ProjectTrustDecision::Untrusted)
                .HostValue()
                ->value_as_ProjectTrust()
                ->decision(),
            H::ProjectTrustDecision::Untrusted);
  host.reset();
  human.reset();
  external.reset();
  service.Stop();
  StartHost();
  EXPECT_EQ(trust().HostValue()->value_as_ProjectTrust()->decision(),
            H::ProjectTrustDecision::Untrusted);
  EXPECT_EQ(trust().HostValue()->value_as_ProjectTrust()->decision(),
            H::ProjectTrustDecision::Untrusted);
  EXPECT_EQ(trust(H::ProjectTrustDecision::Trusted)
                .HostValue()
                ->value_as_ProjectTrust()
                ->decision(),
            H::ProjectTrustDecision::Trusted);
}

TEST_F(SkillsFixture, TrustFollowsTheFolderIdentityAndSurvivesOrdinarySaves) {
  const auto path = directory.path / "project";
  Write(path / "tsugumi.json", "{}");
  const auto trust = [&](H::ProjectTrustDecision decision =
                             H::ProjectTrustDecision::Unknown) {
    const auto reply =
        Call(*host, H::RequestPayload::ProjectTrustRequest, [&](Builder& b) {
          return H::CreateProjectTrustRequest(b, b.CreateString(path.string()),
                                              decision)
              .Union();
        });
    if (!reply.Code().empty()) throw std::runtime_error(reply.Code());
    return reply.HostValue()->value_as_ProjectTrust()->decision();
  };
  const auto trusted = H::ProjectTrustDecision::Trusted;
  const auto unknown = H::ProjectTrustDecision::Unknown;
  EXPECT_EQ(trust(trusted), trusted);
  Write(path / "tsugumi.json", R"({"name":"ordinary save"})");
  EXPECT_EQ(trust(), trusted);
  Write(path / "saved.json", R"({"name":"atomic save"})");
  std::filesystem::rename(path / "saved.json", path / "tsugumi.json");
  Write(path / "skills/helpers.md", "updated skill");
  EXPECT_EQ(trust(), trusted);
  const auto moved = directory.path / "moved";
  std::filesystem::rename(path, moved);
  std::filesystem::copy(moved, path, std::filesystem::copy_options::recursive);
  EXPECT_EQ(trust(), unknown);
  EXPECT_EQ(trust(), unknown);
  EXPECT_EQ(trust(trusted), trusted);
  std::filesystem::rename(path, directory.path / "copy");
  Write(path / "tsugumi.json", R"({"name":"another checkout"})");
  EXPECT_EQ(trust(), unknown);
  EXPECT_EQ(trust(H::ProjectTrustDecision::Untrusted),
            H::ProjectTrustDecision::Untrusted);
  std::filesystem::rename(path, directory.path / "checkout");
  std::filesystem::rename(moved, path);
  EXPECT_EQ(trust(), unknown);
}



TEST_F(SkillsFixture, NoProjectStillHasDemoAndMissingFoldersHaveStatus) {
  const auto empty = List({}, false);
  ASSERT_TRUE(empty.Code().empty());
  EXPECT_NE(Named(empty.HostValue()->value_as_SkillsList()->skills(), "demo"),
            nullptr);
  EXPECT_EQ(ListSize(empty.HostValue()->value_as_SkillsList()->folders()), 0u);
  const auto missing =
      List({(directory.path / "missing").string()}, false, true);
  const auto* result = missing.HostValue()->value_as_SkillsList();
  ASSERT_EQ(ListSize(result->folders()), 1u);
  EXPECT_EQ(result->folders()->Get(0)->status(), H::SkillStatus::unreadable);
}
TEST_F(SkillsFixture, FrontMatterAndFallbackNamesAreAssociatedWithTheirFiles) {
  const auto root = directory.path / "project/skills";
  Write(root / "a.md",
        "---\nname: Card review!\ndescription: Review "
        "outputs\n---\nBODY_SENTINEL");
  Write(root / "B/SKILL.md", "# Explain runs #\nRead outputs");
  Write(root / "c.MD", "---\nname: unfinished\n# No closing delimiter");
  Write(root / "notes.txt", "ignored");
  const auto reply = List();
  const auto* list = reply.HostValue()->value_as_SkillsList()->skills();
  EXPECT_EQ(Named(list, "demo")->path()->str(), "builtin:demo");
  std::set<std::string> custom;
  for (const auto* skill : *list)
    if (skill->path()->str().starts_with(root.string()))
      custom.insert(skill->name()->str());
  EXPECT_EQ(custom, (std::set<std::string>{"B", "Card-review-", "c"}));
  EXPECT_EQ(Named(list, "B")->path()->str(), (root / "B/SKILL.md").string());
  EXPECT_EQ(Named(list, "B")->description()->str(), "Explain runs");
  EXPECT_EQ(Named(list, "Card-review-")->path()->str(),
            (root / "a.md").string());
  EXPECT_EQ(Named(list, "Card-review-")->description()->str(),
            "Review outputs");
  EXPECT_EQ(Named(list, "c")->path()->str(), (root / "c.MD").string());
  EXPECT_EQ(Named(list, "c")->status(), H::SkillStatus::invalid_scope);
  EXPECT_FALSE(std::string(reply.bytes.begin(), reply.bytes.end())
                   .contains("BODY_SENTINEL"));
}
TEST_F(SkillsFixture, SwiftUnicodeNamesWhitespaceAndCRLFBehavior) {
  const auto root = directory.path / "project/skills";
  Write(
      root / "a.md",
      "---\nname: \u00a0e\u0301-Ⅳ-¼-👨‍👩‍👦\u200b\ndescription: "
      "\u00a0Review\u200b\n---\nbody");
  Write(root / "b.md", "---\r\nname: ignored\r\n---\r\nbody");
  Write(root / "c.md",
        "---\nname: bad" + std::string("\xff", 1) + "name\n---\nbody");
  const auto reply = List();
  const auto* skills = reply.HostValue()->value_as_SkillsList()->skills();
  EXPECT_EQ(Named(skills, "é-Ⅳ-¼--")->name()->str(), "é-Ⅳ-¼--");
  EXPECT_EQ(Named(skills, "é-Ⅳ-¼--")->description()->str(), "Review");
  EXPECT_EQ(Named(skills, "b")->name()->str(), "b");
  EXPECT_EQ(Named(skills, "b")->description()->str(),
            "---\r\nname: ignored\r\n---\r\nbody");
  EXPECT_EQ(Named(skills, "bad-name")->name()->str(), "bad-name");
}

TEST_F(SkillsFixture, StrictSizeBoundaryAndUnreadableFilesAndFolders) {
  const auto root = directory.path / "project/skills";
  Write(root / "below.md", std::string(512 * 1024 - 1, 'x'));
  Write(root / "exact.md", std::string(512 * 1024, 'x'));
  Write(root / "over.md", std::string(512 * 1024 + 1, 'x'));
  Write(root / "unreadable.md", "private");
  const auto folder = directory.path / "locked";
  Write(folder / "skill.md", "private");
  ASSERT_EQ(::chmod((root / "unreadable.md").c_str(), 0000), 0);
  ASSERT_EQ(::chmod(folder.c_str(), 0000), 0);
  const auto reply = List({folder.string()});
  ::chmod((root / "unreadable.md").c_str(), 0600);
  ::chmod(folder.c_str(), 0700);
  ASSERT_TRUE(reply.Code().empty());
  const auto* result = reply.HostValue()->value_as_SkillsList();
  const auto files = FileSkills(result);
  ASSERT_GE(files.size(), 3u);
  EXPECT_EQ(files[0]->status(), H::SkillStatus::ready);
  EXPECT_EQ(files[1]->status(), H::SkillStatus::too_large);
  EXPECT_EQ(files[2]->status(), H::SkillStatus::too_large);
  // Root can read the mode-0000 file and traverse the locked folder.
  if (::geteuid() != 0) {
    ASSERT_EQ(files.size(), 4u);
    EXPECT_EQ(files[3]->status(), H::SkillStatus::unreadable);
    EXPECT_EQ(result->folders()->Get(1)->status(), H::SkillStatus::unreadable);
  }
}
TEST_F(SkillsFixture,
       CollisionsRemainInSourceOrderAndDirectorySymlinksAreNotFollowed) {
  const auto root = directory.path / "project/skills";
  const auto first = directory.path / "first";
  const auto second = directory.path / "second";
  for (const auto& dir : {root, first, second})
    Write(dir / "same.md", "---\nname: same\n---\nbody");
  Write(first / "real/SKILL.md", "# linked");
  std::filesystem::create_directory_symlink(first / "real",
                                            first / "directory-link");
  std::filesystem::create_symlink(first / "same.md", first / "file-link.md");
  const auto reply = List({first.string(), second.string()});
  ASSERT_TRUE(reply.Code().empty());
  const auto files = FileSkills(reply.HostValue()->value_as_SkillsList());
  ASSERT_EQ(files.size(), 5u);
  EXPECT_EQ(files[0]->source_folder()->str(), root.string());
  EXPECT_EQ(files[1]->path()->str(), (first / "file-link.md").string());
  EXPECT_EQ(files[2]->name()->str(), "real");
  EXPECT_EQ(files[3]->name()->str(), "same");
  EXPECT_EQ(files[4]->source_folder()->str(), second.string());
}


}  // namespace
}  // namespace tsugumi::test
