#include "agent/dispatch.hh"

#include <algorithm>
#include <ranges>

#include "agent/lenient_json.hh"
#include "agent/tool_types.hh"
#include "agent/tool_views.hh"
#include "agent/wire.hh"
#include "host/agent_policy.hh"
#include "host/failure.hh"
#include "host/save.hh"
#include "host/skills.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/time.hh"

namespace tsugumi::agent {
namespace A = Tsugumi::Agent;
using host::Failure;
using host::FailureCode;
namespace {
auto Text(const flatbuffers::String* value) -> std::string {
  return value ? value->str() : "";
}
// At most this much text of one read reaches the model; offset continues.
constexpr size_t kReadBytes = 16 * 1024;

// read's text by lines, as pi's read pages it: the requested lines within
// kReadBytes, with a note of where the next page starts.
auto ReadLines(const std::string& text, const json::Members& args,
               std::string_view origin) -> std::string {
  const auto first =
      std::max<uint64_t>(1, json::UInt(json::Get(args, "offset", "1"), 1));
  const auto wanted = json::UInt(json::Get(args, "limit", "0"), 0);
  std::vector<std::string_view> lines;
  bool wrapped = false;
  for (size_t at = 0; at < text.size();) {
    const auto end = text.find('\n', at);
    const auto length = end == std::string::npos ? text.size() - at : end - at;
    auto rest = std::string_view(text).substr(at, length);
    while (rest.size() > kReadBytes) {
      auto split = kReadBytes;
      while ((static_cast<unsigned char>(rest[split]) & 0xc0) == 0x80) --split;
      lines.push_back(rest.substr(0, split));
      rest.remove_prefix(split);
      wrapped = true;
    }
    lines.push_back(rest);
    at += length + 1;
  }
  if (lines.empty()) return std::string(origin);
  if (first > lines.size())
    throw Failure(FailureCode::invalid_range,
                  "offset " + std::to_string(first) +
                      " is past the last line " + std::to_string(lines.size()));
  std::string out;
  auto line = first;
  for (; line <= lines.size(); ++line) {
    if (wanted && line - first == wanted) break;
    const auto& value = lines[line - 1];
    if (!out.empty() && out.size() + value.size() + 1 > kReadBytes) break;
    out.append(value);
    const auto end = value.data() + value.size();
    if (end == text.data() + text.size() || *end == '\n') out.push_back('\n');
  }
  if (line <= lines.size() || wrapped || !origin.empty())
    out += "\n[Lines " + std::to_string(first) + "-" +
           std::to_string(line - 1) + " of " + std::to_string(lines.size()) +
           (line <= lines.size()
                ? "; offset " + std::to_string(line) + " continues"
                : std::string()) +
           (wrapped ? "; long lines count as 16 KiB segments" : "") +
           (origin.empty() ? std::string() : "; " + std::string(origin)) + ".]";
  return out;
}

// The model's view of a read: text by lines; JSON records and images as
// their tools give them.
auto ReadView(std::string_view name, const json::Members& args,
              ToolResult result) -> ToolResult {
  if (result.is_error || !result.images.empty()) return result;
  if (name == "demo_read" || name == "reference_read") {
    result.text = ReadLines(result.text, args, {});
    return result;
  }
  auto envelope = LenientObject(result.text);
  if (!envelope) return result;
  if (name == "tool_result_read") {
    result.text = ReadLines(json::Text(*envelope, "text"), args, {});
    return result;
  }
  const auto reply = json::Text(*envelope, "reply");
  const auto value = json::Object(json::Get(*envelope, "value", "{}"));
  if (reply == "LogSlice") {
    std::string origin;
    if (json::Bool(json::Get(value, "truncated")))
      origin = "the log's last " +
               std::to_string(json::Text(value, "text").size()) + " bytes";
    result.text = ReadLines(json::Text(value, "text"), args, origin);
    return result;
  }
  if (reply != "FileContent") return result;
  const auto bytes = json::Get(value, "bytes", "\"\"");
  const auto size = json::Get(value, "size_bytes", "\"0\"");
  if (!bytes.starts_with('"')) {
    result.text = "Binary file of " + json::String(size, size) +
                  " bytes; project_shell can examine it.";
    return result;
  }
  std::string origin;
  if (json::Get(value, "eof", "true") == "false")
    origin = "the file's first " + std::to_string(json::String(bytes).size()) +
             " of " + json::String(size, size) + " bytes";
  result.text = ReadLines(json::String(bytes), args, origin);
  return result;
}

}  // namespace

static auto ForModel(const Catalog& catalog, ModelRole role,
                     const ToolCall& requested, const ToolCall& call,
                     const json::Members& args, ToolResult result)
    -> ToolResult {
  json::Members read;
  if (requested.name == "read") read = json::Object(requested.arguments);
  if (requested.name == "read" && call.name == "run_record" &&
      !result.is_error) {
    if (const auto port = RecordValueRead(json::Text(read, "path"))) {
      const auto value =
          RecordValueText(result.text, port->first, port->second);
      if (!value)
        return {value.error(), true, {}};
      result.text = ReadLines(*value, read, {});
      return result;
    }
  }
  result.text = ModelView(
      call.name, args, std::move(result.text),
      call.name == "run_record" && catalog.Allows("run_value_read", role));
  if (requested.name == "read")
    return ReadView(call.name, read, std::move(result));
  return result;
}

void ToolDispatch::Record(const std::string& session, A::EventT update) {
  A::SequencedEventT item;
  item.seq = ++sequence_;
  item.event = std::make_unique<A::EventT>(std::move(update));
  recent_.push_back({session, std::move(item)});
  if (recent_.size() > 256) recent_.pop_front();
}

void ToolDispatch::StopProjectCalls(const std::string& project) {
  for (auto& [_, call] : active_)
    if (call.project == project) call.stop.request_stop();
}

auto ToolDispatch::Handle(const RequestIn& request, bool human,
                          std::unique_lock<std::recursive_mutex>& lock)
    -> std::string {
  const auto* r = A::GetMessage(request.frame->data())->payload_as_Request();
  auto& db = tools.db;
  auto& catalog = tools.catalog;
  auto check = [&](const std::string& id, const std::string& project) {
    const auto root = "external-" + project;
    const auto prefix = root + "-helper-";
    if (project.empty() ||
        (id != root && !(id.starts_with(prefix) &&
                         crypto::is_sha256_hex(id.substr(prefix.size())))))
      throw Failure(FailureCode::permission_denied, "Invalid external session");
    tools.registry.Lookup(project);
    return id != root;
  };
  if (const auto* handoff = r->value_as_HandoffRequest()) {
    if (!human)
      throw Failure(FailureCode::permission_denied,
                    "A person must request this work");
    const auto project = Text(handoff->project_id()),
               kind = Text(handoff->kind());
    tools.registry.Lookup(project);
    if (kind != "draft" && kind != "comments")
      throw Failure(FailureCode::invalid_request, "Expected draft or comments");
    std::vector<std::string> cards;
    if (handoff->cards()) {
      for (auto* card : *handoff->cards()) {
        auto path = card->str();
        if (path.empty() || path.front() == '/' || path.back() == '/' ||
            path.contains("//") || path.size() > 1024 || cards.size() >= 256)
          throw Failure(FailureCode::invalid_request, "Invalid Card selection");
        cards.push_back(json::Quote(path));
      }
    }
    auto encoded = json::Encode(cards);
    if (encoded.size() > 16384)
      throw Failure(FailureCode::invalid_request,
                    "Card selection is too large");
    db.prepare(
          "INSERT INTO mcp_handoffs(project,seq,id,created,kind,cards) "
          "SELECT ?,coalesce(max(seq),0)+1,?,?,?,? FROM mcp_handoffs WHERE "
          "project=?")
        .bind(1, project)
        .bind(2, crypto::uuid4())
        .bind(3, now_ms())
        .bind(4, kind)
        .bind(5, encoded)
        .bind(6, project)
        .run();
    db.prepare(
          "DELETE FROM mcp_handoffs WHERE project=? AND seq <= "
          "(SELECT max(seq)-64 FROM mcp_handoffs WHERE project=?)")
        .bind(1, project)
        .bind(2, project)
        .run();
    Tsugumi::Service::AcknowledgementT ack;
    ack.accepted = true;
    return wire::AgentReply(request.request_id, std::move(ack));
  }
  if (const auto* read = r->value_as_HandoffReadRequest()) {
    const auto project = Text(read->project_id());
    tools.registry.Lookup(project);
    A::HandoffPageT page;
    auto head = db.prepare(
        "SELECT coalesce(max(seq),0) FROM mcp_handoffs WHERE project=?");
    head.bind(1, project);
    head.step();
    page.cursor = head.i64(0);
    if (auto after = read->after(); after && *after < page.cursor) {
      page.truncated = page.cursor - *after > 64;
      auto q = db.prepare(
          "SELECT seq,id,created,kind,cards FROM mcp_handoffs "
          "WHERE project=? AND seq>? ORDER BY seq");
      q.bind(1, project).bind(2, static_cast<int64_t>(*after));
      while (q.step()) {
        auto item = std::make_unique<A::HandoffT>();
        item->seq = q.i64(0);
        item->id = q.text(1);
        item->created = q.i64(2);
        item->kind = q.text(3);
        for (const auto& path : json::Array(q.text(4)))
          item->cards.push_back(json::String(path));
        page.items.push_back(std::move(item));
      }
    }
    if (!page.items.empty()) {
      lock.unlock();
      // A later exclusion also applies when replaying an older request.
      const auto policy = tools.Exclusions(project, request.connection_stop);
      std::erase_if(page.items, [&](const auto& item) {
        for (const auto& path : item->cards) {
          std::vector<std::string> segments;
          for (const auto& part : std::views::split(path, '/'))
            segments.push_back(
                json::Quote(std::string(part.begin(), part.end())));
          try {
            policy.CheckRequest("", {{"segments", json::Encode(segments)}});
          } catch (const Failure&) {
            return true;
          }
        }
        return false;
      });
    }
    return wire::AgentReply(request.request_id, std::move(page));
  }
  if (const auto* page = r->value_as_EventsRequest()) {
    if (!human)
      throw Failure(FailureCode::permission_denied, "UI activity only");
    A::EventsPageT out;
    const auto session = Text(page->conversation_id());
    out.next_seq = page->after_seq();
    for (const auto& row : recent_) {
      if (row.session != session || row.item.seq <= out.next_seq) continue;
      out.events.push_back(std::make_unique<A::SequencedEventT>(row.item));
      out.next_seq = row.item.seq;
      if (out.events.size() >= page->limit()) break;
    }
    out.busy = std::ranges::any_of(
        active_, [&](const auto& item) { return item.first.first == session; });
    return wire::AgentReply(request.request_id, std::move(out));
  }
  if (const auto* list = r->value_as_ToolCatalogRequest()) {
    A::ToolCatalogT result;
    const auto role = list->scoped() ? ModelRole::ScopedHelper : ModelRole::Main;
    for (const auto& spec : catalog.ModelSpecs(role)) {
      auto tool = std::make_unique<A::ToolT>();
      tool->name = spec.name;
      tool->description = spec.description;
      tool->input_schema_json = spec.input_schema;
      result.tools.push_back(std::move(tool));
    }
    return wire::AgentReply(request.request_id, std::move(result));
  }
  const auto* p = r->value_as_ToolCallRequest();
  if (!p || (p->op_id() && (!p->op_id()->size() || p->op_id()->size() > 256)))
    throw Failure(FailureCode::invalid_request, "Invalid tool request");
  const auto id = Text(p->conversation_id()), project = Text(p->project_id());
  const bool scoped = check(id, project);
  if (scoped != (p->scope() != nullptr))
    throw Failure(FailureCode::permission_denied,
                  "Invalid helper session binding");
  const auto role = scoped ? ModelRole::ScopedHelper : ModelRole::Main;
  const ToolCall requested{Text(p->op_id()), p->name()->str(),
                           p->arguments_json()->str()};
  auto call = catalog.ResolveCall(requested, role);
  if (scoped && call.name != "tools" && !catalog.Allows(call.name, role))
    throw Failure(FailureCode::permission_denied,
                  "Outside the external tool scope");
  const auto* spec = catalog.Find(call.name);
  auto args = json::Object(call.arguments);
  std::string digest;
  if (spec) {
    host::StripOwnedFields(spec->mutating, args);
    if (spec->mutating || call.name == "prefetch" || call.name == "project_shell")
      digest = crypto::sha256_hex(call.name + "\n" + project + "\n" +
                                  json::Encode(args));
  }
  // Resolve approval retries under the same gate as active-call admission.
  // A completed operation never absorbs a new call with identical arguments.
  if (call.id.empty() && !digest.empty()) {
    auto q = db.prepare(
        "SELECT c.id FROM mcp_calls c JOIN decisions d ON "
        "d.conversation=c.session AND d.call=c.id "
        "WHERE c.session=? AND c.digest=? AND c.state='sent' "
        "AND d.state IN ('pending','allowed') ORDER BY c.rowid DESC LIMIT 1");
    q.bind(1, id).bind(2, digest);
    if (q.step()) call.id = q.text(0);
  }
  if (call.id.empty()) call.id = crypto::uuid4();
  std::optional<HelperScope> scope;
  std::vector<std::string> completed;
  if (scoped) {
    A::HelperScopeT cards;
    p->scope()->UnPackTo(&cards);
    scope.emplace(cards);
    auto q = db.prepare(
        "SELECT result FROM mcp_calls WHERE session=? AND "
        "tool IN ('card_id','run') AND state='completed' AND error=0 ORDER BY "
        "rowid");
    q.bind(1, id);
    while (q.step()) completed.push_back(q.text(0));
  }
  const auto key = std::make_pair(id, call.id);
  std::stop_source cancel;
  if (!active_.emplace(key, Active{project, cancel}).second)
    throw Failure(FailureCode::busy, "This tool call is already running");
  lock.unlock();
  auto release = [&](void*) {
    std::lock_guard guard(tools.mutex);
    active_.erase(key);
  };
  std::unique_ptr<void, decltype(release)> active(this, release);
  std::stop_callback disconnect(request.connection_stop,
                                [&] { cancel.request_stop(); });
  std::stop_callback shutdown(tools.shutdown.get_token(),
                              [&] { cancel.request_stop(); });
  if (scope && !completed.empty()) {
    const auto read = tools.HelperReader(project, cancel.get_token());
    for (const auto& receipt : completed) scope->Restore(receipt, read);
  }
  // Keep response-only sections out of the core request.
  json::Members::node_type sections;
  if (call.name == "project_inspect") sections = args.extract("sections");
  const auto execute = [&]() -> ToolResult {
    if (call.name == "tools") {
      const auto family = json::Text(args, "family");
      std::vector<std::string> specs;
      for (const auto& spec : catalog.FamilySpecs(family, role))
        specs.push_back(json::Encode(
            json::Members{{"action", json::Quote(spec.name)},
                          {"description", json::Quote(spec.description)},
                          {"input_schema", spec.input_schema}}));
      return {json::Encode(specs), false, {}};
    }
    // Model-facing defaults belong to the host. UI/core paging is unchanged.
    if (call.name == "run_value_read" || call.name == "artifact_read" ||
        call.name == "log_range") {
      if (!args.contains("limit_bytes"))
        args["limit_bytes"] = std::to_string(kResultPageBytes);
    }
    if (call.name == "run_history" || call.name == "run_invocations" ||
        call.name == "artifact_list") {
      if (!args.contains("limit") && !args.contains("artifact_ids"))
        args["limit"] = "8";
    }
    if (call.name == "tool_result_read") {
      const auto wanted = json::Text(args, "call_id");
      std::lock_guard guard(tools.mutex);
      auto q = db.prepare(
          "SELECT result FROM mcp_calls WHERE session=? AND id=? AND "
          "tool='project_shell' AND state='completed'");
      q.bind(1, id).bind(2, wanted);
      if (!q.step())
        throw Failure(FailureCode::not_found, "No saved tool result");
      return {json::Encode(json::Members{{"text", json::Quote(q.text(0))}}),
              false, {}};
    }
    return tools.RunProjectTool({id, project, call, args, digest},
                                scope ? &*scope : nullptr, cancel.get_token());
  };
  const bool visible =
      call.name == "run" || call.name == "run_status" ||
      call.name == "project_shell" || call.name == "project_copy" ||
      call.name == "probe" || call.name == "template_add" ||
      call.name == "template_import" ||
      (spec && spec->mutating);
  auto notify = [&](A::EventKind kind, bool ok) {
    if (!visible) return;
    A::EventT update;
    update.kind = kind;
    update.id = call.id;
    update.name = call.name;
    update.ok = ok;
    if (call.arguments.size() <= 16384)
      update.input_json = tools.dependencies.scrub(call.arguments);
    event(id, std::move(update));
  };
  notify(A::EventKind::toolStarted, true);
  ToolResult result;
  try {
    result = execute();
    if (sections) args.insert(std::move(sections));
    result = ForModel(catalog, role, requested, call, args, std::move(result));
    if (call.name == "project_inspect" && !scoped && !result.is_error) {
      // Only a person can trust project-provided instructions. Report the
      // decision without injecting any project text into the MCP rules.
      auto envelope = json::Object(result.text);
      std::lock_guard guard(tools.mutex);
      const auto root = tools.registry.Location(project);
      envelope["project_skills_trusted"] =
          root && host::ProjectTrusted(db, *root) ? "true" : "false";
      result.text = json::Encode(envelope);
    }
  } catch (...) {
    notify(A::EventKind::toolFinished, false);
    throw;
  }
  notify(A::EventKind::toolFinished, !result.is_error);
  A::ToolResultT reply;
  reply.text =
      call.name == "project_shell" && !result.is_error
          ? FileResultForModel(
                result.text, kResultBytes,
                "read the saved output with read path result:" + call.id)
          : std::move(result.text);
  reply.is_error = result.is_error;
  for (auto& image : result.images) {
    auto item = std::make_unique<A::ImageT>();
    item->media_type = std::move(image.media_type);
    item->data = std::move(image.data);
    reply.images.push_back(std::move(item));
  }
  return wire::AgentReply(request.request_id, std::move(reply));
}
}  // namespace tsugumi::agent
