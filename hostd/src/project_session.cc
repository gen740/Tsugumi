#include "host/project_session.hh"

#include "agent/catalog.hh"
#include "host/input_types.hh"
#include "host/save_plan.hh"
#include "tsugumi/document/document.hh"

namespace tsugumi::host {
namespace R = Tsugumi::RPC;
using agent::Cancelled;

ProjectSession::ProjectSession(ProjectRegistry& registry,
                               const std::string& project, std::stop_token stop)
    : ProjectSession(registry.Lookup(project), project, stop) {}

ProjectSession::ProjectSession(ProjectRegistry::Project endpoint,
                               const std::string& project, std::stop_token stop)
    : connection([&] {
        client::Options options;
        options.endpoint = std::move(endpoint.endpoint);
        return options;
      }()),
      stop_(stop),
      cancelled_(stop, [this] { connection.Close(); }) {
  if (stop.stop_requested()) throw Cancelled();
  // Cancelling closes the connection, also while it is still being set up:
  // that is a cancelled call, not an unreachable project.
  if (auto error = connection.Start().get()) {
    if (stop.stop_requested()) throw Cancelled();
    throw Failure(FailureCode::unavailable, error.message);
  }
  auto hello =
      connection
          .Call([&](uint64_t id) {
            flatbuffers::FlatBufferBuilder b;
            auto h = R::CreateSessionHelloRequest(
                b, b.CreateString(project),
                endpoint.token.empty() ? 0 : b.CreateString(endpoint.token),
                Tsugumi::Trace::Client::Host);
            auto r = R::CreateRequest(b, R::RequestPayload::SessionHelloRequest,
                                      h.Union());
            R::FinishMessageBuffer(
                b, R::CreateMessage(b, id, R::Payload::Request, r.Union()));
            return client::Bytes(b.GetBufferPointer(),
                                 b.GetBufferPointer() + b.GetSize());
          })
          .get();
  if (stop.stop_requested()) throw Cancelled();
  if (hello.error) throw Failure(FailureCode::unavailable, hello.error.message);
  const auto* reply = R::GetMessage(hello.bytes.data())->payload_as_Reply();
  if (!reply || reply->value_type() != R::ReplyPayload::HelloResult)
    throw Failure(FailureCode::unauthenticated, "Project rejected the host");
}

auto ProjectSession::Wire(std::string_view name, std::string_view arguments,
                          std::string frame) -> std::string {
  if (stop_.stop_requested()) throw Cancelled();
  // A nonzero ID reserves the scalar the connection replaces on submission.
  if (frame.empty()) frame = agent::EncodeProjectRequest(name, arguments, 1);
  std::promise<client::Result> response;
  auto future = response.get_future();
  const auto submitted = connection.Call(
      [&](uint64_t id) {
        R::GetMutableMessage(frame.data())->mutate_request_id(id);
        return client::Bytes(frame.begin(), frame.end());
      },
      [&](client::Result value) { response.set_value(std::move(value)); });
  auto result = future.get();
  if (stop_.stop_requested()) throw Cancelled();
  if (result.error) {
    if (!submitted && result.error.code == client::ErrorCode::InvalidArgument)
      throw Failure(FailureCode::invalid_request, result.error.message);
    if (!submitted || agent::IsReadOnlyProjectRequest(name) ||
        (name == "evaluate_nix" &&
         !json::Bool(json::Get(json::Object(arguments), "build", "false"))))
      throw Failure(FailureCode::unavailable, result.error.message);
    throw Failure(FailureCode::outcome_unknown, result.error.message);
  }
  return {reinterpret_cast<const char*>(result.bytes.data()),
          result.bytes.size()};
}

auto ProjectSession::Read(const std::string& method, const json::Members& args)
    -> json::Members {
  return ProjectValue(agent::Catalog::Reply(Wire(method, json::Encode(args))));
}

auto ProjectSession::Inspect() -> SaveBase {
  const auto bytes = Wire("project_inspect", "{}");
  return CaptureSaveBase(Result<R::ProjectSnapshot>(bytes, "project_inspect"));
}

auto ProjectSession::Save(const SavePlan& plan, bool typed) -> OperationReply {
  auto wire = Wire("project_save", {}, SaveMessage(plan, 1));
  if (typed) return {{}, std::move(wire)};
  return {agent::Catalog::Reply(wire), {}};
}

auto ProjectSession::Operate(
    const Tsugumi::Host::ProjectOperateRequestT& operation,
    const OperationContext& context) -> OperationReply {
  if (const auto* reload = operation.body.AsProjectReload()) {
    if (context.origin != "ui")
      throw Failure(FailureCode::invalid_request,
                    "External reload is a human action");
    std::vector<std::string> approved;
    for (const auto& permission : reload->approved_permissions)
      approved.push_back(json::Quote(permission));
    const json::Members args{{"base_rev", std::to_string(reload->expected_rev)},
                             {"op_id", json::Quote(operation.op_id)},
                             {"origin", json::Quote(context.origin)},
                             {"check_permissions", "true"},
                             {"approved_permissions", json::Encode(approved)}};
    return {{}, Wire("project_reload", json::Encode(args))};
  }
  return ExecuteProjectOperation(
      operation, context,
      [&](const auto& method, const auto& args) { return Read(method, args); },
      [&] { return Inspect(); },
      [&](const SavePlan& plan) { return Save(plan, context.origin == "ui"); });
}

auto ProjectSession::InputTypes(const json::Members& args)
    -> Tsugumi::Host::InputTypesT {
  if (args.contains("output_port") &&
      !valid_name(json::Text(args, "output_port")))
    throw Failure(FailureCode::invalid_request, "Invalid output port name");
  const auto card = json::Object(json::Get(args, "card", "{}"));
  for (const auto& segment : json::Array(json::Get(card, "segments", "[]")))
    if (!valid_name(json::String(segment)))
      throw Failure(FailureCode::invalid_request, "Invalid Card id");
  const auto bytes = Wire("input_types", json::Encode(args));
  return host::InputTypes(Result<R::InputTypesResult>(bytes, "input_types"));
}
}  // namespace tsugumi::host
