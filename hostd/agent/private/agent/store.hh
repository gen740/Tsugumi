#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "agent/provider.hh"
#include "host/process_lock.hh"
#include "host/state_gate.hh"
#include "tsugumi/protocol/agent_generated.h"
#include "tsugumi/util/fs.hh"

namespace tsugumi::agent {
// One conversation's records. Each conversation is one append-only JSONL file
// (sessions/<id>.jsonl). Opening it replays every line; the state below is
// that replay. See docs/design/Agent.md#conversation-files.
struct StoredTurn {
  std::string id;
  std::string digest;
  // running, interrupted, finished, cancelled or failed.
  std::string state;
  int64_t action = 0;
  // The operation in progress, for presentation: {"kind","id","name",...}.
  std::string operation = "{}";
  // A send whose input is not yet prepared (an Agent Message frame).
  std::optional<std::string> frame;
  std::optional<uint64_t> message_index;
  std::optional<std::string> approval_digest;
};
// A tool call the host executed for this conversation. "sent" is written
// before the operation is dispatched; a receipt that stays "sent" has an
// unknown outcome and is never dispatched again on its own.
struct StoredReceipt {
  std::string id;
  std::string digest;
  std::string state;  // sent or completed
  std::string result;
  bool error = false;
  std::string project;
  std::string operation;
};
struct StoredHelper {
  std::string parent_call;
  uint64_t task = 0;
  std::string digest;
  std::string messages = "[]";
  std::string result;
  std::string state;  // running, interrupted or completed
  std::string spec;   // HelperTask flatbuffer
  uint64_t anchor = 0;
  std::string archive = "[]";
};
struct StoredDelegation {
  std::string parent;
  std::string call;
  uint64_t count = 0;
  std::string digest;
};
struct ModelBinding {
  Tsugumi::Service::ProviderId provider{};
  std::string model;
  std::string effort;
  bool fast = false;
};
struct StoredEvent {
  uint64_t seq = 0;
  Tsugumi::Agent::EventKind kind{};
  std::string event;  // Agent Event flatbuffer
};
struct SessionState {
  std::string id;
  std::string project;
  Tsugumi::Agent::ConversationRole role{};  // stored by name
  std::string title;
  std::string owner;  // user or external
  std::string messages = "[]";
  int64_t updated = 0;
  std::vector<std::string> archives;  // serialized message arrays
  std::string usage;                  // JSON object, or empty
  std::vector<std::string> resources;
  std::vector<StoredTurn> turns;
  std::vector<StoredReceipt> receipts;
  std::optional<ModelBinding> binding;
  std::vector<StoredHelper> helpers;
  std::vector<StoredDelegation> delegations;
  std::map<std::string, int64_t> counters;

  auto Turn(const std::string& turn) const -> const StoredTurn*;
  auto Receipt(const std::string& call) const -> const StoredReceipt*;
  auto Helper(const std::string& parent_call, uint64_t task) const
      -> const StoredHelper*;
  auto Delegation(const std::string& parent, const std::string& call) const
      -> const StoredDelegation*;
};

// What the conversation store needs from the host: where each registered
// project's folder is, conversation IDs, the host's approvals for a
// conversation, and removing the host's records of a deleted conversation.
struct ConversationHost {
  struct Approval {
    std::string call;
    std::string preview;  // what was asked, for presentation
    std::string state;    // pending, allowed, applying, consumed, denied, stale
  };
  std::function<std::optional<std::string>(const std::string&)> location;
  std::function<std::vector<std::string>()> locations;
  // Throws when the project is not registered.
  std::function<void(const std::string&)> lookup;
  std::function<std::string()> allocate_id;
  std::function<std::vector<Approval>(const std::string&)> approvals;
  std::function<void(const std::string&)> forget;
  // A project's records were opened at this .tsugumi folder, or closed
  // (nullopt). The host keeps one identity per folder.
  std::function<void(const std::string&,
                     const std::optional<std::filesystem::path>&)>
      opened = {};
};

// Owns the conversation files and the project locks. Home conversations are
// in the host's sessions folder; project conversations are in the project's
// .tsugumi/sessions folder, under .tsugumi/agent.lock. Callers hold the gate.
struct ConversationStore {
  enum class SaveMode { Checkpoint, PrepareSend };
  struct Conversation {
    std::string id;
    std::string project;
    Tsugumi::Agent::ConversationRole role{};
    std::string title;
    std::string messages;
    int64_t updated = 0;
  };
  struct Session;

