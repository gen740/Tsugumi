#pragma once

#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <stop_token>

#include "agent/tools.hh"

namespace tsugumi::agent {
// External clients own their conversations. The host keeps approval receipts,
// scoped ownership and a bounded activity stream for the project UI.
struct ToolDispatch {
  Tools& tools;
  std::function<std::string(std::string)> scrub;
  std::function<void(const std::string&, Tsugumi::Agent::EventT)> event;

  auto Handle(const RequestIn& request, bool human,
              std::unique_lock<std::recursive_mutex>& lock) -> std::string;
  void Record(const std::string& session, Tsugumi::Agent::EventT event);
  void StopProjectCalls(const std::string& project);

 private:
  struct Active {
    std::string project;
    std::stop_source stop;
  };
  std::map<std::pair<std::string, std::string>, Active> active_;
  struct Activity {
    std::string session;
    Tsugumi::Agent::SequencedEventT item;
  };
  std::deque<Activity> recent_;
  uint64_t sequence_ = 0;

 public:
  ToolDispatch(Tools& executor, decltype(scrub) clean, decltype(event) publish)
      : tools(executor), scrub(std::move(clean)), event(std::move(publish)) {}
};
}  // namespace tsugumi::agent
