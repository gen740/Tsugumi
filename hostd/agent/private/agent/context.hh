// Model-only projections; durable messages remain the person's full record.
#pragma once

#include <cstddef>

#include "agent/provider.hh"

namespace tsugumi::agent {
// The most of one tool result a model reads inline; the whole result stays in
// the record for tool_result_read. Source: opencode ToolOutput.MAX_BYTES and
// pi DEFAULT_MAX_BYTES (50 KiB), which both apply to every tool, shell too.
inline constexpr size_t kResultBytes = 50 * 1024;
// One tool_result_read page: the size its description in agent.json states.
inline constexpr size_t kResultPageBytes = 2048;

// Limit the encoded model view while retaining both ends of shell streams.
auto FileResultForModel(std::string_view raw, size_t limit,
                        std::string_view reference) -> std::string;

// The marker is included in the byte budget. Boundaries preserve UTF-8.
auto ClipMiddle(std::string_view text, size_t limit, std::string_view reference)
    -> std::string;
// The same for every request, so a request's prefix stays byte-identical and
// keeps the provider's cache.
auto RequestMessages(const std::vector<Message>& messages,
                     size_t limit = kResultBytes) -> std::vector<Message>;
auto Resources(const std::vector<Message>& messages)
    -> std::vector<std::string>;

// Includes replacements at the same count, but not ordinary append checkpoints.
auto RemovedMessages(const std::vector<Message>& before,
                     const std::vector<Message>& after) -> std::vector<Message>;
}  // namespace tsugumi::agent
