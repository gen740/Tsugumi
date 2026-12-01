#include "agent/store.hh"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <ranges>
#include <sstream>
#include <utility>

#include "agent/context.hh"
#include "agent/helpers.hh"
#include "agent/presentation.hh"
#include "agent/wire.hh"
#include "host/enum_names.hh"
#include "host/failure.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/log.hh"

namespace tsugumi::agent {
namespace A = Tsugumi::Agent;
using host::Failure;
using host::FailureCode;
using json::Quote;
namespace {
auto Text(const flatbuffers::String* value) -> std::string {
  return value ? value->str() : "";
}
auto Now() -> int64_t {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
auto Boolean(bool value) -> std::string { return value ? "true" : "false"; }
auto Number(uint64_t value) -> std::string { return std::to_string(value); }
auto Optional(const std::optional<std::string>& value) -> std::string {
  return value ? Quote(*value) : "null";
}
auto OptionalText(const json::Members& record, std::string_view key)
    -> std::optional<std::string> {
  const auto raw = json::Get(record, key);
  if (raw == "null") return std::nullopt;
  return json::String(raw);
}
auto Bytes(const json::Members& record, std::string_view key) -> std::string {
  std::string out;
  if (!crypto::base64_decode(json::Text(record, key), out))
    throw std::runtime_error(std::string(key) + " is not base64");
  return out;
}

// Events are kept as readable JSON in the file and as flatbuffers in memory.
auto EventJson(const A::EventT& event) -> std::string {
  json::Members out{{"kind", Quote(A::EnumNameEventKind(event.kind))}};
  for (const auto& [key, value] : {std::pair{"text", &event.text},
                                   {"message", &event.message},
                                   {"inputJson", &event.input_json},
                                   {"id", &event.id},
                                   {"name", &event.name},
                                   {"providerCode", &event.provider_code},
                                   {"callId", &event.call_id}})
    if (!value->empty()) out[key] = Quote(*value);
  if (event.code != FailureCode::unspecified)
    out["code"] = Quote(host::FailureName(event.code));
  if (!event.ok) out["ok"] = "false";
  if (event.index) out["index"] = Number(event.index);
  if (!event.asked.empty())
    out["asked"] = json::Encode(event.asked | std::views::transform(Quote));
  if (event.event) out["event"] = EventJson(*event.event);
  return json::Encode(out);
}
auto ParseEvent(std::string_view raw) -> A::EventT {
  const auto in = json::Object(raw);
  A::EventT event;
  event.kind = host::EnumNamed(A::EnumValuesEventKind(), A::EnumNameEventKind,
                               json::Text(in, "kind"));
  event.text = json::Text(in, "text");
  event.message = json::Text(in, "message");
  event.input_json = json::Text(in, "inputJson");
  event.id = json::Text(in, "id");
  event.name = json::Text(in, "name");
  if (const auto code = json::Text(in, "code"); !code.empty())
    event.code = host::FailureCodeNamed(code);
  event.provider_code = json::Text(in, "providerCode");
  event.call_id = json::Text(in, "callId");
  event.ok = json::Bool(json::Get(in, "ok", "true"), true);
  event.index = static_cast<uint32_t>(json::UInt(json::Get(in, "index", "0")));
  for (const auto& asked : json::Array(json::Get(in, "asked", "[]")))
    event.asked.push_back(json::String(asked));
  if (const auto nested = json::Get(in, "event"); nested != "null")
    event.event = std::make_unique<A::EventT>(ParseEvent(nested));
  return event;
}

auto TurnRecord(const StoredTurn& turn) -> std::string {
  return json::Encode(json::Members{
      {"type", Quote("turn")},
      {"id", Quote(turn.id)},
      {"digest", Quote(turn.digest)},
      {"state", Quote(turn.state)},
      {"action", Number(static_cast<uint64_t>(turn.action))},
      {"operation", turn.operation.empty() ? "{}" : turn.operation},
      {"frame", turn.frame ? Quote(crypto::base64(*turn.frame)) : "null"},
      {"messageIndex", turn.message_index ? Number(*turn.message_index)
                                          : "null"},
      {"approvalDigest", Optional(turn.approval_digest)}});
}
auto ReadTurn(const json::Members& record) -> StoredTurn {
  StoredTurn turn;
  turn.id = json::Text(record, "id");
  turn.digest = json::Text(record, "digest");
  turn.state = json::Text(record, "state");
  turn.action = static_cast<int64_t>(json::UInt(json::Get(record, "action")));
  turn.operation = json::Get(record, "operation", "{}");
  if (json::Get(record, "frame") != "null") turn.frame = Bytes(record, "frame");
  if (const auto index = json::Get(record, "messageIndex"); index != "null")
    turn.message_index = json::UInt(index);
  turn.approval_digest = OptionalText(record, "approvalDigest");
  return turn;
}
auto ReceiptRecord(const StoredReceipt& receipt) -> std::string {
  return json::Encode(json::Members{{"type", Quote("receipt")},
                                    {"id", Quote(receipt.id)},
                                    {"digest", Quote(receipt.digest)},
                                    {"state", Quote(receipt.state)},
                                    {"result", Quote(receipt.result)},
                                    {"error", Boolean(receipt.error)},
                                    {"project", Quote(receipt.project)},
                                    {"operation", Quote(receipt.operation)}});
}
auto ReadReceipt(const json::Members& record) -> StoredReceipt {
  return {json::Text(record, "id"),
          json::Text(record, "digest"),
          json::Text(record, "state"),
          json::Text(record, "result"),
          json::Bool(json::Get(record, "error")),
          json::Text(record, "project"),
          json::Text(record, "operation")};
}

template <class T, class Match>
auto Upsert(std::vector<T>& rows, T value, Match match) -> void {
  for (auto& row : rows)
    if (match(row)) {
      row = std::move(value);
      return;
    }
  rows.push_back(std::move(value));
}

// Applies one record. Writing and replaying share this function, so a file
// always replays to the state its writer had.
auto Apply(SessionState& s, const json::Members& record) -> void {
  const auto type = json::Text(record, "type");
  if (type == "messages") {
    auto messages = json::Array(s.messages);
    const auto from = std::min<uint64_t>(json::UInt(json::Get(record, "from")),
                                         messages.size());
    auto next = std::vector<std::string>(messages.begin(),
                                         messages.begin() + from);
    for (auto& message : json::Array(json::Get(record, "messages", "[]")))
      next.push_back(std::move(message));
    const auto after = json::Encode(next);
    const auto parsed = ParseMessages(after);
    if (json::Bool(json::Get(record, "archive", "true"), true)) {
      const auto removed = RemovedMessages(ParseMessages(s.messages), parsed);
      if (!removed.empty()) s.archives.push_back(SerializeMessages(removed));
    }
    for (const auto& resource : agent::Resources(parsed))
      if (!resource.empty() && !std::ranges::contains(s.resources, resource))
        s.resources.push_back(resource);
    s.messages = after;
    s.updated = static_cast<int64_t>(json::UInt(json::Get(record, "updated")));
  } else if (type == "title") {
    s.title = json::Text(record, "title");
  } else if (type == "resource") {
    const auto project = json::Text(record, "project");
    if (!project.empty() && !std::ranges::contains(s.resources, project))
      s.resources.push_back(project);
  } else if (type == "turn") {
    auto turn = ReadTurn(record);
    const auto id = turn.id;
    Upsert(s.turns, std::move(turn),
           [&](const StoredTurn& row) { return row.id == id; });
  } else if (type == "receipt") {
    auto receipt = ReadReceipt(record);
    const auto id = receipt.id;
    Upsert(s.receipts, std::move(receipt),
           [&](const StoredReceipt& row) { return row.id == id; });
  } else if (type == "binding") {
    s.binding = ModelBinding{ProviderNamed(json::Text(record, "provider")),
                             json::Text(record, "model"),
                             json::Text(record, "effort"),
                             json::Bool(json::Get(record, "fast"))};
  } else if (type == "usage") {
    s.usage = json::Get(record, "usage", "{}");
  } else if (type == "counter") {
    s.counters[json::Text(record, "scope")] =
        static_cast<int64_t>(json::UInt(json::Get(record, "value")));
  } else if (type == "helper") {
    StoredHelper helper;
    helper.parent_call = json::Text(record, "parentCall");
    helper.task = json::UInt(json::Get(record, "task"));
    if (auto* old = s.Helper(helper.parent_call, helper.task)) {
      helper.messages = old->messages;
      helper.archive = old->archive;
    }
    helper.digest = json::Text(record, "digest");
    helper.result = json::Text(record, "result");
    helper.state = json::Text(record, "state");
    helper.spec = Bytes(record, "spec");
    helper.anchor = json::UInt(json::Get(record, "anchor"));
    const auto parent = helper.parent_call;
    const auto task = helper.task;
    Upsert(s.helpers, std::move(helper), [&](const StoredHelper& row) {
      return row.parent_call == parent && row.task == task;
    });
  } else if (type == "helperMessages") {
    auto* helper = const_cast<StoredHelper*>(
        s.Helper(json::Text(record, "parentCall"),
                 json::UInt(json::Get(record, "task"))));
    if (!helper) throw std::runtime_error("messages for an unknown helper");
    const auto saved = json::Get(record, "messages", "[]");
    auto archive = ParseMessages(helper->archive);
    const auto removed =
        Helpers::Displaced(ParseMessages(helper->messages), ParseMessages(saved));
    archive.insert(archive.end(), removed.begin(), removed.end());
    helper->archive = SerializeMessages(archive);
    helper->messages = saved;
  } else if (type == "delegation") {
    StoredDelegation delegation{json::Text(record, "parent"),
                                json::Text(record, "call"),
                                json::UInt(json::Get(record, "count")),
                                json::Text(record, "digest")};
    const auto parent = delegation.parent;
    const auto call = delegation.call;
    Upsert(s.delegations, std::move(delegation),
           [&](const StoredDelegation& row) {
             return row.parent == parent && row.call == call;
           });
  } else {
    throw std::runtime_error("unknown record type " + type);
  }
}

auto Header(const SessionState& s) -> std::string {
  return json::Encode(json::Members{{"type", Quote("conversation")},
                                    {"id", Quote(s.id)},
                                    {"project", Quote(s.project)},
                                    {"role", Quote(A::EnumNameConversationRole(s.role))},
                                    {"owner", Quote(s.owner)},
                                    {"created", Number(s.updated)}});
}

auto Append(const std::filesystem::path& path, std::string_view lines,
            bool sync) -> void {
  const int fd = ::open(path.c_str(),
                        O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0)
    throw Failure(FailureCode::persistence_failed,
                  "Cannot open " + path.filename().string() + ": " +
                      std::strerror(errno));
  size_t written = 0;
  while (written < lines.size()) {
    const auto n = ::write(fd, lines.data() + written, lines.size() - written);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) {
      const auto error = errno;
      ::close(fd);
      throw Failure(FailureCode::persistence_failed,
                    "Cannot write " + path.filename().string() + ": " +
                        std::strerror(error));
    }
    written += static_cast<size_t>(n);
  }
  const bool failed = sync && ::fsync(fd) != 0;
  ::close(fd);
  if (failed)
    throw Failure(FailureCode::persistence_failed,
                  "Cannot sync " + path.filename().string());
}

auto CheckNotLink(const std::filesystem::path& path) -> void {
  if (std::filesystem::is_symlink(std::filesystem::symlink_status(path)))
    throw Failure(FailureCode::invalid_request,
                  "Agent state must not be a symbolic link");
}
}  // namespace

auto SessionState::Turn(const std::string& turn) const -> const StoredTurn* {
  for (const auto& row : turns)
    if (row.id == turn) return &row;
  return nullptr;
}
auto SessionState::Receipt(const std::string& call) const
    -> const StoredReceipt* {
  for (const auto& row : receipts)
    if (row.id == call) return &row;
  return nullptr;
}
auto SessionState::Helper(const std::string& parent_call, uint64_t task) const
    -> const StoredHelper* {
  for (const auto& row : helpers)
    if (row.parent_call == parent_call && row.task == task) return &row;
  return nullptr;
}
auto SessionState::Delegation(const std::string& parent,
                              const std::string& call) const
    -> const StoredDelegation* {
  for (const auto& row : delegations)
    if (row.parent == parent && row.call == call) return &row;
  return nullptr;
}

struct ConversationStore::Session {
  std::filesystem::path path;
  SessionState state;
  std::vector<StoredEvent> events;
  uint64_t seq = 0;
  int depth = 0;
  std::vector<std::string> pending;

