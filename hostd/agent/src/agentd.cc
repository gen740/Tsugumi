#include "agent/agentd.hh"

#include <signal.h>
#include <unistd.h>

#include <condition_variable>
#include <iostream>
#include <memory>
#include <mutex>

#include "agent/dispatch.hh"
#include "agent/helpers.hh"
#include "agent/link.hh"
#include "agent/link_codec.hh"
#include "agent/providers.hh"
#include "agent/run_wakes.hh"
#include "agent/scrub.hh"
#include "agent/store.hh"
#include "agent/turns.hh"
#include "agent/wire.hh"
#include "host/agent_exclude.hh"
#include "host/failure.hh"
#include "host/process_lock.hh"
#include "host/projects.hh"
#include "host/settings.hh"
#include "host/wire_helpers.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/log.hh"

namespace tsugumi::agent {
namespace A = Tsugumi::Agent;
using Method = Tsugumi::AgentLink::Method;
namespace S = Tsugumi::Service;
using host::Failure;
using host::FailureCode;
using json::Quote;
namespace {
auto Object(std::initializer_list<std::pair<const std::string, std::string>>
                members) -> std::string {
  return json::Encode(json::Members(members));
}
auto Failed(uint64_t id, FailureCode code, std::string_view message,
            std::string_view request = {}, std::string_view provider_code = {})
    -> std::string {
  S::FailureT failure;
  failure.code = code;
  failure.message = message;
  failure.request_id = request;
  failure.provider_code = provider_code;
  return wire::AgentReply(id, std::move(failure));
}

struct Daemon {
  explicit Daemon(AgentOptions o)
      : options(std::move(o)),
        link(options.fd, [this](Method method,
                                const std::string& body, std::stop_token stop) {
          return Handle(method, body, stop);
        }) {}

