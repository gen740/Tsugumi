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
struct Providers;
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
  Turns(host::StateGate& gate, sql::Db& db, ConversationStore& conversations,
        Providers& providers, host::Settings& settings,
        std::stop_source& shutdown, bool& stopping,
        Dependencies dependencies);
  static auto System(bool guide = false) -> std::string;
  auto ThoughtsFor(const std::string& id) -> std::shared_ptr<ThoughtSchedule>;
  auto ScrubSend(const std::string& frame) -> std::string;
  auto RecordOperation(const std::string& id, const std::string& kind,
                       const std::string& call = {},
                       const std::string& name = {},
                       const std::string& arguments = {}) -> void;
  auto ConversationResult(uint64_t request_id, const Conversation& c)
      -> std::string;
  auto Summarize(const ProviderConfig& config, const std::string& instruction,
                 std::vector<Message> messages) -> std::string;
  auto SkillContent(const std::string& id,
                    const std::vector<std::string>& names, bool automatic,
                    std::stop_token stop,
                    std::string* trusted_project = nullptr) -> ContentBlock;
  auto SkillCatalog(const Conversation& conversation)
      -> std::pair<std::string, Tsugumi::Host::SkillsListT>;
  auto AutomaticSkills(const std::string& id, std::stop_token stop,
                       RuntimeHooks& hooks) -> std::string;
  auto ScopedSkillTask(const Tsugumi::Agent::ConversationSendRequest* request,
                       const Conversation& conversation)
      -> std::optional<Tsugumi::Agent::HelperTaskT>;
  auto PrepareSend(const Tsugumi::Agent::ConversationSendRequest* request,
                   std::stop_token stop) -> ContentBlock;
  auto Start(bool human, const std::string& id, const std::string& turn,
             const std::string& text,
             Tsugumi::Agent::Action action = Tsugumi::Agent::Action::Resume,
             std::string pending_frame = {}, const std::string& display = {},
             const std::string& note = {}) -> void;
  // Whether runs the Agent started bring this conversation back (default on).
  auto RunWake(const std::string& id) -> bool;
  auto SetRunWake(const std::string& id, bool on) -> void;
  auto SummaryReply(uint64_t id, std::string_view raw) -> std::string;
  auto AddUsage(const std::string& conversation, const Usage& usage) -> void;
  auto Handle(const RequestIn& request, bool human,
              std::unique_lock<std::recursive_mutex>& lock) -> std::string;

  std::recursive_mutex& mutex;
  sql::Db& db;
  ConversationStore* conversations;
  Providers* providers;
  host::Settings* host_settings;
  std::stop_source& shutdown;
  bool& stopping;
  Dependencies dependencies;
  struct Job {
    std::string project;
    std::shared_ptr<std::jthread> worker;
  };
  std::map<std::string, Job> jobs;
  std::set<std::string> running;
  std::map<std::string, std::shared_ptr<ContextUsage>> context_usage;
  std::map<std::string, std::shared_ptr<ThoughtSchedule>> thoughts;

 private:
  struct PreparationState {
    sql::Db& db;
    ConversationStore& conversations;
  };
  Locked<PreparationState> preparation;
};
}  // namespace tsugumi::agent