  // Replays the file. A last line without its newline is an append the
  // process did not finish; it is cut off. Any other unreadable line stops.
  auto Load() -> void {
    std::ifstream in(path, std::ios::binary);
    if (!in)
      throw Failure(FailureCode::unavailable,
                    "Cannot read " + path.filename().string());
    std::stringstream buffer;
    buffer << in.rdbuf();
    const auto data = buffer.str();
    state = {};
    events.clear();
    seq = 0;
    size_t start = 0;
    size_t line = 0;
    while (start < data.size()) {
      const auto end = data.find('\n', start);
      if (end == std::string::npos) {
        log::warn("Cutting an unfinished line from " + path.string());
        if (::truncate(path.c_str(), static_cast<off_t>(start)) != 0)
          throw Failure(FailureCode::persistence_failed,
                        "Cannot repair " + path.filename().string());
        break;
      }
      ++line;
      const auto raw = std::string_view(data).substr(start, end - start);
      start = end + 1;
      try {
        Replay(raw, line == 1);
      } catch (const Failure&) {
        throw;
      } catch (const std::exception& error) {
        throw Failure(FailureCode::unavailable,
                      "Conversation file " + path.filename().string() +
                          " is damaged at line " + std::to_string(line) + ": " +
                          error.what());
      }
    }
    if (line == 0)
      throw Failure(
          FailureCode::unavailable,
          "Conversation file " + path.filename().string() + " is empty");
  }
  auto Replay(std::string_view raw, bool first) -> void {
    if (first) {
      const auto header = json::Object(raw);
      if (json::Text(header, "type") != "conversation")
        throw std::runtime_error("the first line is not a conversation");
      state.id = json::Text(header, "id");
      state.project = json::Text(header, "project");
      state.role = host::EnumNamed(A::EnumValuesConversationRole(),
                                   A::EnumNameConversationRole,
                                   json::Text(header, "role"));
      state.owner = json::Text(header, "owner");
      state.updated =
          static_cast<int64_t>(json::UInt(json::Get(header, "created")));
      if (state.id + ".jsonl" != path.filename().string())
        throw std::runtime_error("the conversation ID does not match its file");
      return;
    }
    if (raw.starts_with('[')) {
      for (const auto& record : json::Array(raw)) ReplayRecord(record);
      return;
    }
    ReplayRecord(raw);
  }
  auto ReplayRecord(std::string_view raw) -> void {
    const auto record = json::Object(raw);
    if (json::Text(record, "type") == "event") {
      auto event = ParseEvent(json::Get(record, "event", "{}"));
      seq = json::UInt(json::Get(record, "seq"));
      events.push_back({seq, event.kind, flat::encode<A::Event>(event)});
      return;
    }
    Apply(state, record);
  }
  auto Write(std::string record) -> void {
    try {
      Apply(state, json::Object(record));
    } catch (const std::exception& error) {
      Restore();
      throw Failure(
          FailureCode::internal_error,
          std::string("Invalid conversation record: ") + error.what());
    }
    if (depth) {
      pending.push_back(std::move(record));
      return;
    }
    Flush({std::move(record)});
  }
  auto Flush(std::vector<std::string> records) -> void {
    if (records.empty()) return;
    auto line = records.size() == 1
                    ? std::move(records.front())
                    : json::Encode(records);
    line += '\n';
    try {
      Append(path, line, true);
    } catch (...) {
      Restore();
      throw;
    }
  }
  // Returns to what the file says, discarding unwritten changes.
  auto Restore() -> void {
    pending.clear();
    try {
      Load();
    } catch (const std::exception& error) {
      log::error("Cannot reload conversation " + path.string() + ": " +
                 error.what());
    }
  }
};

struct ConversationStore::Folder {
  std::filesystem::path path;  // the sessions folder
  std::optional<host::ProcessLock> lock;
  std::map<std::string, std::unique_ptr<Session>> sessions;
  // Files that cannot be read, by conversation ID. They stay as they are and
  // do not hide the folder's other conversations.
  std::map<std::string, std::string> damaged;

