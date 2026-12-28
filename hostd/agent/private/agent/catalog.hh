#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "agent/provider.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::agent {

struct ToolCall;

// Internal project RPC encoding is independent of the model/plugin allow list.
// Callers exposing tools must authorize through Catalog before reaching this.
auto EncodeProjectRequest(std::string_view name, std::string_view arguments,
                          uint64_t id) -> std::string;

// Reads whose lost reply cannot leave a project operation to reconcile.
auto IsReadOnlyProjectRequest(std::string_view name) -> bool;

struct CatalogTool {
  ToolSpec spec;
  std::string request_name;
  bool host = false;
  bool mutating = false;
  bool has_origin = false;
  bool takes_card_path = false;
};

enum class ModelRole { Main, Helper, ScopedHelper, Guide };

class Catalog {
 public:
  Catalog();
  auto tools() const -> const std::vector<CatalogTool>& { return tools_; }
  auto Find(std::string_view name) const -> const CatalogTool*;
  auto AllSpecs() const -> std::vector<ToolSpec>;
  auto ModelSpecs(ModelRole role = ModelRole::Main,
                  bool can_delegate = true) const -> std::vector<ToolSpec>;
  auto FamilySpecs(std::string_view family, ModelRole role) const
      -> std::vector<ToolSpec>;
  auto FamilyTool(std::string_view family, std::string_view action,
                  ModelRole role) const -> std::string;
  auto ResolveCall(const ToolCall& call, ModelRole role) const -> ToolCall;
  auto Allows(std::string_view name, ModelRole role) const -> bool;
  // Whether a model in this role is offered the tool by name.
  auto Offered(std::string_view name, ModelRole role) const -> bool;
  auto Request(std::string_view name, std::string_view arguments,
               uint64_t id) const -> std::string;
  static auto Reply(std::string_view bytes) -> std::string;
  auto HostRequest(std::string_view name, std::string_view arguments,
                   uint64_t id) const -> std::string;
  auto HostReply(std::string_view bytes) const -> std::string;

 private:
  std::vector<CatalogTool> tools_;
};

}  // namespace tsugumi::agent
