#include "host/demo_references.hh"

#include <algorithm>
#include <utility>
#include <vector>

#include "host/agent_exclude.hh"
#include "host/demo_index.hh"
#include "host/failure.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::host {
namespace json = ::tsugumi::json;
DemoReferences::DemoReferences(std::filesystem::path root)
    : directory(std::move(root)) {}

auto DemoReferences::List(const AgentExclude* policy) -> std::string {
  if (directory.empty()) return "[]";
  std::vector<std::string> demos;
  for (const auto* language : {"ja", "en"}) {
    if (policy && policy->Contains(directory / language / "index.json"))
      continue;
    const auto index = demo_index::Read(directory / language / "index.json");
    if (!index) continue;
    for (const auto& demo : index->demos) {
      if (policy && policy->Contains(directory / language / demo->path))
        continue;
      // The demo_list tool's reply to the model.
      demos.push_back(json::Encode(json::Members{
          {"path", json::Quote(std::string(language) + "/" + demo->path)},
          {"name", json::Quote(demo->title)},
          {"description", json::Quote(demo->description)}}));
    }
  }
  return json::Encode(demos);
}
auto DemoReferences::ListFiles() -> std::string {
  if (directory.empty()) return "[]";
  std::vector<std::string> files;
  for (const auto& path : fs::list_beneath(directory, ".").files)
    files.push_back(json::Quote(path));
  return json::Encode(files);
}
auto DemoReferences::Read(const std::string& path, const AgentExclude* policy)
    -> std::string {
  if (directory.empty() || !fs::valid_relative_path(path))
    throw Failure(FailureCode::not_found, "Demo reference not found");
  if (policy) policy->Check(directory / path);
  // A folder reads as the list of the files beneath it.
  if (std::filesystem::is_directory(directory / path) &&
      fs::resolves_inside(directory,
                          std::filesystem::canonical(directory / path))) {
    std::vector<std::string> files;
    for (const auto& file : fs::list_beneath(directory / path, ".").files)
      if (!policy || !policy->Contains(directory / path / file))
        files.push_back(json::Quote(file));
    return json::Encode(files);
  }
  auto value = fs::read_beneath(directory, path);
  if (value.size() > (1u << 20))
    throw Failure(FailureCode::limit_exceeded, "Demo reference is too large");
  if (policy && (path == "ja/index.json" || path == "en/index.json")) {
    auto index = demo_index::Parse(path, value);
    std::erase_if(index.demos, [&](const auto& demo) {
      return policy->Contains(directory / path.substr(0, 2) / demo->path);
    });
    value = demo_index::Print(index);
  }
  return value;
}
auto DemoReferences::Project(const std::string& name,
                             const AgentExclude* policy) const
    -> std::filesystem::path {
  // Use the catalog's language-qualified paths, exactly as demo_list does.
  if (!fs::valid_relative_path(name))
    throw Failure(FailureCode::not_found, "Demo not found");
  for (const auto* language : {"ja", "en"}) {
    if (policy && policy->Contains(directory / language / "index.json"))
      continue;
    const auto index = demo_index::Read(directory / language / "index.json");
    if (!index) continue;
    for (const auto& demo : index->demos) {
      const auto path = std::string(language) + '/' + demo->path;
      if (name != path) continue;
      const auto folder = std::filesystem::canonical(directory / path);
      if (!fs::resolves_inside(directory, folder)) break;
      if (policy) policy->Check(folder);
      return folder;
    }
  }
  throw Failure(FailureCode::not_found, "Demo not found");
}
}  // namespace tsugumi::host