  auto Load() -> void {
    if (!std::filesystem::exists(path)) return;
    for (const auto& entry : std::filesystem::directory_iterator(path)) {
      if (entry.path().extension() != ".jsonl") continue;
      CheckNotLink(entry.path());
      auto session = std::make_unique<Session>();
      session->path = entry.path();
      try {
        session->Load();
      } catch (const Failure& failure) {
        log::error(failure.what());
        damaged.emplace(entry.path().stem().string(), failure.what());
        continue;
      }
      sessions.emplace(session->state.id, std::move(session));
    }
  }
  // A turn that was running when its writer stopped is interrupted. Only
  // after the folder's records are known to belong to it.
  auto Repair() -> void {
    for (auto& [id, session] : sessions)
      for (auto turn : session->state.turns)
        if (turn.state == "running") {
          turn.state = "interrupted";
          session->Write(TurnRecord(turn));
        }
  }
};

ConversationStore::Batch::Batch(ConversationStore& store, const std::string& id)
    : session_(&store.Get(id)) {
  ++session_->depth;
}
ConversationStore::Batch::~Batch() {
  if (done_) return;
  if (--session_->depth == 0) session_->Restore();
}
auto ConversationStore::Batch::Commit() -> void {
  done_ = true;
  if (--session_->depth != 0) return;
  session_->Flush(std::exchange(session_->pending, {}));
}

ConversationStore::ConversationStore(host::StateGate& g, ConversationHost h,
                                     std::filesystem::path home_folder,
                                     Scrub redact, IsRunning busy,
                                     std::string app)
    : gate(g),
      host_access(std::move(h)),
      home_sessions(std::move(home_folder)),
      scrub(std::move(redact)),
      is_running(std::move(busy)),
      application(std::move(app)) {}
ConversationStore::~ConversationStore() = default;

auto ConversationStore::OpenedPath(const std::string& project)
    -> std::optional<std::filesystem::path> {
  if (auto found = project_folders.find(project);
      found != project_folders.end())
    return found->second->path.parent_path();
  return std::nullopt;
}

auto ConversationStore::HomeFolder() -> Folder& {
  if (!home) {
    home = std::make_unique<Folder>();
    home->path = home_sessions;
    home->Load();
    home->Repair();
  }
  return *home;
}

auto ConversationStore::ProjectFolder(const std::string& project, bool create)
    -> Folder* {
  if (project.empty()) return &HomeFolder();
  const auto location = host_access.location(project);
  if (!location) {
    if (create)
      throw Failure(FailureCode::unavailable, "The project has no host folder");
    return nullptr;
  }
  const std::filesystem::path root = *location;
  if (!std::filesystem::is_directory(root)) {
    if (create)
      throw Failure(FailureCode::unavailable,
                    "The project folder is unavailable");
    return nullptr;
  }
  const auto state = std::filesystem::canonical(root) / ".tsugumi";
  const auto path = state / "sessions";
  if (auto found = project_folders.find(project);
      found != project_folders.end()) {
    if (found->second->path != path)
      throw Failure(FailureCode::conflict,
                    "This project identity is already open in another folder");
    return found->second.get();
  }
  if (!create && !std::filesystem::exists(path)) return nullptr;
  // Do not follow project-supplied links out of its state folder.
  for (const auto& entry : {state, path, state / "agent.lock"})
    CheckNotLink(entry);
  std::filesystem::create_directories(path);
  ::chmod(path.c_str(), 0700);
  // A newly registered identity can replace a folder whose old records were
  // open here. Release those before locking the current state.
  std::erase_if(project_folders, [&](const auto& entry) {
    if (entry.first == project || entry.second->path != path) return false;
    if (host_access.opened) host_access.opened(entry.first, std::nullopt);
    return true;
  });
  std::optional<host::LockHolder> holder;
  auto lock =
      host::ProcessLock::TryAcquire(state / "agent.lock", application, holder);
  if (!lock) throw host::ConversationLockFailure(std::move(holder));
  auto folder = std::make_unique<Folder>();
  folder->path = path;
  folder->lock.emplace(std::move(*lock));
  folder->Load();
  for (const auto& [id, session] : folder->sessions)
    if (session->state.project != project)
      throw Failure(
          FailureCode::conversation_identity_mismatch,
          "These conversation records belong to another project identity. "
          "Restore the matching .tsugumi folder from a backup. To start new "
          "conversations, close the project, move the sessions folder out of "
          ".tsugumi to preserve it, then reopen the project. No records were "
          "deleted.");
  folder->Repair();
  auto* result = folder.get();
  project_folders.emplace(project, std::move(folder));
  if (host_access.opened) host_access.opened(project, state);
  return result;
}

auto ConversationStore::Folders(const std::string& project)
    -> std::vector<Folder*> {
  if (!project.empty()) {
    if (auto* folder = ProjectFolder(project)) return {folder};
    return {};
  }
  std::vector<Folder*> result{&HomeFolder()};
  for (const auto& id : host_access.locations()) {
    try {
      if (auto* folder = ProjectFolder(id)) result.push_back(folder);
    } catch (const std::exception& error) {
      log::warn("Cannot open conversations for project " + id + ": " +
                error.what());
    }
  }
  return result;
}

auto ConversationStore::Find(const std::string& id) -> Session* {
  if (!crypto::is_operation_id(id)) return nullptr;
  const auto in = [&](Folder& folder) -> Session* {
    auto found = folder.sessions.find(id);
    return found == folder.sessions.end() ? nullptr : found->second.get();
  };
  if (auto* session = in(HomeFolder())) return session;
  for (const auto& [project, folder] : project_folders)
    if (auto* session = in(*folder)) return session;
  // Open only a project whose folder has this conversation's file.
  Session* result = nullptr;
  for (const auto& project : host_access.locations()) {
    if (project_folders.contains(project)) continue;
    const auto location = host_access.location(project);
    if (!location) continue;
    std::error_code error;
    if (!std::filesystem::exists(std::filesystem::path(*location) /
                                     ".tsugumi/sessions" / (id + ".jsonl"),
                                 error))
      continue;
    Folder* folder = nullptr;
    try {
      folder = ProjectFolder(project);
    } catch (const std::exception& failure) {
      // A locked or foreign project is reported only by a scoped request.
      log::warn("Cannot open conversations for project " + project + ": " +
                failure.what());
      continue;
    }
    auto* session = folder ? in(*folder) : nullptr;
    if (!session) continue;
    if (result)
      throw Failure(FailureCode::conflict,
                    "Conversation ID exists in multiple projects");
    result = session;
  }
  return result;
}

auto ConversationStore::Get(const std::string& id) -> Session& {
  if (auto* session = Find(id)) return *session;
  for (auto* folder : {home.get()})
    if (folder && folder->damaged.contains(id))
      throw Failure(FailureCode::unavailable, folder->damaged.at(id));
  for (const auto& [project, folder] : project_folders)
    if (folder->damaged.contains(id))
      throw Failure(FailureCode::unavailable, folder->damaged.at(id));
  throw Failure(FailureCode::not_found, "Conversation not found");
}

auto ConversationStore::Contains(const std::string& id) -> bool {
  return Find(id) != nullptr;
}

auto ConversationStore::State(const std::string& id) -> const SessionState& {
  return Get(id).state;
}

auto ConversationStore::Change(const std::string& id, std::string record)
    -> void {
  Get(id).Write(std::move(record));
}

auto ConversationStore::GetConversation(const std::string& id) -> Conversation {
  const auto& s = State(id);
  return {s.id, s.project, s.role, s.title, s.messages, s.updated};
}

auto ConversationStore::OwnConversation(const std::string& id, bool human)
    -> void {
  if (human) return;
  if (State(id).owner != "external")
    throw Failure(FailureCode::permission_denied,
                  "This conversation belongs to the user");
}

auto ConversationStore::Resources(const std::string& id)
    -> std::vector<std::string> {
  return State(id).resources;
}

auto ConversationStore::LastEventSeq(const std::string& id) -> uint64_t {
  return Get(id).seq;
}

auto ConversationStore::RememberResource(const std::string& id,
                                         const std::string& project) -> void {
  if (project.empty() || std::ranges::contains(State(id).resources, project))
    return;
  Change(id, json::Encode(json::Members{{"type", Quote("resource")},
                                        {"project", Quote(project)}}));
}

auto ConversationStore::SaveMessages(const std::string& id,
                                     const std::vector<Message>& messages,
                                     SaveMode mode) -> void {
  std::lock_guard lock(gate.mutex);
  auto& session = Get(id);
  if (auto found = presentation.find(id); found != presentation.end())
    found->second.dirty = true;
  // Write only what differs from the saved list: the common prefix stays.
  const auto previous = json::Array(session.state.messages);
  const auto next = json::Array(scrub(SerializeMessages(messages)));
  size_t from = 0;
  while (from < previous.size() && from < next.size() &&
         previous[from] == next[from])
    ++from;
  // Preparing a send expands the provisional request in place. Only runtime
  // replacements remove history that belongs in the archive.
  session.Write(json::Encode(json::Members{
      {"type", Quote("messages")},
      {"from", Number(from)},
      {"messages", json::Encode(std::vector(next.begin() + from, next.end()))},
      {"archive", Boolean(mode != SaveMode::PrepareSend)},
      {"updated", Number(static_cast<uint64_t>(Now()))}}));
}

auto ConversationStore::SetTitle(const std::string& id,
                                 const std::string& title) -> void {
  Change(id, json::Encode(json::Members{{"type", Quote("title")},
                                        {"title", Quote(title)}}));
}

auto ConversationStore::PutTurn(const std::string& id, const StoredTurn& turn)
    -> void {
  Change(id, TurnRecord(turn));
}

auto ConversationStore::PutReceipt(const std::string& id,
                                   const StoredReceipt& receipt) -> void {
  Change(id, ReceiptRecord(receipt));
}

auto ConversationStore::SetBinding(const std::string& id,
                                   const ModelBinding& binding) -> void {
  Change(id, json::Encode(json::Members{{"type", Quote("binding")},
                                        {"provider",
                                         Quote(Tsugumi::Service::EnumNameProviderId(
                                             binding.provider))},
                                        {"model", Quote(binding.model)},
                                        {"effort", Quote(binding.effort)},
                                        {"fast", Boolean(binding.fast)}}));
}

auto ConversationStore::SetUsage(const std::string& id,
                                 const std::string& usage) -> void {
  Change(id, json::Encode(json::Members{{"type", Quote("usage")},
                                        {"usage", usage}}));
}

auto ConversationStore::NextCall(const std::string& id,
                                 const std::string& scope) -> int64_t {
  const auto& counters = State(id).counters;
  const auto found = counters.find(scope);
  const int64_t current = found == counters.end() ? 0 : found->second;
  if (current == INT64_MAX)
    throw Failure(FailureCode::persistence_failed,
                  "Cannot allocate a tool call");
  Change(id, json::Encode(json::Members{
                 {"type", Quote("counter")},
                 {"scope", Quote(scope)},
                 {"value", Number(static_cast<uint64_t>(current + 1))}}));
  return current + 1;
}

auto ConversationStore::PutHelper(const std::string& id,
                                  const StoredHelper& helper) -> void {
  Change(id, json::Encode(json::Members{
                 {"type", Quote("helper")},
                 {"parentCall", Quote(helper.parent_call)},
                 {"task", Number(helper.task)},
                 {"digest", Quote(helper.digest)},
                 {"result", Quote(helper.result)},
                 {"state", Quote(helper.state)},
                 {"spec", Quote(crypto::base64(helper.spec))},
                 {"anchor", Number(helper.anchor)}}));
}

auto ConversationStore::SaveHelperMessages(const std::string& id,
                                           const std::string& parent_call,
                                           uint64_t task,
                                           const std::string& messages)
    -> void {
  Change(id, json::Encode(json::Members{{"type", Quote("helperMessages")},
                                        {"parentCall", Quote(parent_call)},
                                        {"task", Number(task)},
                                        {"messages", messages}}));
}

auto ConversationStore::PutDelegation(const std::string& id,
                                      const StoredDelegation& delegation)
    -> void {
  Change(id, json::Encode(json::Members{{"type", Quote("delegation")},
                                        {"parent", Quote(delegation.parent)},
                                        {"call", Quote(delegation.call)},
                                        {"count", Number(delegation.count)},
                                        {"digest", Quote(delegation.digest)}}));
}

auto ConversationStore::BuildConversation(const Conversation& c,
                                          std::string& streaming_id)
    -> A::ConversationT {
  auto& session = Get(c.id);
  const auto& s = session.state;
  A::ConversationT out;
  const auto redacted = scrub(c.messages);
  out.messages = wire::Messages(redacted);
  const auto is_summary = [](const auto& message) {
    return message->context_summary;
  };
  if (std::ranges::any_of(out.messages, is_summary)) {
    // Summary text belongs to the stored checkpoint.
    const auto append_summary = [&](const auto& messages) {
      for (const auto& message : messages | std::views::filter(is_summary)) {
        for (const auto& raw : json::Array(message->content_json)) {
          const auto block = json::Object(raw);
          if (json::Text(block, "type") == "text")
            out.summary += json::Text(block, "text");
        }
      }
    };
    if (redacted == c.messages)
      append_summary(out.messages);
    else
      append_summary(wire::Messages(c.messages));
    std::erase_if(out.messages, is_summary);
  }
  for (const auto& archived : s.archives)
    for (auto& message : wire::Messages(archived))
      if (!is_summary(message)) out.archive.push_back(std::move(message));
  const auto usage_json =
      s.usage.empty() ? R"({"inputTokens":0,"outputTokens":0})" : s.usage;
  std::string streaming;
  std::map<std::pair<std::string, uint32_t>, std::string> helper_streams;
  auto tail = session.events.begin();
  for (auto it = session.events.begin(); it != session.events.end(); ++it)
    if (it->kind == A::EventKind::checkpoint ||
        it->kind == A::EventKind::finished)
      tail = it + 1;
  for (auto it = tail; it != session.events.end(); ++it) {
    const auto stored = flat::decode<A::Event>(it->event).value();
    const auto* event = &stored;
    auto* text = &streaming;
    if (event->kind == A::EventKind::helper && event->event) {
      text = &helper_streams[{event->id, event->index}];
      event = event->event.get();
    }
    if (event->kind == A::EventKind::text)
      *text += event->text;
    else if (event->kind == A::EventKind::checkpoint ||
             event->kind == A::EventKind::discardText ||
             event->kind == A::EventKind::finished)
      text->clear();
  }
  for (const auto& helper : s.helpers) {
    auto row = std::make_unique<A::HelperT>();
    row->call_id = helper.parent_call;
    row->task = helper.task;
    row->messages = wire::Messages(helper.archive);
    for (auto& message : wire::Messages(helper.messages))
      row->messages.push_back(std::move(message));
    wire::AppendStreaming(row->messages,
                          helper_streams[{row->call_id, row->task}]);
    row->result_json = helper.result;
    if (row->result_json == "null") row->result_json.clear();
    row->state = host::EnumNamed(A::EnumValuesHelperState(),
                                 A::EnumNameHelperState, helper.state);
    auto spec = flat::decode<A::HelperTask>(helper.spec);
    if (!spec)
      throw Failure(FailureCode::internal_error, "Invalid stored helper task");
    row->spec = std::make_unique<A::HelperTaskT>(std::move(*spec));
    row->anchor = helper.anchor;
    out.helpers.push_back(std::move(row));
  }
  for (const auto& receipt : s.receipts) {
    auto row = std::make_unique<A::ToolRecordT>();
    row->id = receipt.id;
    row->name = "core";
    row->arguments_json = "{}";
    row->result_json = receipt.result;
    row->is_error = receipt.error;
    row->state = host::EnumNamed(A::EnumValuesToolState(),
                                 A::EnumNameToolState, receipt.state);
    out.tools.push_back(std::move(row));
  }
  for (const auto& approval : host_access.approvals(c.id)) {
    const auto* receipt = session.state.Receipt(approval.call);
    const auto output = receipt ? receipt->result : "";
    const bool error = receipt && receipt->error;
    const auto& state = approval.state;
    const auto outcome =
        state == "denied"    ? "Declined; nothing changed"
        : state == "pending" ? "Awaiting approval"
        : state == "stale"
            ? "Targets changed; nothing executed. A new approval is required"
        : output.empty() ? "Approved; execution outcome not yet recorded"
                         : "Approved; outcome: " + output;
    auto row = std::make_unique<A::ToolRecordT>();
    row->id = "approval:" + approval.call;
    row->name = "operation_approval";
    row->arguments_json = "{}";
    row->result_json = scrub(approval.preview + "\n" + outcome);
    row->is_error = state == "denied" || state == "stale" || error;
    row->state =
        state == "pending" ? A::ToolState::pending : A::ToolState::completed;
    out.tools.push_back(std::move(row));
  }
  if (!streaming.empty())
    streaming_id =
        ":" + std::to_string(out.archive.size() + out.messages.size()) + ":0";
  out.id = c.id;
  out.title = c.title;
  out.updated_at = c.updated;
  wire::AppendStreaming(out.messages, streaming);
  out.usage =
      std::make_unique<Tsugumi::Service::UsageT>(wire::Usage(usage_json));
  out.rows = Presentation(out);
  if (!is_running(c.id)) SettleStopped(out.rows);
  return out;
}

auto ConversationStore::PresentationState::MarkChanged(size_t index) -> void {
  changes.erase({row_sequences[index], index});
  changes.emplace(seq, index);
  row_sequences[index] = seq;
}

auto ConversationStore::RebuildPresentation(A::ConversationT& snapshot,
                                            const std::string& streaming_id,
                                            PresentationState& state,
                                            bool full_snapshot) -> void {
  state.streaming_row.reset();
  const auto old_count = state.rows.size();
  const auto count = snapshot.rows.size();
  if (old_count != count) {
    state.resized_at = state.seq;
    if (full_snapshot) state.snapshot_resize = true;
  }
  for (size_t i = count; i < old_count; ++i) {
    state.changes.erase({state.row_sequences[i], i});
    state.snapshot_changes.erase(i);
  }
  state.row_sequences.resize(count);
  for (size_t i = 0; i < count; ++i) {
    if (snapshot.rows[i]->id == streaming_id) state.streaming_row = i;
    if (i >= old_count || *state.rows[i] != *snapshot.rows[i]) {
      if (state.seq > state.baseline) state.MarkChanged(i);
      if (full_snapshot) state.snapshot_changes.insert(i);
    }
  }
  state.rows = std::move(snapshot.rows);
  state.dirty = false;
}

auto ConversationStore::ConversationData(const Conversation& c)
    -> A::ConversationT {
  std::string streaming_id;
  auto snapshot = BuildConversation(c, streaming_id);
  auto [it, inserted] = presentation.try_emplace(c.id);
  auto& state = it->second;
  if (inserted) state.seq = state.baseline = LastEventSeq(c.id);
  RebuildPresentation(snapshot, streaming_id, state, !inserted);
  snapshot.rows.reserve(state.rows.size());
  for (const auto& row : state.rows)
    snapshot.rows.push_back(std::make_unique<A::ChatRowT>(*row));
  return snapshot;
}

auto ConversationStore::Create(const A::ConversationCreateRequest& request,
                               bool human) -> Conversation {
  return GetConversation(Ensure(Text(request.conversation_id()),
                                Text(request.project_id()),
                                request.role(), human));
}

auto ConversationStore::Ensure(std::string id, const std::string& project,
                               A::ConversationRole role, bool human)
    -> std::string {
  if (id.empty()) {
    do {
      id = host_access.allocate_id();
    } while (Find(id));
  }
  if (!crypto::is_operation_id(id))
    throw Failure(FailureCode::invalid_request,
                  "Conversation ID must be a safe filename");
  if (!project.empty()) host_access.lookup(project);
  if (auto* existing = Find(id)) {
    if (!human && existing->state.owner != "external")
      throw Failure(FailureCode::permission_denied,
                    "This conversation belongs to the user");
    if (existing->state.project != project)
      throw Failure(FailureCode::conflict,
                    "A conversation belongs to its original project");
    return id;
  }
  auto* folder = ProjectFolder(project, true);
  std::filesystem::create_directories(folder->path);
  ::chmod(folder->path.c_str(), 0700);
  auto session = std::make_unique<Session>();
  session->path = folder->path / (id + ".jsonl");
  session->state.id = id;
  session->state.project = project;
  session->state.role = role;
  session->state.owner = human ? "user" : "external";
  session->state.updated = Now();
  const int fd = ::open(session->path.c_str(),
                        O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                        0600);
  if (fd < 0)
    throw Failure(FailureCode::persistence_failed,
                  "Cannot create the conversation file: " +
                      std::string(std::strerror(errno)));
  ::close(fd);
  Append(session->path, Header(session->state) + "\n", true);
  fs::fsync_dir(folder->path);
  folder->sessions.emplace(id, std::move(session));
  return id;
}

auto ConversationStore::List(const A::ConversationListRequest& request,
                             bool human) -> A::ConversationListT {
  const auto project = Text(request.project_id());
  A::ConversationListT result;
  for (auto* folder : Folders(project)) {
    for (const auto& [id, session] : folder->sessions) {
      const auto& s = session->state;
      if (!human && s.owner != "external") continue;
      auto row = std::make_unique<A::ConversationEntryT>();
      row->id = s.id;
      row->project_id = s.project;
      row->title = s.title;
      row->updated_at = s.updated;
      row->busy = is_running(s.id);
      result.conversations.push_back(std::move(row));
    }
  }
  std::stable_sort(result.conversations.begin(), result.conversations.end(),
                   [](const auto& a, const auto& b) {
                     return a->updated_at > b->updated_at;
                   });
  if (result.conversations.size() > 500) result.conversations.resize(500);
  return result;
}

auto ConversationStore::Delete(const std::string& id) -> void {
  if (is_running(id))
    throw Failure(FailureCode::busy,
                  "Cancel the conversation before deleting it");
  auto& session = Get(id);
  // Remove the host's records: provider choice, Skill catalog, decisions.
  host_access.forget(id);
  const auto path = session.path;
  if (std::error_code error; !std::filesystem::remove(path, error) && error)
    throw Failure(FailureCode::persistence_failed,
                  "Cannot delete the conversation file: " + error.message());
  fs::fsync_dir(path.parent_path());
  if (home) home->sessions.erase(id);
  for (auto& [project, folder] : project_folders) folder->sessions.erase(id);
  presentation.erase(id);
}

auto ConversationStore::Events(const A::EventsRequest& request, bool human)
    -> A::EventsPageT {
  const auto* p = &request;
  const auto id = p->conversation_id()->str();
  OwnConversation(id, human);
  auto& session = Get(id);
  A::EventsPageT result;
  result.next_seq = p->after_seq();
  result.busy = is_running(id);
  const auto limit = std::clamp(p->limit(), 1u, 1000u);
  auto it = std::ranges::upper_bound(session.events, p->after_seq(), {},
                                     &StoredEvent::seq);
  for (; it != session.events.end() && result.events.size() < limit; ++it) {
    result.next_seq = it->seq;
    auto event = std::make_unique<A::SequencedEventT>();
    event->seq = it->seq;
    event->event =
        std::make_unique<A::EventT>(flat::decode<A::Event>(it->event).value());
    result.events.push_back(std::move(event));
  }
  if (result.events.empty()) return result;

  auto [found, inserted] = presentation.try_emplace(id);
  auto& state = found->second;
  if (inserted || state.dirty) {
    if (inserted) state.seq = state.baseline = session.seq;
    std::string streaming_id;
    auto snapshot = BuildConversation(GetConversation(id), streaming_id);
    RebuildPresentation(snapshot, streaming_id, state, false);
  }

  const auto after = p->after_seq();
  const bool reset = after < state.baseline;
  auto change = state.changes.upper_bound({after, SIZE_MAX});
  if (!reset && change == state.changes.end() && state.resized_at <= after)
    return result;
  auto update = std::make_unique<A::PresentationUpdateT>();
  update->row_count = static_cast<uint32_t>(state.rows.size());
  update->reset = reset;
  update->seq = state.seq;
  const auto append = [&](size_t index) {
    auto row = std::make_unique<A::ChatRowUpdateT>();
    row->index = static_cast<uint32_t>(index);
    row->row = std::make_unique<A::ChatRowT>(*state.rows[index]);
    update->rows.push_back(std::move(row));
  };
  if (reset) {
    for (size_t i = 0; i < state.rows.size(); ++i) append(i);
  } else {
    for (; change != state.changes.end(); ++change) append(change->second);
    std::ranges::sort(update->rows, {}, &A::ChatRowUpdateT::index);
  }
  result.presentation = std::move(update);
  return result;
}

// Events are presentation: they are appended without waiting for the disk.
// The next durable record syncs them too.
auto ConversationStore::RecordEvent(const std::string& id,
                                    const A::EventT& event) -> void {
  if (id.empty()) return;
  auto& session = Get(id);
  const auto seq = session.seq + 1;
  Append(session.path,
         json::Encode(json::Members{{"type", Quote("event")},
                                    {"seq", Number(seq)},
                                    {"event", EventJson(event)}}) +
             "\n",
         false);
  session.seq = seq;
  session.events.push_back({seq, event.kind, flat::encode<A::Event>(event)});
  const auto found = presentation.find(id);
  if (found == presentation.end()) return;
  auto& state = found->second;
  state.seq = seq;
  for (const auto index : state.snapshot_changes) state.MarkChanged(index);
  state.snapshot_changes.clear();
  if (std::exchange(state.snapshot_resize, false)) state.resized_at = state.seq;
  if (state.dirty) return;
  const auto kind = event.kind;
  if (kind == A::EventKind::text) {
    const auto& text = event.text;
    if (text.empty()) return;
    if (state.streaming_row) {
      state.rows[*state.streaming_row]->text += text;
      state.MarkChanged(*state.streaming_row);
    } else {
      state.dirty = true;
    }
  } else if (kind != A::EventKind::toolInput) {
    state.dirty = true;
  }
}
}  // namespace tsugumi::agent
