#include <gtest/gtest.h>

#include <algorithm>
#include <set>

#include "../agent_fixture_server.hh"
#include "host/skills.hh"

namespace tsugumi::test {
TEST(HostSkillRead,
     UnindexedFilesAreBoundedAndSymlinksStayWithinTheGrantedRoot) {
  TemporaryDirectory directory;
  const auto root = directory.path / "project";
  Write(root / "custom/skill.md", "skill outside the project document index");
  EXPECT_EQ(host::ReadSkill(root, root / "custom/skill.md"),
            "skill outside the project document index");
  std::filesystem::create_symlink(root / "custom/skill.md", root / "alias.md");
  EXPECT_EQ(host::ReadSkill(root, root / "alias.md"),
            "skill outside the project document index");
  Write(directory.path / "private.md", "outside the grant");
  std::filesystem::create_symlink(directory.path / "private.md",
                                  root / "escape.md");
  EXPECT_THROW(host::ReadSkill(root, root / "escape.md"), std::runtime_error);
  Write(root / "boundary.md", std::string(512 * 1024 - 1, 'x'));
  EXPECT_EQ(host::ReadSkill(root, root / "boundary.md").size(), 512 * 1024 - 1);
  Write(root / "boundary.md", std::string(512 * 1024, 'x'));
  EXPECT_THROW(host::ReadSkill(root, root / "boundary.md"), std::runtime_error);
}
TEST(HostSkillScope, OnlyExplicitValidScopesAreReported) {
  EXPECT_EQ(host::SkillScope("---\nscope: [read, run]\n---\nbody"),
            (std::vector<std::string>{"read", "run"}));
  EXPECT_FALSE(host::SkillScope("# No declaration\nscope: [read, run]"));
  for (const auto* declaration :
       {"scope: all", "scope: [shell]", "scope: [read, read]",
        "scope: [read]\nscope: [run]"})
    EXPECT_THROW(
        host::SkillScope(std::string("---\n") + declaration + "\n---\n"),
        std::runtime_error);
  EXPECT_EQ(host::SkillScope("---\nscope: [read]\n---\nscope: [write, run]"),
            std::vector<std::string>{"read"});
}
TEST(HostSkillScope, CatalogExposesDeclarationsButNeverSkillBodies) {
  TemporaryDirectory directory;
  Write(directory.path / "skills/custom.md",
        "---\nname: custom\nscope: [read, run]\n---\nSENTINEL");
  Write(directory.path / "skills/invalid.md", "---\nscope: [shell]\n---\n");
  const auto list = host::ListSkills(directory.path, {});
  const auto named = [&](const std::string& name) -> const auto& {
    const auto found = std::ranges::find_if(
        list.skills, [&](const auto& skill) { return skill->name == name; });
    if (found == list.skills.end())
      throw std::runtime_error("Missing fixture Skill: " + name);
    return **found;
  };
  EXPECT_EQ(named("review").scope, std::vector<std::string>{"read"});
  // Built-in Skills carry their own front-matter description, not their name.
  for (const auto* builtin : {"review", "rerun-compare"}) {
    EXPECT_NE(named(builtin).description, builtin);
    EXPECT_FALSE(named(builtin).description.empty());
  }
  for (const auto* name :
       {"run-trial", "manage-research-data", "continue-trials",
        "design-comparison", "trace-evidence", "visualize-results",
        "build-html-view", "build-wasm-view", "organize-canvas", "group-cards",
        "attach-note", "make-subgraph"}) {
    SCOPED_TRACE(name);
    const auto& skill = named(name);
    EXPECT_EQ(skill.path, std::string("builtin:") + name);
    EXPECT_EQ(skill.status, Tsugumi::Host::SkillStatus::ready);
    EXPECT_FALSE(skill.scoped);
    EXPECT_FALSE(skill.description.empty());
    EXPECT_TRUE(host::BundledSkill(skill.path)
                    .contains(std::string("\nname: ") + name + "\n"));
  }
  EXPECT_TRUE(named("custom").scoped);
  const auto& scope = named("custom").scope;
  EXPECT_EQ((std::set<std::string>{scope.begin(), scope.end()}),
            (std::set<std::string>{"read", "run"}));
  EXPECT_EQ(named("invalid").status, Tsugumi::Host::SkillStatus::invalid_scope);
}
TEST(HostSkills,
     BuiltinOverridesFollowProjectThenRegisteredFoldersThenBuiltin) {
  TemporaryDirectory directory;
  const auto project = directory.path / "project";
  const auto personal = directory.path / "personal";
  Write(project / "skills/helpers.md", "PROJECT_POLICY");
  Write(personal / "helpers.md", "PERSONAL_POLICY");
  const auto find = [](const auto& list, const std::string& name) {
    std::vector<std::string> paths;
    for (const auto& skill : list.skills)
      if (skill->name == name) paths.push_back(skill->path);
    return paths;
  };
  const auto trusted = host::ListSkills(project, {personal.string()}, true);
  EXPECT_EQ(
      find(trusted, "helpers"),
      (std::vector<std::string>{(project / "skills/helpers.md").string()}));
  const auto untrusted = host::ListSkills(project, {personal.string()}, false);
  EXPECT_EQ(find(untrusted, "helpers"),
            (std::vector<std::string>{(project / "skills/helpers.md").string(),
                                      (personal / "helpers.md").string()}));
  const auto builtin = host::ListSkills({}, {});
  EXPECT_EQ(find(builtin, "helpers"),
            (std::vector<std::string>{"builtin:helpers"}));
}
}  // namespace tsugumi::test
