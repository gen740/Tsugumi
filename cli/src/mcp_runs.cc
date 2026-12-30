#include "mcp_runs.hh"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <limits>

#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/time.hh"

namespace tsugumi::cli {
namespace {
using json::Encode;
using json::Get;
using json::Members;
using json::Object;
using json::Quote;
using json::Text;

auto Timestamp(uint64_t ms) -> std::string {
  std::time_t t = ms / 1000;
  std::tm utc{};
  gmtime_r(&t, &utc);
  char date[32];
  std::strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &utc);
  return std::string(date) + "." + std::to_string(ms % 1000 + 1000).substr(1) +
         "Z";
}

auto Millis(const Members& value, const std::string& key) -> uint64_t {
  auto raw = Get(value, key);
  return json::UInt(json::String(raw, raw));
}

auto Positive(const Members& params, const char* key, uint64_t fallback,
              bool zero = false) -> uint64_t {
  if (!params.contains(key)) return fallback;
  const auto value = json::UInt(params.at(key), UINT64_MAX);
  if ((!zero && !value) || value > 9007199254740991ULL ||
      params.at(key).starts_with('"'))
    throw McpError(-32602, std::string("Invalid ") + key);
  return value;
}

struct Run {
  Members envelope;
  Members status;
  std::string id;
  std::string phase;
  uint64_t accepted, ended;

  explicit Run(const Content& content) {
    if (content.error) throw McpError(-32602, content.text);
    envelope = Object(content.text);
    status = Object(Get(envelope, "value", "{}"));
    if (Text(envelope, "reply") == "RunAccepted")
      status = Object(status.at("run"));
    id = Text(status, "run_id");
    phase = Text(status, "state");
    accepted = Millis(status, "accepted_at");
    ended = Millis(status, "ended_at");
    if (!crypto::is_run_id(id) || !accepted)
      throw McpError(-32602, "Run unavailable");
  }
  bool done() const {
    return phase == "succeeded" || phase == "failed" || phase == "cancelled";
  }

  auto Info(const std::string& task, bool modern) const -> Members {
    return {{"taskId", Quote(task)},
            {"status", Quote(phase == "cancelled" ? "cancelled"
                             : done()             ? "completed"
                                                  : "working")},
            {"statusMessage", Quote(phase)},
            {"createdAt", Quote(Timestamp(accepted))},
            {"lastUpdatedAt", Quote(Timestamp(ended ? ended : accepted))},
            {modern ? "ttlMs" : "ttl", "null"},
            {modern ? "pollIntervalMs" : "pollInterval", "1000"}};
  }
};

auto Status(const RunExtensions& ext, const std::string& run, uint64_t wait = 0)
    -> Run {
  if (ext.stop.stop_requested()) throw McpError(-32800, "Request cancelled");
  auto content = ext.call(
      "run_status", Encode(Members{{"run_id", Quote(run)},
                                   {"wait_seconds", std::to_string(wait)}}));
  if (ext.stop.stop_requested()) throw McpError(-32800, "Request cancelled");
  Run row(content);
  if (row.id != run) throw McpError(-32602, "Run unavailable");
  return row;
}

auto Handle(const RunExtensions& ext, const std::string& task) {
  if (!crypto::is_uuid(task)) throw McpError(-32602, "Unknown task");
  return ext.state / "mcp-tasks" / crypto::sha256_hex(ext.owner + "\n" + task);
}
}  // namespace

auto TaskClient(const Members& params) -> bool {
  const auto meta = Object(Get(params, "_meta", "{}"));
  const auto caps =
      Object(Get(meta, "io.modelcontextprotocol/clientCapabilities", "{}"));
  return Object(Get(caps, "extensions", "{}"))
      .contains("io.modelcontextprotocol/tasks");
}

auto RunExtensions::Start(Members arguments) const -> std::string {
  // Acceptance is the only dispatch. Reconnection and result retrieval never
  // submit the Run again, even when the original connection disappeared.
  arguments.erase("wait_seconds");
  auto content = call("run", Encode(arguments));
  if (content.error) return McpContent(content);
  const Run row(content);
  const auto task = crypto::uuid4();
  const auto path = Handle(*this, task);
  try {
    std::filesystem::create_directories(path.parent_path());
    fs::write_atomic(path, row.id, 0600);
  } catch (const std::exception&) {
    // Return the accepted Run ID if the durable handle could not be saved.
    return McpContent(content);
  }
  auto info = row.Info(task, modern);
  const auto meta = Encode(Members{{"io.tsugumi/runId", Quote(row.id)}});
  if (!modern) return Encode(Members{{"task", Encode(info)}, {"_meta", meta}});
  info["_meta"] = meta;
  info["resultType"] = Quote("task");
  return Encode(info);
}