  // The host's side of the conversation store, models, turns and tools.
  auto Call(Method method, std::string body = "{}",
            std::stop_token stop = {}) -> std::string {
    return link.Call(method, std::move(body), stop);
  }
  auto ConversationHostOverLink() -> ConversationHost {
    ConversationHost out;
    out.location = [this](const std::string& project) {
      return link::DecodeOptionalString(
          Call(Method::conversation_location, Object({{"project", Quote(project)}})));
    };
    out.locations = [this] {
      return link::DecodeStrings(Call(Method::conversation_locations));
    };
    out.lookup = [this](const std::string& project) {
      Call(Method::conversation_lookup, Object({{"project", Quote(project)}}));
    };
    out.allocate_id = [this] {
      return json::String(Call(Method::conversation_allocate_id));
    };
    out.approvals = [this](const std::string& conversation) {
      return link::DecodeApprovals(Call(
          Method::conversation_approvals,
          Object({{"conversation", Quote(conversation)}})));
    };
    out.forget = [this](const std::string& conversation) {
      Call(Method::conversation_forget,
           Object({{"conversation", Quote(conversation)}}));
    };
    out.opened = [this](const std::string& project,
                        const std::optional<std::filesystem::path>& path) {
      Call(Method::conversation_opened,
           Object({{"project", Quote(project)},
                   {"path", link::OptionalString(
                                path ? std::optional{path->string()}
                                     : std::nullopt)}}));
    };
    return out;
  }
  auto ProviderHostOverLink() -> ProviderHost {
    ProviderHost out;
    out.selection = [this](const std::string& conversation) {
      return link::DecodeSelection(
          Call(Method::provider_selection,
               Object({{"conversation", Quote(conversation)}})));
    };
    out.configure = [](const std::string&, const S::ProviderSelectionT&) {
      throw Failure(FailureCode::internal_error,
                    "The host keeps provider selections");
    };
    out.resolve = [this](const S::ProviderSelectionT& selection) {
      const auto encoded = link::Encode(selection);
      auto config = link::DecodeProviderConfig(
          Call(Method::provider_resolve, Object({{"selection", encoded}})));
      if (config.auth == ProviderAuth::ChatGPT)
        // The host owns the account and refreshes its token.
        config.access_token = [this, encoded](std::string_view refused) {
          return json::String(
              Call(Method::provider_token,
                   Object({{"selection", encoded},
                           {"refused", Quote(refused)}})));
        };
      return config;
    };
    return out;
  }
  auto TurnHostOverLink() -> TurnHost {
    TurnHost out;
    out.skill_sources = [this](const std::string& conversation,
                               const std::string& project) {
      return link::DecodeSkillSources(
          Call(Method::turn_skill_sources,
               Object({{"conversation", Quote(conversation)},
                       {"project", Quote(project)}})));
    };
    out.project_trusted = [this](const std::string& path) {
      return json::Bool(
          Call(Method::turn_project_trusted, Object({{"path", Quote(path)}})));
    };
    out.folder_id = [this](const std::string& project, const std::string& path) {
      return link::DecodeOptionalString(
          Call(Method::turn_folder_id, Object({{"project", Quote(project)},
                                         {"path", Quote(path)}})));
    };
    out.folder_path = [this](const std::string& project, const std::string& id) {
      return link::DecodeOptionalString(
          Call(Method::turn_folder_path, Object({{"project", Quote(project)},
                                           {"id", Quote(id)}})));
    };
    out.run_wake = [this](const std::string& conversation) {
      return json::Bool(Call(Method::turn_run_wake,
                             Object({{"conversation", Quote(conversation)}})));
    };
    out.set_run_wake = [this](const std::string& conversation, bool on) {
      Call(Method::turn_set_run_wake, Object({{"conversation", Quote(conversation)},
                                        {"on", on ? "true" : "false"}}));
    };
    return out;
  }
  auto ToolHostOverLink() -> ToolHost {
    ToolHost out;
    // The host asks this process for the call's receipt (record.*), so the
    // record given here is not sent.
    out.run_project_tool = [this](const ProjectToolCall& request,
                                  const CallRecord&, std::stop_token stop) {
      return link::DecodeOutcome(
          Call(Method::tool_run, link::Encode(request), stop));
    };
    out.open_scope = [this](const std::string& conversation,
                            const std::string& project,
                            const std::string& identity,
                            const A::HelperTaskT& task, bool direct,
                            const std::vector<std::string>& completed) {
      Call(Method::tool_open_scope,
           Object({{"conversation", Quote(conversation)},
                   {"project", Quote(project)},
                   {"identity", Quote(identity)},
                   {"task", link::Encode(task)},
                   {"direct", direct ? "true" : "false"},
                   {"completed", link::Strings(completed)}}));
    };
    out.close_scope = [this](const std::string& conversation,
                             const std::string& identity) {
      Call(Method::tool_close_scope, Object({{"conversation", Quote(conversation)},
                                       {"identity", Quote(identity)}}));
    };
    out.scoped_reconcile = [this](const std::string& conversation,
                                  const std::string& project,
                                  const std::string& identity,
                                  const ToolCall& call,
                                  std::optional<ToolResult> stored) {
      return link::DecodeOptionalResult(
          Call(Method::tool_scoped_reconcile,
               Object({{"conversation", Quote(conversation)},
                       {"project", Quote(project)},
                       {"identity", Quote(identity)},
                       {"call", link::Encode(call)},
                       {"stored", link::Encode(stored)}})));
    };
    out.pending_approval = [this](const std::string& conversation,
                                  const std::string& call) {
      return json::Bool(Call(Method::tool_pending_approval,
                             Object({{"conversation", Quote(conversation)},
                                     {"call", Quote(call)}})));
    };
    out.allow_unscoped = [this] {
      return json::Bool(Call(Method::tool_allow_unscoped));
    };
    return out;
  }

  auto Secrets() -> std::vector<std::string> {
    return link::DecodeStrings(Call(Method::host_secrets));
  }
  auto Scrub(std::string raw) -> std::string {
    return ScrubSecrets(std::move(raw), Secrets());
  }
  auto Event(const std::string& id, A::EventT event) -> void {
    std::lock_guard lock(mutex);
    const auto secrets = Secrets();
    for (auto* e = &event; e; e = e->event.get()) {
      for (auto* field : {&e->text, &e->message, &e->input_json, &e->id,
                          &e->name, &e->provider_code, &e->call_id})
        *field = host::Settings::Redact(std::move(*field), secrets);
      for (auto& field : e->asked)
        field = host::Settings::Redact(std::move(field), secrets);
    }
    if (turns->running.contains(id))
      turns->ThoughtsFor(id)->Note(event.kind == A::EventKind::helper && event.event
                                       ? event.event->kind
                                       : event.kind);
    conversations->RecordEvent(id, event);
    Call(Method::host_changed,
         Object({{"conversation", Quote(id)},
                 {"answered", Quote(event.kind == A::EventKind::decisionAnswered
                                        ? event.id
                                        : std::string{})}}));
  }

