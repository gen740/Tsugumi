#pragma once

#include "tsugumi/protocol/agent_generated.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "agent/provider.hh"
#include "agent/runtime.hh"
#include "agent/store.hh"
#include "tsugumi/protocol/host_generated.h"
#include "tsugumi/util/sqlite.hh"
#include "agent/thought_schedule.hh"
#include "host/agent_exclude.hh"
#include "host/state_gate.hh"
#include "tsugumi/rpc/transport.hh"
#include "tsugumi/util/locked.hh"

namespace tsugumi::host {
class Settings;
}
namespace tsugumi::agent {
struct ProviderHost;
// What turns need from the host besides models: where a conversation's Skills
// are and whether they are trusted, the person's attached folders, and the
// conversation's run-wake setting.
struct TurnHost {
  struct SkillSources {
    std::string path;  // the project folder, or empty
    std::vector<std::string> folders;
    bool trusted = false;
  };
  std::function<SkillSources(const std::string& conversation,
                             const std::string& project)>
      skill_sources;
  std::function<bool(const std::string& path)> project_trusted;
  // An attached folder's ID by its path, and its path by its ID.
  std::function<std::optional<std::string>(const std::string& project,
                                           const std::string& path)>
      folder_id;
  std::function<std::optional<std::string>(const std::string& project,
                                           const std::string& id)>
      folder_path;
  std::function<bool(const std::string&)> run_wake;
  std::function<void(const std::string&, bool)> set_run_wake;
};
struct Turns {
  using Conversation = ConversationStore::Conversation;
  struct Dependencies {
    std::function<std::string(std::string)> scrub;
    std::function<void(const std::string&, Tsugumi::Agent::EventT)> event;
    std::function<RuntimeHooks(const std::string&)> hooks;
    std::function<std::vector<ToolSpec>(bool)> specs;
    std::function<std::string(const std::string&, const std::string&, size_t,
                              const Tsugumi::Agent::HelperTaskT&,
                              std::stop_token, bool)>
        run_helper;
    std::function<void(const std::string&)> cancel_file_tools;
    std::function<host::AgentExclude(const std::string&, std::stop_token)>
        exclusions = {};
    // After a turn's final state is durable and it no longer runs.
    std::function<void(const std::string&)> turn_ended = {};
  };
  Turns(host::StateGate& gate, TurnHost host, ConversationStore& conversations,
        ProviderHost& providers, std::stop_source& shutdown, bool& stopping,
        Dependencies dependencies);
  static auto System(bool guide = false) -> std::string;
  auto ThoughtsFor(const std::string& id) -> std::shared_ptr<ThoughtSchedule>;
  auto ScrubSend(const std::string& frame) -> std::string;
  auto RecordOperation(const std::string& id,
                       Tsugumi::Agent::OperationKind kind,
                       const std::string& call = {},
                       const std::string& name = {},
                       const std::string& arguments = {}) -> void;
  auto ConversationResult(uint64_t request_id, const Conversation& c)
      -> std::string;
  auto Summarize(const ProviderConfig& config, const std::string& instruction,
                 std::vector<Message> messages) -> std::string;
  auto SkillContent(const std::string& id,
                    const std::vector<std::string>& names,
                    std::stop_token stop) -> ContentBlock;
  auto SkillCatalog(const Conversation& conversation)
      -> std::pair<std::string, Tsugumi::Host::SkillsListT>;
  auto ScopedSkillTask(const Tsugumi::Agent::ConversationSendRequest* request,
                       const Conversation& conversation)
      -> std::optional<Tsugumi::Agent::HelperTaskT>;
  auto PrepareSend(const Tsugumi::Agent::ConversationSendRequest* request,
                   std::stop_token stop) -> ContentBlock;
  auto Start(bool human, const std::string& id, const std::string& turn,
             const std::string& text,
             Tsugumi::Agent::Action action = Tsugumi::Agent::Action::Resume,
             std::string pending_frame = {}, const std::string& display = {},
             const std::string& note = {},
             const std::string& focus = {}) -> void;
  // Whether runs the Agent started bring this conversation back (default on).
  auto RunWake(const std::string& id) -> bool;
  auto SetRunWake(const std::string& id, bool on) -> void;
  auto SummaryReply(uint64_t id, std::string_view raw) -> std::string;
  // Record the context the conversation's latest request sent and the
  // model's window. A helper's requests do not change it.
  auto SetContext(const std::string& conversation, uint64_t tokens,
                  uint64_t window_tokens) -> void;
  auto Handle(const RequestIn& request, bool human,
              std::unique_lock<std::recursive_mutex>& lock) -> std::string;

  std::recursive_mutex& mutex;
  TurnHost host_access;
  ConversationStore* conversations;
  ProviderHost* providers;
  std::stop_source& shutdown;
  bool& stopping;
  Dependencies dependencies;
  struct Job {
    std::string project;
    std::shared_ptr<std::jthread> worker;
    // Stops the worker when the Agent shuts down.
    std::shared_ptr<std::stop_callback<std::function<void()>>> on_shutdown;
  };
  std::map<std::string, Job> jobs;
  std::set<std::string> running;
  std::map<std::string, std::shared_ptr<ContextUsage>> context_usage;
  std::map<std::string, std::shared_ptr<ThoughtSchedule>> thoughts;
  std::map<std::string, std::shared_ptr<std::jthread>> test_thoughts;
  auto StartTestThoughts(const std::string& id) -> void;

 private:
  struct PreparationState {
    const TurnHost& host;
    ConversationStore& conversations;
  };
  Locked<PreparationState> preparation;
};
}  // namespace tsugumi::agent