auto RunExtensions::Task(const std::string& method, const Members& params) const
    -> std::string {
  const auto task = Text(params, "taskId");
  const auto run = fs::read_file(Handle(*this, task));
  if (!run || !crypto::is_run_id(*run)) throw McpError(-32602, "Unknown task");
  auto row = Status(*this, *run);
  if (method == "tasks/cancel") {
    if (row.done()) throw McpError(-32602, "Task is already terminal");
    const auto cancelled = call(
        "tools", Encode(Members{
                     {"family", Quote("runs")},
                     {"action", Quote("cancel")},
                     {"arguments", Encode(Members{{"run_id", Quote(*run)}})}}));
    if (cancelled.error) throw McpError(-32602, cancelled.text);
    if (modern) return R"({"resultType":"complete"})";
    row = Status(*this, *run);
  }
  if (method == "tasks/result" || (method == "tasks/cancel" && !modern))
    while (!row.done()) row = Status(*this, *run, 60);
  auto info = row.Info(task, modern);
  if (method == "tasks/cancel" && row.phase != "cancelled")
    throw McpError(-32602, "Run finished before cancellation");
  if (row.done() && (modern || method == "tasks/result")) {
    // A failed experiment is still a completed tool call with evidence.
    auto result = Object(McpContent({Encode(row.envelope), false, {}}));
    if (!modern) {
      result["_meta"] =
          Encode(Members{{"io.modelcontextprotocol/related-task",
                          Encode(Members{{"taskId", Quote(task)}})}});
      return Encode(result);
    }
    result["resultType"] = Quote("complete");
    if (row.phase != "cancelled") info["result"] = Encode(result);
  }
  if (modern) info["resultType"] = Quote("complete");
  return Encode(info);
}

auto RunEvents(bool push) -> std::string {
  Members event{
      {"name", Quote("tsugumi.run.finished")},
      {"description",
       Quote(
           "A selected Run finished. Use run_status for the recorded result.")},
      {"delivery", push ? R"(["poll","push"])" : R"(["poll"])"},
      {"inputSchema",
       R"({"type":"object","properties":{"run_id":{"type":"string","format":"uuid"}},"required":["run_id"],"additionalProperties":false})"},
      {"payloadSchema",
       R"({"type":"object","properties":{"run_id":{"type":"string"},"state":{"enum":["succeeded","failed","cancelled"]},"read_path":{"type":"string"}},"required":["run_id","state","read_path"],"additionalProperties":false})"}};
  Members handoff{
      {"name", Quote("tsugumi.handoff.requested")},
      {"description",
       Quote("A person requested help with Drafts or Card comments. Read the "
             "current project before editing.")},
      {"delivery", event.at("delivery")},
      {"inputSchema", R"({"type":"object","additionalProperties":false})"},
      {"payloadSchema",
       R"({"type":"object","properties":{"kind":{"enum":["draft","comments"]},"cards":{"type":"array","items":{"type":"string"}}},"required":["kind","cards"],"additionalProperties":false})"}};
  return Encode(Members{{"events", Encode(std::vector<std::string>{
                                       Encode(event), Encode(handoff)})}});
}

