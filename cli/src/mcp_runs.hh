#pragma once

#include <functional>
#include <stdexcept>
#include <stop_token>
#include <string>

#include "agent_tools.hh"
#include "mcp.hh"

namespace tsugumi::cli {

struct McpError : std::runtime_error {
  int code;
  McpError(int code, const std::string& message)
      : std::runtime_error(message), code(code) {}
};

auto McpContent(const Content& content) -> std::string;
auto RunEvents(bool push) -> std::string;
auto TaskClient(const json::Members& params) -> bool;

// A request stays bound to the project, grant and helper scope it started in.
// Every read and cancellation goes through the normal external tool policy.
struct RunExtensions {
  const std::filesystem::path& state;
  std::string owner;
  bool modern;
  std::stop_token stop;
  std::function<Content(const std::string&, const std::string&)> call;

  std::function<Tsugumi::Agent::HandoffPageT(std::optional<uint64_t>)> handoffs;

  auto Start(json::Members arguments) const -> std::string;
  auto Task(const std::string& method, const json::Members& params) const
      -> std::string;
  auto Events(const json::Members& params, const std::string& id,
              const McpReply& push) const -> std::string;
};

}  // namespace tsugumi::cli