  using Scrub = std::function<std::string(std::string)>;
  using IsRunning = std::function<bool(const std::string&)>;
  // home_sessions: the folder of Home conversations.
  ConversationStore(host::StateGate& gate, ConversationHost host,
                    std::filesystem::path home_sessions, Scrub scrub,
                    IsRunning is_running,
                    std::string application = "tsugumi-hostd");
  ~ConversationStore();
  auto OpenedPath(const std::string& project)
      -> std::optional<std::filesystem::path>;
  // Whether the conversation exists. Opens its project's records.
  auto Contains(const std::string& id) -> bool;
  auto State(const std::string& id) -> const SessionState&;
  auto GetConversation(const std::string& id) -> Conversation;
  auto OwnConversation(const std::string& id, bool human) -> void;
  auto Resources(const std::string& id) -> std::vector<std::string>;
  auto LastEventSeq(const std::string& id) -> uint64_t;

  // Groups the changes to one conversation into one line, so a crash keeps
  // all of them or none. Nested batches join the outermost one. A batch that
  // is not committed restores the state it began with.
  class Batch {
   public:
    Batch(ConversationStore& store, const std::string& id);
    Batch(const Batch&) = delete;
    Batch& operator=(const Batch&) = delete;
    ~Batch();
    auto Commit() -> void;

   private:
    Session* session_;
    bool done_ = false;
  };

  auto RememberResource(const std::string& id, const std::string& project)
      -> void;
  auto SaveMessages(const std::string& id, const std::vector<Message>& messages,
                    SaveMode mode = SaveMode::Checkpoint) -> void;
  auto SetTitle(const std::string& id, const std::string& title) -> void;
  auto PutTurn(const std::string& id, const StoredTurn& turn) -> void;
  auto PutReceipt(const std::string& id, const StoredReceipt& receipt) -> void;
  auto SetBinding(const std::string& id, const ModelBinding& binding) -> void;
  auto SetUsage(const std::string& id, const std::string& usage) -> void;
  // The next value of a call ID sequence, starting at 1.
  auto NextCall(const std::string& id, const std::string& scope) -> int64_t;
  // Records a helper's fields other than its messages and archive.
  auto PutHelper(const std::string& id, const StoredHelper& helper) -> void;
  // Replaces a helper's messages; displaced originals join its archive.
  auto SaveHelperMessages(const std::string& id, const std::string& parent_call,
                          uint64_t task, const std::string& messages) -> void;
  auto PutDelegation(const std::string& id, const StoredDelegation& delegation)
      -> void;

  auto ConversationData(const Conversation& conversation)
      -> Tsugumi::Agent::ConversationT;
  auto Ensure(std::string id, const std::string& project,
              Tsugumi::Agent::ConversationRole role, bool human) -> std::string;
  auto Create(const Tsugumi::Agent::ConversationCreateRequest& request,
              bool human) -> Conversation;
  auto List(const Tsugumi::Agent::ConversationListRequest& request, bool human)
      -> Tsugumi::Agent::ConversationListT;
  auto Delete(const std::string& id) -> void;
  auto Events(const Tsugumi::Agent::EventsRequest& request, bool human)
      -> Tsugumi::Agent::EventsPageT;
  auto RecordEvent(const std::string& id, const Tsugumi::Agent::EventT& event)
      -> void;

  struct PresentationState {
    std::vector<std::unique_ptr<Tsugumi::Agent::ChatRowT>> rows;
    std::optional<size_t> streaming_row;
    std::vector<uint64_t> row_sequences;
    std::set<std::pair<uint64_t, size_t>> changes;
    uint64_t baseline = 0;
    uint64_t seq = 0;
    uint64_t resized_at = 0;
    bool dirty = false;
    // Full snapshots can observe a persisted write before its event arrives.
    std::set<size_t> snapshot_changes;
    bool snapshot_resize = false;

    auto MarkChanged(size_t index) -> void;
  };
  auto BuildConversation(const Conversation& conversation,
                         std::string& streaming_id)
      -> Tsugumi::Agent::ConversationT;
  auto RebuildPresentation(Tsugumi::Agent::ConversationT& snapshot,
                           const std::string& streaming_id,
                           PresentationState& state, bool full_snapshot)
      -> void;
  std::map<std::string, PresentationState> presentation;
  host::StateGate& gate;
  ConversationHost host_access;
  std::filesystem::path home_sessions;
  Scrub scrub;
  IsRunning is_running;
  std::string application;

 private:
  struct Folder;
  auto HomeFolder() -> Folder&;
  auto ProjectFolder(const std::string& project, bool create = false)
      -> Folder*;
  auto Folders(const std::string& project = {}) -> std::vector<Folder*>;
  auto Find(const std::string& id) -> Session*;
  auto Get(const std::string& id) -> Session&;
  auto Change(const std::string& id, std::string record) -> void;

  std::unique_ptr<Folder> home;
  std::map<std::string, std::unique_ptr<Folder>> project_folders;
};
}  // namespace tsugumi::agent
