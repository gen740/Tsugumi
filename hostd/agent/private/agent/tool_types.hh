#pragma once

#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tsugumi::agent {
struct Image {
  std::string media_type;
  std::string data;
  auto operator==(const Image&) const -> bool = default;
};

struct ToolSpec {
  std::string name;
  std::string description;
  std::string input_schema = "{\"type\":\"object\",\"properties\":{}}";
};

class Cancelled final : public std::runtime_error {
 public:
  Cancelled() : std::runtime_error("cancelled") {}
};

struct ToolCall {
  std::string id;
  std::string name;
  std::string arguments;
};

struct ToolResult {
  std::string text;
  bool is_error = false;
  std::vector<Image> images;
  std::vector<std::string> resource_ids;
};

struct StoredReceipt {
  std::string id;
  std::string digest;
  std::string state;  // sent or completed
  std::string result;
  bool error = false;
  std::string project;
  std::string operation;
};
inline constexpr size_t kResultBytes = 50 * 1024;
// One tool_result_read page: the size its description in agent.json states.
inline constexpr size_t kResultPageBytes = 2048;

// Limit the encoded model view while retaining both ends of shell streams.
auto FileResultForModel(std::string_view raw, size_t limit,
                        std::string_view reference) -> std::string;

// The marker is included in the byte budget. Boundaries preserve UTF-8.
auto ClipMiddle(std::string_view text, size_t limit, std::string_view reference)
    -> std::string;
}  // namespace tsugumi::agent
