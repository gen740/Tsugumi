#pragma once

#include <functional>
#include <memory>

#include "launch.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::cli {
using McpReply = std::function<void(std::string)>;
class McpSession {
 public:
  virtual ~McpSession() = default;
  virtual auto Submit(json::Members message, McpReply reply) -> void = 0;
};
auto NewMcpSession(Launch launch, std::string grant) -> std::unique_ptr<McpSession>;
auto RunMcp(const std::filesystem::path& executable) -> int;
auto RunMcpHttp(const std::filesystem::path& executable, unsigned short port, std::string base) -> int;
}  // namespace tsugumi::cli
