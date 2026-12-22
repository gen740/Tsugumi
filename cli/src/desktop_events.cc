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

void Observe(C::Connection& connection, bool decisions) {
  connection.OnClosed([](C::Error) { Send({{"offline", "true"}}); });
  connection.OnEvent([decisions](C::Bytes bytes) {
    flatbuffers::Verifier verifier(bytes.data(), bytes.size());
    if (!H::VerifyMessageBuffer(verifier)) return;
    const auto* event = H::GetMessage(bytes.data())->payload_as_Event();
    if (!event) return;
    const auto* sign_in = event->value_as_SignInChanged();
    if (decisions ? event->value_as_ConversationChanged() != nullptr
                  : sign_in && sign_in->profile()->string_view() == "desktop")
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
      Observe(*host, true);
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

auto Account(C::Connection& host, H::SignInAction action,
             const std::string& client, const std::string& attempt) {
  H::SignInActionRequestT request;
  request.profile = "desktop";
  request.action = action;
  request.client_id = client;
  request.attempt_id = attempt;
  return HostCall<H::SignInStatus>(host, std::move(request));
}

// Return only the provider name and the revision used for the next edit.
auto Provider(C::Connection& host, const json::Members& input)
    -> json::Members {
  auto result = [&]() -> Reply<H::Settings> {
    if (json::Text(input, "action") != "provider") {
      H::SettingsGetRequestT read;
      read.profile = "desktop";
      return HostCall<H::Settings>(host, std::move(read));
    }
    H::SettingsUpdateRequestT update;
    update.profile = "desktop";
    update.revision = json::String(input.at("revision"));
    H::StructuredValueT value;
    value.kind = H::ValueKind::String;
    value.text = json::String(input.at("provider"));
    if (value.text == "chatgpt") {
      update.chatgpt_account = std::make_unique<H::ExpectedAccountT>();
      update.chatgpt_account->profile = update.profile;
      update.chatgpt_account->client_id = json::String(input.at("client_id"));
    }
    auto setting = std::make_unique<H::SettingT>();
    setting->key = "agent.provider";
    const auto encoded = flat::encode<H::StructuredValue>(value);
    setting->value.assign(encoded.begin(), encoded.end());
    update.changes.push_back(std::move(setting));
    return HostCall<H::Settings>(host, std::move(update));
  }();
  std::string provider;
  if (auto* values = result.view->values())
    for (auto* item : *values) {
      if (item->key()->string_view() != "agent.provider") continue;
      const auto* v = item->value();
      const auto decoded = flat::decode<H::StructuredValue>(
          {reinterpret_cast<const char*>(v->Data()), v->size()});
      if (decoded) provider = decoded->text;
    }
  return {{"provider", json::Quote(provider)},
          {"revision", json::Quote(result.view->revision()->string_view())}};
}

void Status(const H::SignInStatus& status, const json::Members& provider) {
  std::vector<std::string> accounts;
  if (status.accounts())
    for (auto* a : *status.accounts()) {
      accounts.push_back(json::Encode(json::Members{
          {"client_id", json::Quote(a->client_id()->string_view())},
          {"email", json::Quote(GetString(a->email()))},
          {"signed_in", a->signed_in() ? "true" : "false"},
          {"plan_enabled", a->plan_enabled() ? "true" : "false"},
          {"active", a->active() ? "true" : "false"}}));
    }
  Send({{"provider", provider.at("provider")},
        {"revision", provider.at("revision")},
        {"accounts", json::Encode(accounts)},
        {"state", json::Quote(H::EnumNameSignInState(status.state()))},
        {"client_id", json::Quote(GetString(status.client_id()))},
        {"plan_enabled", status.plan_enabled() ? "true" : "false"},
        {"welcome", json::Quote(GetString(status.welcome()))},
        {"revoked", status.revoked() ? "true" : "false"}});
}

void SignIn(const Launch& launch) {
  auto host = ConnectUserHost(EnsureHost(launch));
  Observe(*host, false);
  std::string attempt, line;
  auto cancel = [&] {
    if (!attempt.empty()) {
      Account(*host, H::SignInAction::cancel, {}, attempt);
      attempt.clear();
    }
  };
  try {
    while (std::getline(std::cin, line)) {
      const auto input = json::Object(line);
      const auto action = json::Text(input, "action");
      const auto client = json::Text(input, "client_id");
      const auto provider = Provider(*host, input);
      if (action == "begin") {
        H::SignInBeginRequestT request;
        request.profile = "desktop";
        request.client_id = client;
        request.consent = json::Bool(json::Get(input, "consent"));
        request.replace_pending = true;
        const auto started =
            HostCall<H::SignInBegin>(*host, std::move(request));
        attempt = started.view->attempt_id()->str();
        Send({{"url", json::Quote(started.view->url()->string_view())}});
      } else if (action == "cancel") {
        cancel();
      } else if (!action.empty() && action != "provider") {
        H::SignInAction op;
        if (action == "select")
          op = H::SignInAction::select;
        else if (action == "signout")
          op = H::SignInAction::signout;
        else if (action == "welcomed")
          op = H::SignInAction::welcomed;
        else
          throw std::runtime_error("Unknown account action");
        Status(*Account(*host, op, client, {}).view, provider);
        continue;
      }
      H::SignInStatusRequestT request;
      request.profile = "desktop";
      request.attempt_id = attempt;
      const auto result = HostCall<H::SignInStatus>(*host, std::move(request));
      if (result.view->state() != H::SignInState::pending) attempt.clear();
      Status(*result.view, provider);
    }
  } catch (...) {
    cancel();
    throw;
  }
  // EOF also covers a closed window while Begin was still in flight.
  cancel();
}
}  // namespace

void DesktopEvents(const Launch& launch, const std::string& project) {
  if (project.empty())
    SignIn(launch);
  else
    Decisions(launch, project);
}
}  // namespace tsugumi::cli
