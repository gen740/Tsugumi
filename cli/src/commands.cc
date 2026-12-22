#include "commands.hh"

#include <algorithm>
#include <iostream>
#include <iterator>

#include "agent_tools.hh"
#include "rpc.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::cli {
namespace f = std::filesystem;
namespace {

auto ProjectFolder(std::string given) -> std::string {
  if (!given.empty()) return f::absolute(given).lexically_normal().string();
  for (auto dir = f::current_path(); !dir.empty(); dir = dir.parent_path()) {
    if (f::exists(dir / "tsugumi.json")) return dir.string();
    if (dir == dir.parent_path()) break;
  }
  throw std::runtime_error("not in a Tsugumi project: give --project <folder>");
}

}  // namespace

auto RunTool(const f::path& executable, const std::vector<std::string>& args)
    -> int try {
  const bool list =
      args.size() == 1 ||
      (args.size() == 2 && (args[1] == "--help" || args[1] == "-h"));
  const bool project =
      args.size() == 5 && args[3] == "--project" && !args[4].empty();
  if (!list && args.size() != 3 && !project) {
    std::cerr << "Usage: tsugumi tool <name> <json|-> [--project <folder>]\n";
    return 64;
  }

  AgentTools tools(LaunchFromEnvironment(executable, "tsugumi tool"));
  const auto catalog = tools.Catalog();
  if (list) {
    std::cout << "tsugumi tool <name> <json|-> [--project <folder>]\n"
                 "Use - for JSON on stdin, or --help for the tool's input "
                 "schema.\n\n";
    for (const auto& tool : catalog)
      std::cout << "  " << tool.name << " - " << tool.description << '\n';
    return 0;
  }

  const auto& name = args[1];
  const auto tool = std::ranges::find(catalog, name, &ToolInfo::name);
  if (tool == catalog.end())
    throw std::runtime_error("Unknown tool " + name +
                             " (see tsugumi tool --help)");
  if (!project && (args[2] == "--help" || args[2] == "-h")) {
    std::cout << tool->input_schema << '\n';
    return 0;
  }
  if (project && name.starts_with("agent_"))
    throw std::runtime_error(name + " does not take --project");

  const auto input =
      args[2] == "-" ? std::string(std::istreambuf_iterator<char>(std::cin), {})
                     : args[2];
  json::Object(input);
  if (!name.starts_with("agent_"))
    tools.Show(ProjectFolder(project ? args[4] : ""), false,
               AgentTools::Display::Hold);
  const auto result = tools.Call(name, input);
  std::cout << result.text << '\n';
  if (!result.images.empty())
    std::cerr << result.images.size() << " image(s) not shown\n";
  return result.error ? 1 : 0;
} catch (const RpcFailure& error) {
  std::cout << FailureContent(FailureName(error.code), error.what()).text << '\n';
  return 1;
}

}  // namespace tsugumi::cli
