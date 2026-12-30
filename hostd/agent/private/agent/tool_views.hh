// What a model reads of a tool reply. Receipts and the UI keep the complete
// reply; these views shape it for a model's context.
#pragma once

#include <expected>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "agent/tool_types.hh"
#include "host/failure.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::agent {

auto ToolFailure(FailureCode kind, const std::string& message) -> std::string;
auto ToolOutput(std::string_view raw, bool error,
                std::vector<std::string> resources) -> ToolResult;

/** Recorded values decoded from their FlatBuffers schema into JSON (value),
 *  with binary schemas and byte hashes omitted from ports. */
auto DecodeRecordedValues(std::string reply) -> std::string;

/** A project snapshot's chosen sections as objects: cards, wires, files,
 *  settings, notes, diagnostics, run, layout and definitions. No sections
 *  means all but layout and definitions. */
auto InspectSummary(const json::Members& snapshot,
                    const std::set<std::string>& sections = {}) -> json::Members;

/** A SaveResult as what changed, the diagnostics and the changed Cards'
 *  resolved ports, without the echoed documents. */
auto SaveSummary(const json::Members& save) -> json::Members;

/** The side and port a read of run:<id>/<card>#<n>/<side>/<port> names. */
auto RecordValueRead(std::string_view path)
    -> std::optional<std::pair<std::string, std::string>>;

/** One value of a RecordResult reply, decoded and indented. */
auto RecordValueText(std::string_view reply, const std::string& side,
                     const std::string& port)
    -> std::expected<std::string, std::string>;

/** The model's view of a tool's reply text. arguments are the resolved
 *  call's arguments. */
auto ModelView(std::string_view tool, const json::Members& arguments,
               std::string text, bool can_read_values = true) -> std::string;

}  // namespace tsugumi::agent
