#include "agent/context.hh"

#include <algorithm>
#include <exception>
#include <map>
#include <set>

#include "agent/catalog.hh"
#include "agent/runtime.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::agent {
auto Resources(const std::vector<Message>& messages)
    -> std::vector<std::string> {
  std::set<std::string> ids;
  for (const auto& message : messages) {
    for (const auto& block : message.content)
      ids.insert(block.resource_ids.begin(), block.resource_ids.end());
  }
  return {ids.begin(), ids.end()};
}
namespace {
// A `tools` call runs the family action it names, so its result has that
// tool's shape. Anything else, including a schema listing, keeps its own name.
auto ResultTool(const ContentBlock& call) -> std::string {
  // read's result is already its text, not the operation's reply.
  if (call.name == "read") return call.name;
  static const Catalog catalog;
  try {
    return catalog
        .ResolveCall({call.id, call.name, call.input}, ModelRole::Main)
        .name;
  } catch (const std::exception&) {
    // Malformed or unavailable historical actions have no typed result shape.
    return call.name;
  }
}
}  // namespace

auto ClipMiddle(std::string_view text, size_t limit, std::string_view reference)
    -> std::string {
  if (text.size() <= limit) return std::string(text);
  const auto overhead = 128 + reference.size();
  const auto room = limit > overhead ? limit - overhead : 0;
  size_t head = room / 2;
  size_t tail = text.size() - (room - head);
  while (head && (static_cast<unsigned char>(text[head]) & 0xc0) == 0x80)
    --head;
  while (tail < text.size() &&
         (static_cast<unsigned char>(text[tail]) & 0xc0) == 0x80)
    ++tail;
  const auto exact = "\n[Omitted bytes [" + std::to_string(head) + "," +
                     std::to_string(tail) + ") (" +
                     std::to_string(tail - head) + " bytes); " +
                     std::string(reference) + "]\n";
  return std::string(text.substr(0, head)) + exact +
         std::string(text.substr(tail));
}

auto RequestMessages(const std::vector<Message>& messages, size_t limit)
    -> std::vector<Message> {
  auto view = messages;
  std::map<std::string_view, const ContentBlock*> calls;
  for (auto& message : view) {
    for (auto& block : message.content) {
      if (block.type == "tool_use") calls[block.id] = &block;
      if (block.type != "tool_result") continue;
      const auto call = calls.find(block.id);
      const auto name = call == calls.end() ? std::string{} : ResultTool(*call->second);
      if (name == "input_types") continue;
      const bool file = !block.is_error &&
                        (name == "project_shell" || name == "project_file_read" ||
                         name == "attached_folder_read");
      if (!file && block.text.size() <= limit) continue;
      const auto reference =
          "read the saved result with read " +
          json::Encode(json::Members{
              {"path", json::Quote("result:" + block.id)}}) +
          "; offset and limit select its lines";
      block.text = file ? FileResultForModel(block.text, limit, reference)
                        : ClipMiddle(block.text, limit, reference);
    }
  }
  return view;
}

auto RemovedMessages(const std::vector<Message>& before,
                     const std::vector<Message>& after)
    -> std::vector<Message> {
  // Checkpoints are already decoded. Compare their blocks directly, without
  // encoding (and parsing) the entire history, including embedded images.
  const auto retains = [&](size_t old, size_t candidate) {
    const auto& a = before[old];
    const auto& b = after[candidate];
    return a.role == b.role && a.display == b.display && a.note == b.note &&
           a.context_summary == b.context_summary &&
           a.provider_api == b.provider_api &&
           a.provider_content == b.provider_content &&
           std::ranges::starts_with(b.content, a.content);
  };
  // Ordinary append checkpoints (including additional parallel tool blocks)
  // retain their prefix. Match the remainder from the end: identical assistant
  // answers must correspond to the retained suffix, not an earlier occurrence.
  size_t prefix = 0;
  while (prefix < before.size() && prefix < after.size() &&
         retains(prefix, prefix))
    ++prefix;
  if (prefix == before.size()) return {};
  std::vector<bool> kept(before.size(), false);
  size_t end = after.size();
  for (size_t i = before.size(); i > prefix;) {
    --i;
    size_t candidate = end;
    while (candidate > prefix && !retains(i, candidate - 1)) --candidate;
    if (candidate > prefix) {
      kept[i] = true;
      end = candidate - 1;
    }
  }
  std::vector<Message> removed;
  for (size_t i = prefix; i < before.size(); ++i)
    if (!kept[i]) removed.push_back(before[i]);
  return removed;
}
}  // namespace tsugumi::agent
