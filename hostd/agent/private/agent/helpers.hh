#pragma once

#include "tsugumi/protocol/agent_generated.h"

#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "agent/provider.hh"
#include "host/state_gate.hh"
#include "tsugumi/protocol/agent_generated.h"

namespace tsugumi::host {
class Settings;
}
namespace tsugumi::agent {
struct ConversationStore;
struct ProviderHost;
struct ToolDispatch;
struct Turns;
struct Helpers {
  struct Dependencies {
    std::function<std::string(std::string)> scrub;
    std::function<std::vector<std::string>()> redaction_strings;
    std::function<void(const std::string&, Tsugumi::Agent::EventT)> event;
    // The person's setting that allows helpers without Card sets.
    std::function<bool()> allow_unscoped = [] { return false; };
  };
  Helpers(host::StateGate& gate, ConversationStore& conversations,
          ProviderHost& providers, ToolDispatch& tools, Turns& turns,
          Dependencies dependencies);
  static auto LastAnswer(const std::vector<Message>& messages) -> Message;
  static auto HelperResult(const std::string& output,
                           const std::string& conversation,
                           const std::string& call, size_t task) -> std::string;
  // Original messages displaced by a checkpoint, excluding model summaries.
  static auto Displaced(const std::vector<Message>& previous,
                        const std::vector<Message>& saved)
      -> std::vector<Message>;
  // direct: the person started this helper with a scoped Skill.
  auto RunHelper(const std::string& conversation,
                 const std::string& parent_call, size_t index,
                 const Tsugumi::Agent::HelperTaskT& task, std::stop_token stop,
                 bool direct = false) -> std::string;

  std::recursive_mutex& mutex;
  ConversationStore* conversations;
  ProviderHost* providers;
  ToolDispatch* tools;
  Turns* turns;
  Dependencies dependencies;
  std::map<std::tuple<std::string, std::string, size_t>,
           std::weak_ptr<std::mutex>>
      helper_gates;
};
}  // namespace tsugumi::agent