  auto Start() -> void {
    providers = std::make_unique<Providers>(gate, ProviderHostOverLink());
    conversations = std::make_unique<ConversationStore>(
        gate, ConversationHostOverLink(), options.home_sessions,
        [this](std::string raw) { return Scrub(std::move(raw)); },
        [this](const std::string& id) { return turns->running.contains(id); },
        options.application);
    turns = std::make_unique<Turns>(
        gate, TurnHostOverLink(), *conversations, *providers, shutdown,
        stopping,
        Turns::Dependencies{
            .scrub = [this](std::string raw) { return Scrub(std::move(raw)); },
            .event = [this](const auto& id,
                            A::EventT event) { Event(id, std::move(event)); },
            .hooks = [this](const auto& id) { return dispatch->Hooks(id); },
            .specs = [this](bool guide) { return dispatch->Specs(guide); },
            .run_helper =
                [this](const auto& id, const auto& call, size_t index,
                       const auto& task, auto stop, bool direct) {
                  return helpers->RunHelper(id, call, index, task, stop,
                                            direct);
                },
            .cancel_file_tools = [this](const auto& id) {
              dispatch->StopCalls(id);
            },
            .exclusions =
                [this](const auto& project, auto stop) {
                  const auto policy = json::Object(Call(
                      Method::turn_exclusions, Object({{"project", Quote(project)}}),
                      stop));
                  return host::AgentExclude(json::Text(policy, "root"),
                                            json::Text(policy, "document"));
                },
            .turn_ended =
                [this](const auto& id) {
                  if (run_wakes) run_wakes->TurnEnded(id);
                }});
    dispatch = std::make_unique<ToolDispatch>(
        gate, *conversations, *turns, shutdown, ToolHostOverLink(),
        ToolDispatch::Dependencies{
            .scrub = [this](std::string raw) { return Scrub(std::move(raw)); },
            .event = [this](const auto& id,
                            A::EventT event) { Event(id, std::move(event)); },
            .run_helper =
                [this](const auto& id, const auto& call, size_t index,
                       const auto& task, auto stop, bool direct) {
                  return helpers->RunHelper(id, call, index, task, stop,
                                            direct);
                },
            .run_result = [this](const auto& conversation,
                                 const auto& project, const auto& name,
                                 const auto& result) {
              if (run_wakes)
                run_wakes->ToolResult(conversation, project, name, result);
            }});
    run_wakes = std::make_unique<RunWakes>(
        *turns, [this](const std::string& project, const std::string& name,
                       const std::string& arguments, std::stop_token stop) {
          return json::String(Call(Method::host_project_call,
                                   Object({{"project", Quote(project)},
                                           {"name", Quote(name)},
                                           {"arguments", Quote(arguments)}}),
                                   stop));
        });
    helpers = std::make_unique<Helpers>(
        gate, *conversations, *providers, *dispatch, *turns,
        Helpers::Dependencies{
            .scrub = [this](std::string raw) { return Scrub(std::move(raw)); },
            .redaction_strings = [this] { return Secrets(); },
            .event = [this](const auto& id,
                            A::EventT event) { Event(id, std::move(event)); },
            .allow_unscoped =
                [this] { return json::Bool(Call(Method::tool_allow_unscoped)); },
        });
  }