auto RunExtensions::Events(const Members& params, const std::string& id,
                           const McpReply& push) const -> std::string {
  const auto name = Text(params, "name");
  const auto args = Object(Get(params, "arguments", "{}"));
  const auto limit = Positive(params, "maxEvents", 64);
  const auto max_age = Positive(params, "maxAgeMs", UINT64_MAX, true);
  const auto heartbeat =
      std::clamp<uint64_t>(Positive(params, "heartbeatMs", 15000), 1000, 60000);
  const auto meta =
      Encode(Members{{"io.modelcontextprotocol/subscriptionId", id}});
  auto notify = [&](const std::string& kind, Members data) {
    data["_meta"] = meta;
    push(Encode(Members{{"jsonrpc", Quote("2.0")},
                        {"method", Quote("notifications/events/" + kind)},
                        {"params", Encode(data)}}));
  };
  if (name == "tsugumi.handoff.requested") {
    if (!args.empty()) throw McpError(-32602, "Handoffs take no arguments");
    const auto prefix = crypto::sha256_hex(owner + "\n" + name) + ".";
    auto token = [&](uint64_t seq) {
      return Quote(prefix + std::to_string(seq));
    };
    std::optional<uint64_t> after;
    if (Get(params, "cursor") != "null") {
      const auto value = Text(params, "cursor");
      if (!value.starts_with(prefix))
        throw McpError(-32602, "Cursor does not match the subscription");
      after = json::UInt(value.substr(prefix.size()), UINT64_MAX);
      if (token(*after) != Get(params, "cursor"))
        throw McpError(-32602, "Invalid cursor");
    }
    std::mutex mutex;
    std::unique_lock lock(mutex);
    std::condition_variable_any wait;
    auto last = std::chrono::steady_clock::now();
    bool first = true;
    while (!stop.stop_requested()) {
      const bool replay = first && after.has_value();
      auto page = handoffs(after);
      if (after && *after > page.cursor)
        throw McpError(-32602, "Expired cursor");
      if (!after) after = page.cursor;
      if (push && !first && page.truncated)
        throw McpError(-32602, "Expired cursor");
      if (push && first) {
        notify("active", {{"cursor", token(*after)},
                          {"truncated", page.truncated ? "true" : "false"},
                          {"heartbeatMs", std::to_string(heartbeat)}});
        first = false;
      }

      std::vector<std::string> events;
      bool more = false;
      const auto now = static_cast<uint64_t>(now_ms());
      for (const auto& item : page.items) {
        if (replay && now - std::min<uint64_t>(now, item->created) > max_age)
          continue;
        if (!push && events.size() == limit) {
          more = true;
          break;
        }
        std::vector<std::string> cards;
        for (const auto& path : item->cards) cards.push_back(Quote(path));
        *after = item->seq;
        Members event{{"name", Quote(name)},
                      {"timestamp", Quote(Timestamp(item->created))},
                      {"eventId", Quote(item->id)},
                      {"data", Encode(Members{{"kind", Quote(item->kind)},
                                              {"cards", Encode(cards)}})}};
        if (push) {
          event["cursor"] = token(*after);
          notify("event", event);
        } else
          events.push_back(Encode(event));
      }
      if (!more) after = page.cursor;
      if (!push)
        return Encode(Members{{"events", Encode(events)},
                              {"cursor", token(*after)},
                              {"truncated", page.truncated ? "true" : "false"},
                              {"hasMore", more ? "true" : "false"},
                              {"nextPollMs", "1000"}});
      if (std::chrono::steady_clock::now() - last >=
          std::chrono::milliseconds(heartbeat)) {
        notify("heartbeat", {{"cursor", token(*after)}});
        last = std::chrono::steady_clock::now();
      }
      wait.wait_for(lock, stop, std::chrono::seconds(1), [] { return false; });
    }
    throw McpError(-32800, "Request cancelled");
  }
  if (name != "tsugumi.run.finished") throw McpError(-32023, "Unknown event");
  const auto run = Text(args, "run_id");
  if (args.size() != 1 || !crypto::is_run_id(run))
    throw McpError(-32602, "Expected a Run UUID");
  // A Run has just one terminal transition. This is also the replay log:
  // a pending cursor can be resumed after a client or server restart.
  const auto key = crypto::sha256_hex(owner + "\n" + run);
  const auto pending = Quote(key + ".pending"), done = Quote(key + ".done");
  auto cursor = Get(params, "cursor");
  if (cursor != "null" && cursor != pending && cursor != done)
    throw McpError(-32602, "Cursor does not match the subscription");
  auto row = Status(*this, run);
  const bool replay = row.done() && cursor == pending;
  if (cursor == "null") cursor = row.done() ? done : pending;
  if (push) {
    notify("active", {{"cursor", cursor},
                      {"truncated", "false"},
                      {"heartbeatMs", std::to_string(heartbeat)}});
    while (cursor == pending && !row.done()) {
      row = Status(*this, run, heartbeat / 1000);
      if (!row.done()) notify("heartbeat", {{"cursor", cursor}});
    }
  }
  std::string events = "[]";
  if (row.done() && cursor == pending) {
    cursor = done;
    const auto now = static_cast<uint64_t>(now_ms());
    if (!replay || now - std::min(now, row.ended) <= max_age) {
      Members occurrence{
          {"name", Quote(name)},
          {"timestamp", Quote(Timestamp(row.ended))},
          {"eventId", Quote(run)},
          {"data", Encode(Members{{"run_id", Quote(run)},
                                  {"state", Quote(row.phase)},
                                  {"read_path", Quote("run:" + run)}})}};
      if (push) {
        occurrence["cursor"] = cursor;
        notify("event", occurrence);
      }
      events = "[" + Encode(occurrence) + "]";
    }
  }
  if (push) return Encode(Members{{"_meta", meta}});
  return Encode(Members{{"events", events},
                        {"cursor", cursor},
                        {"truncated", "false"},
                        {"hasMore", "false"},
                        {"nextPollMs", "1000"}});
}
}  // namespace tsugumi::cli
