// A local desktop view owns a pair of pipes. Host events invalidate the
// view. Only an explicit reply on its input can answer the displayed call.
// The external Agent and MCP interfaces never use this connection.
#include "desktop_events.hh"

#include <iostream>
#include <mutex>

#include "rpc.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::cli {
namespace {
namespace A = Tsugumi::Agent;
namespace H = Tsugumi::Host;
namespace C = tsugumi::client;
using flatbuffers::GetString;

void Send(const json::Members& value) {
  static std::mutex output;
  std::lock_guard lock(output);
  std::cout << json::Encode(value) << std::endl;
}

void Observe(C::Connection& connection) {
  connection.OnClosed([](C::Error) { Send({{"offline", "true"}}); });
  connection.OnEvent([](C::Bytes bytes) {
    flatbuffers::Verifier verifier(bytes.data(), bytes.size());
    if (!H::VerifyMessageBuffer(verifier)) return;
    const auto* event = H::GetMessage(bytes.data())->payload_as_Event();
    if (!event) return;
    if (event->value_as_ConversationChanged())
      Send({{"changed", "true"}});
  });
}

auto Pending(C::Connection& agent, const std::string& project,
             const std::string& displayed) -> json::Members {
  A::DecisionListRequestT list;
  list.pending_only = true;
  json::Members next;
  do {
    auto page = AgentCall<A::DecisionList>(agent, list);
    if (auto entries = page.view->decisions()) {
      for (auto* item : *entries) {
        if (GetString(item->project_path()) != project ||
            item->state() != A::DecisionState::pending)
          continue;
        // New arrivals must not replace the operation under the pointer.
        const auto id = GetString(item->id());
        if (!next.empty() && id != displayed) continue;
        std::vector<std::string> asked;
        if (item->asked())
          for (auto* line : *item->asked())
            asked.push_back(json::Quote(line->string_view()));
        next = {{"id", json::Quote(id)},
                {"call_id", json::Quote(GetString(item->call_id()))},
                {"conversation_id",
                 json::Quote(GetString(item->conversation_id()))},
                {"asked", json::Encode(asked)}};
        if (displayed.empty() || id == displayed) return next;
      }
    }
    list.cursor = page.view->next_cursor();
  } while (list.cursor);
  return next;
}

void Decisions(const Launch& launch, const std::string& project) {
  std::unique_ptr<C::Connection> host, agent;
  std::string displayed, line;
  while (std::getline(std::cin, line)) {
    const auto input = json::Object(line);
    if (!host) {
      auto ready = RunningHost(launch);
      if (!ready) {
        Send({{"asleep", "true"}});
        continue;
      }
      host = ConnectUserHost(*ready);
      Observe(*host);
      agent = ConnectAgent(*ready, true);
      agent->OnClosed([](C::Error) { Send({{"offline", "true"}}); });
    }
    if (input.contains("allow")) {
      const auto id = json::Text(input, "id");
      if (id.empty() || id != displayed)
        throw std::runtime_error("Decision changed");
      A::DecisionResolveRequestT reply;
      reply.request_id = id;
      reply.allow = input.at("allow") == "true";
      AgentCall<Tsugumi::Service::Acknowledgement>(*agent, std::move(reply));
      displayed.clear();
    }
    auto pending = Pending(*agent, project, displayed);
    displayed = json::Text(pending, "id");
    Send({{"decision", json::Encode(pending)}});
  }
}

}  // namespace

void DesktopEvents(const Launch& launch, const std::string& project) {
  Decisions(launch, project);
}
}  // namespace tsugumi::cli