  // An Agent RPC request relayed by hostd; the reply is the whole frame.
  auto Request(bool human, std::string bytes, std::stop_token stop)
      -> std::string {
    flatbuffers::Verifier verifier(
        reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    if (!A::VerifyMessageBuffer(verifier))
      throw Failure(FailureCode::invalid_request, "Invalid Agent message");
    RequestIn request;
    request.request_id = A::GetMessage(bytes.data())->request_id();
    request.frame = std::make_shared<const std::string>(std::move(bytes));
    request.connection_stop = stop;
    try {
      if (stop.stop_requested()) throw Cancelled();
      return Dispatch(request, human);
    } catch (const Cancelled&) {
      return Failed(request.request_id, FailureCode::cancelled,
                    "The operation was cancelled");
    } catch (const host::ProjectFailure& e) {
      return Failed(request.request_id, e.code, Scrub(e.what()));
    } catch (const host::ConversationLockFailure& e) {
      S::FailureT failure;
      failure.code = e.code;
      failure.message = Scrub(e.what());
      failure.conversation_lock = std::make_unique<S::ConversationLockT>();
      if (e.holder) {
        failure.conversation_lock->pid = e.holder->pid;
        failure.conversation_lock->application = Scrub(e.holder->application);
      }
      return wire::AgentReply(request.request_id, std::move(failure));
    } catch (const Failure& e) {
      return Failed(request.request_id, e.code, Scrub(e.what()),
                    e.request_id);
    } catch (const ProviderError& e) {
      return Failed(request.request_id, e.reason_code(), Scrub(e.what()), {},
                    Scrub(e.provider_code()));
    } catch (const std::exception& e) {
      return Failed(request.request_id, FailureCode::invalid_request,
                    Scrub(e.what()));
    }
  }
  auto Dispatch(const RequestIn& request, bool human) -> std::string {
    const auto* r = A::GetMessage(request.frame->data())->payload_as_Request();
    std::unique_lock lock(mutex);
    if (stopping)
      throw Failure(FailureCode::unavailable, "The Agent is stopping");
    switch (r->value_type()) {
      case A::RequestPayload::ConversationCreateRequest:
        return turns->ConversationResult(
            request.request_id,
            conversations->Create(*r->value_as_ConversationCreateRequest(),
                                  human));
      case A::RequestPayload::ConversationGetRequest: {
        auto c = conversations->GetConversation(
            r->value_as_ConversationGetRequest()->conversation_id()->str());
        conversations->OwnConversation(c.id, human);
        return turns->ConversationResult(request.request_id, c);
      }
      case A::RequestPayload::ConversationListRequest:
        return wire::AgentReply(
            request.request_id,
            conversations->List(*r->value_as_ConversationListRequest(), human));
      case A::RequestPayload::ConversationDeleteRequest: {
        host::Human(human);
        const auto id =
            r->value_as_ConversationDeleteRequest()->conversation_id()->str();
        conversations->Delete(id);
        dispatch->ForgetCalls(id);
        turns->jobs.erase(id);
        turns->context_usage.erase(id);
        turns->thoughts.erase(id);
        turns->SetRunWake(id, true);
        run_wakes->Forget(id);
        return wire::AgentReply(request.request_id, S::AcknowledgementT{});
      }
      case A::RequestPayload::ConversationSendRequest:
      case A::RequestPayload::ConversationActionRequest:
      case A::RequestPayload::ConversationCancelRequest:
      case A::RequestPayload::ConversationRunWakeRequest:
      case A::RequestPayload::ConversationSummarizeRequest:
        return turns->Handle(request, human, lock);
      case A::RequestPayload::EventsRequest:
        return wire::AgentReply(
            request.request_id,
            conversations->Events(*r->value_as_EventsRequest(), human));
      case A::RequestPayload::CallIdRequest:
      case A::RequestPayload::ToolCatalogRequest:
      case A::RequestPayload::ToolCallRequest:
        return dispatch->Handle(request, human, lock);
      default:
        throw Failure(FailureCode::invalid_request,
                      "Unsupported Agent request");
    }
  }

  // Calls from hostd.
  auto Handle(Method method, const std::string& body,
              std::stop_token stop) -> std::string {
    if (method == Method::agent_request) {
      if (body.empty())
        throw Failure(FailureCode::invalid_request, "Empty Agent request");
      return Request(body.front() == 1, body.substr(1), stop);
    }
    const auto in = json::Object(body.empty() ? "{}" : body);
    const auto conversation = json::Text(in, "conversation");
    if (method == Method::record_receipt) {
      std::lock_guard lock(mutex);
      const auto* found =
          conversations->State(conversation).Receipt(json::Text(in, "call"));
      return found ? link::Encode(*found) : "null";
    }
    if (method == Method::record_put) {
      std::lock_guard lock(mutex);
      conversations->PutReceipt(
          conversation, link::DecodeReceipt(json::Get(in, "receipt", "{}")));
      return "{}";
    }
    if (method == Method::record_remember) {
      std::lock_guard lock(mutex);
      conversations->RememberResource(conversation,
                                      json::Text(in, "resource"));
      return "{}";
    }
    if (method == Method::agent_conversation) {
      std::lock_guard lock(mutex);
      const auto& state = conversations->State(conversation);
      return Object({{"project", Quote(state.project)},
                     {"role", Quote(A::EnumNameConversationRole(state.role))},
                     {"owner", Quote(state.owner)}});
    }
    if (method == Method::agent_own) {
      std::lock_guard lock(mutex);
      conversations->OwnConversation(conversation,
                                     json::Bool(json::Get(in, "human")));
      return "{}";
    }
    if (method == Method::agent_event) {
      Event(conversation, link::DecodeEvent(json::Get(in, "event")));
      return "{}";
    }
    if (method == Method::agent_stop_project_calls) {
      std::lock_guard lock(mutex);
      dispatch->StopProjectCalls(json::Text(in, "project"));
      return "{}";
    }
    if (method == Method::agent_busy) {
      std::lock_guard lock(mutex);
      return turns->running.empty() ? "false" : "true";
    }
    throw Failure(FailureCode::invalid_request,
                  "Unknown Agent link method " +
                      std::string(Tsugumi::AgentLink::EnumNameMethod(method)));
  }

  auto Run() -> int {
    Start();
    {
      std::unique_lock wait(closing_mutex);
      // A turn waiting on hostd sees the stop before its call fails, so it
      // stays interrupted instead of going on with a failed result.
      link.closing = [this] { shutdown.request_stop(); };
      link.closed = [this] {
        {
          std::lock_guard notify(closing_mutex);
          closed = true;
        }
        closing.notify_all();
      };
      link.Start();
      closing.wait(wait, [&] { return closed; });
    }
    // hostd went away: stop turns, which stay interrupted in their files.
    std::vector<std::shared_ptr<std::jthread>> jobs;
    {
      std::lock_guard lock(mutex);
      stopping = true;
      shutdown.request_stop();
      for (const auto& [_, job] : turns->jobs) {
        job.worker->request_stop();
        jobs.push_back(job.worker);
      }
    }
    for (const auto& job : jobs)
      if (job->joinable()) job->join();
    return 0;
  }

  AgentOptions options;
  host::StateGate gate;
  std::recursive_mutex& mutex = gate.mutex;
  std::stop_source shutdown;
  bool stopping = false;
  Link link;
  std::mutex closing_mutex;
  std::condition_variable closing;
  bool closed = false;
  std::unique_ptr<Providers> providers;
  std::unique_ptr<ConversationStore> conversations;
  std::unique_ptr<Turns> turns;
  std::unique_ptr<ToolDispatch> dispatch;
  std::unique_ptr<RunWakes> run_wakes;
  std::unique_ptr<Helpers> helpers;
};
}  // namespace

auto RunAgent(AgentOptions options) -> int {
  ::signal(SIGPIPE, SIG_IGN);
  Daemon daemon(std::move(options));
  return daemon.Run();
}

auto AgentMain(int argc, char** argv) -> int {
  AgentOptions options;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) throw std::runtime_error(arg + " needs a value");
      return argv[++i];
    };
    if (arg == "--link-fd")
      options.fd = std::stoi(next());
    else if (arg == "--home-sessions")
      options.home_sessions = next();
    else if (arg == "--application-name")
      options.application = next();
    else
      throw std::runtime_error("Unknown argument " + arg);
  }
  if (options.fd < 0 || options.home_sessions.empty())
    throw std::runtime_error(
        "tsugumi-agentd is started by tsugumi-hostd with --link-fd and "
        "--home-sessions");
  return RunAgent(std::move(options));
}
}  // namespace tsugumi::agent
