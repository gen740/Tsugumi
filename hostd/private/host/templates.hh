#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <stop_token>
#include <string>
#include <vector>

#include "tsugumi/protocol/host_generated.h"

namespace tsugumi::host {
// Bound the payload so it and the save metadata fit the core RPC frame.
inline constexpr size_t kTemplateBytes = 4 << 20;
inline constexpr size_t kTemplateEntries = 4096;
using TemplateFiles = std::map<std::string, std::string>;
using TemplatePathCheck = std::function<void(const std::string&)>;

struct DocumentTemplate {
  TemplateFiles files;
  std::vector<std::string> cards;
};

// The README.md a new Card gets: its id as the title, an empty description.
inline auto CardReadme(const std::string& id) -> std::string {
  return "---\ntitle: " + id + "\ndescription:\n---\n";
}
auto BuiltinCard(Tsugumi::Host::BuiltinCard kind, const std::string& id)
    -> TemplateFiles;
auto TemplateName(const std::string& name) -> bool;
auto CheckTemplate(TemplateFiles files) -> DocumentTemplate;
auto ReadTemplateSource(const Tsugumi::Host::TemplateAddT& request,
                        std::stop_token stop,
                        const TemplatePathCheck& check = {})
    -> DocumentTemplate;
auto ReadHostTemplate(const std::filesystem::path& store,
                      const std::string& name, const TemplatePathCheck& check)
    -> DocumentTemplate;
auto HostTemplateNames(const std::filesystem::path& store,
                       const TemplatePathCheck& check = {})
    -> std::vector<std::string>;
struct SaveBase;
class AgentExclude;
auto ListTemplates(const std::filesystem::path& store, const SaveBase& base,
                   const AgentExclude* excluded = nullptr)
    -> Tsugumi::Host::TemplateListT;
auto AddHostTemplate(const std::filesystem::path& store,
                     const std::string& name, const DocumentTemplate& contents)
    -> void;
}  // namespace tsugumi::host
