#include <gtest/gtest.h>

#include <algorithm>
#include <set>

#include "agent/catalog.hh"
#include "agent/shared_catalog.hh"
#include "host/failure.hh"

namespace tsugumi::agent {
namespace {
auto Names(const std::vector<ToolSpec>& specs) -> std::vector<std::string> {
  std::vector<std::string> names;
  for (const auto& spec : specs) names.push_back(spec.name);
  return names;
}

auto CheckSchema(const std::string& raw) -> void {
  const auto schema = json::Object(raw);
  const auto properties = json::Object(json::Get(schema, "properties", "{}"));
  for (const auto& name : json::Array(json::Get(schema, "required", "[]")))
    EXPECT_TRUE(properties.contains(json::String(name)));
  for (const auto& [name, child] : properties) {
    SCOPED_TRACE(name);
    CheckSchema(child);
  }
  if (schema.contains("type")) {
    const std::set<std::string> types{"object", "array",   "string", "integer",
                                      "number", "boolean", "null"};
    EXPECT_TRUE(types.contains(json::Text(schema, "type")));
  }
  if (schema.contains("items")) CheckSchema(schema.at("items"));
  for (const auto* key : {"oneOf", "anyOf"}) {
    if (!schema.contains(key)) continue;
    const auto children = json::Array(schema.at(key));
    EXPECT_FALSE(children.empty());
    for (const auto& child : children) CheckSchema(child);
  }
}

TEST(ModelCatalog, LostRepliesOnlyRequireReconciliationForPossibleMutations) {
  for (const auto* name : {"project_file_read", "artifact_list",
                           "run_definition_paths", "card_dependencies"})
    EXPECT_TRUE(agent::IsReadOnlyProjectRequest(name));
  for (const auto* name : {"run", "run_cancel", "card_id", "unknown"})
    EXPECT_FALSE(agent::IsReadOnlyProjectRequest(name));
}

TEST(ModelCatalog, RolesExposeCapabilitiesWithoutWideningPermissions) {
  const Catalog catalog;
  const auto check = [&](ModelRole role, bool can_delegate) {
    const auto names = Names(catalog.ModelSpecs(role, can_delegate));
    const std::set<std::string> unique(names.begin(), names.end());
    for (const auto* name :
         {"project_inspect", "project_file_read", "run_record"})
      EXPECT_TRUE(unique.contains(name));
    EXPECT_EQ(unique.contains("tools"), role != ModelRole::Guide);
    if (role == ModelRole::Guide) {
      EXPECT_TRUE(unique.contains("guide_show"));
      for (const auto* name :
           {"project_save", "project_edit", "run", "delegate"})
        EXPECT_FALSE(unique.contains(name));
    } else {
      EXPECT_TRUE(unique.contains("project_edit"));
      // The whole-document save is a files action, not a core tool.
      EXPECT_FALSE(unique.contains("project_save"));
      EXPECT_EQ(catalog.FamilyTool("files", "save", role), "project_save");
      EXPECT_TRUE(unique.contains("run"));
      EXPECT_EQ(unique.contains("delegate"), can_delegate);
    }
  };
  check(ModelRole::Main, true);
  check(ModelRole::Helper, false);
  check(ModelRole::ScopedHelper, false);
  check(ModelRole::ScopedHelper, true);
  check(ModelRole::Guide, false);
}

TEST(ModelCatalog, EverySchemaIsStructuredAndEveryOperationIsReachableOnce) {
  const Catalog catalog;
  for (const auto& spec : catalog.AllSpecs()) CheckSchema(spec.input_schema);
  for (const auto role : {ModelRole::Main, ModelRole::Helper,
                          ModelRole::ScopedHelper, ModelRole::Guide}) {
    std::set<std::string> reachable;
    const auto direct = catalog.ModelSpecs(role);
    for (const auto& spec : direct) {
      CheckSchema(spec.input_schema);
      ASSERT_TRUE(reachable.insert(spec.name).second);
    }
    for (const auto* entry : *SharedCatalog().modelTools()->families()) {
      const auto family = entry->name()->str();
      for (const auto& spec : catalog.FamilySpecs(family, role)) {
        CheckSchema(spec.input_schema);
        const auto name = catalog.FamilyTool(family, spec.name, role);
        EXPECT_TRUE(catalog.Allows(name, role));
        EXPECT_TRUE(reachable.insert(name).second) << name;
      }
    }
    for (const auto& spec : catalog.AllSpecs())
      EXPECT_EQ(reachable.contains(spec.name), catalog.Allows(spec.name, role))
          << spec.name;
  }
  const auto validation = json::Object(json::Get(
      json::Object(catalog.Find("project_validate")->spec.input_schema),
      "properties"));
  EXPECT_FALSE(validation.contains("changes"));
  const auto save = json::Object(json::Get(
      json::Object(catalog.Find("project_save")->spec.input_schema),
      "properties"));
  EXPECT_FALSE(save.contains("from_commit"));
}

TEST(ModelCatalog, FamilyModesRespectRolesAndRejectUnknownArguments) {
  const Catalog catalog;
  EXPECT_EQ(catalog.FamilyTool("sdk", "dependencies", ModelRole::Main),
            "card_dependencies");
  EXPECT_FALSE(catalog.Find("card_dependencies")->mutating);
  EXPECT_EQ(catalog.FamilyTool("runs", "value", ModelRole::Main),
            "run_value_read");
  EXPECT_EQ(catalog.FamilyTool("canvas", "layout", ModelRole::Main),
            "project_layout");
  // What agents call most is a core tool, not a family action.
  const auto main = catalog.ModelSpecs(ModelRole::Main);
  for (const auto* name :
       {"project_shell", "run_invocations", "artifact_list", "artifact_read"})
    EXPECT_TRUE(std::ranges::any_of(
        main, [&](const ToolSpec& tool) { return tool.name == name; }))
        << name;
  // Run status, history, logs and files are core tools, also for the guide.
  const auto guide = catalog.ModelSpecs(ModelRole::Guide);
  for (const auto* name :
       {"run_status", "run_history", "log_range", "artifact_list",
        "artifact_read"})
    EXPECT_TRUE(std::ranges::any_of(
        guide, [&](const ToolSpec& tool) { return tool.name == name; }))
        << name;
  const auto helper = catalog.ModelSpecs(ModelRole::ScopedHelper);
  EXPECT_TRUE(std::ranges::any_of(helper, [](const ToolSpec& tool) {
    return tool.name == "evaluate_nix";
  }));
  EXPECT_THROW(catalog.FamilyTool("runs", "cancel", ModelRole::Guide),
               host::Failure);
  EXPECT_THROW(
      catalog.FamilyTool("versions", "checkout", ModelRole::ScopedHelper),
      host::Failure);
  EXPECT_TRUE(catalog.FamilySpecs("maintenance", ModelRole::Guide).empty());
  EXPECT_TRUE(catalog.FamilySpecs("versions", ModelRole::ScopedHelper).empty());
  EXPECT_THROW(catalog.FamilySpecs("unknown", ModelRole::Main), host::Failure);
  EXPECT_THROW(catalog.FamilyTool("files", "unknown", ModelRole::Main),
               host::Failure);
  EXPECT_THROW(catalog.Request("run_status", R"({"extra":1})", 1),
               host::Failure);
}

TEST(ModelCatalog, UnknownFamilyActionIsAnInvalidRequestListingItsActions) {
  const Catalog catalog;
  try {
    catalog.FamilyTool("files", "unknown", ModelRole::Main);
    FAIL() << "an unknown action resolved";
  } catch (const host::Failure& failure) {
    EXPECT_EQ(failure.code, host::FailureCode::invalid_request);
    const std::string text = failure.what();
    EXPECT_TRUE(text.contains("files")) << text;
    EXPECT_TRUE(text.contains("unknown")) << text;
    for (const auto& spec : catalog.FamilySpecs("files", ModelRole::Main))
      EXPECT_TRUE(text.contains(spec.name)) << spec.name << ": " << text;
  }
  try {
    catalog.FamilyTool("nothing", "stat", ModelRole::Main);
    FAIL() << "an unknown family resolved";
  } catch (const host::Failure& failure) {
    EXPECT_EQ(failure.code, host::FailureCode::invalid_request);
  }
  try {
    catalog.FamilyTool("runs", "cancel", ModelRole::Guide);
    FAIL() << "a refused action resolved";
  } catch (const host::Failure& failure) {
    EXPECT_EQ(failure.code, host::FailureCode::permission_denied);
  }
}
}  // namespace
}  // namespace tsugumi::agent
