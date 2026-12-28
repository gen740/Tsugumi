#pragma once

#include <stop_token>

#include "host/failure.hh"
#include "host/project_operations.hh"
#include "host/registry.hh"
#include "tsugumi/client/client.hh"

namespace tsugumi::host {
// One authenticated connection per operation. Subrequests share the
// endpoint, cancellation and session, never a connection to another project.
class ProjectSession {
 public:
  ProjectSession(ProjectRegistry& registry, const std::string& project,
                 std::stop_token stop = {});
  auto Wire(std::string_view method, std::string_view arguments,
            std::string frame = {}) -> std::string;
  auto Read(const std::string& method, const json::Members& args)
      -> json::Members;
  auto Inspect() -> SaveBase;
  auto Save(const SavePlan& plan, bool typed = false) -> OperationReply;
  auto Operate(const Tsugumi::Host::ProjectOperateRequestT& operation,
               const OperationContext& context) -> OperationReply;
  auto InputTypes(const json::Members& args) -> Tsugumi::Host::InputTypesT;

  template <class Table>
  auto Query(const std::string& method, const json::Members& args)
      -> std::unique_ptr<typename Table::NativeTableType> {
    const auto bytes = Wire(method, json::Encode(args));
    return std::unique_ptr<typename Table::NativeTableType>(
        Result<Table>(bytes, method).UnPack());
  }

  client::Connection connection;

 private:
  // Connection already verifies the envelope. Borrow the table only while
  // the response is alive, and unpack only when the caller needs ownership.
  template <class Table>
  static auto Result(std::string_view bytes, std::string_view method)
      -> const Table& {
    const auto* reply =
        Tsugumi::RPC::GetMessage(bytes.data())->payload_as_Reply();
    if (const auto* value = reply->value_as<Table>()) return *value;
    if (const auto* failure = reply->value_as_Failure())
      throw Failure(FailureCodeOf(failure->kind()),
                    flatbuffers::GetString(failure->diagnostic()));
    throw Failure(FailureCode::unavailable,
                  "Unexpected project reply to " + std::string(method));
  }
  ProjectSession(ProjectRegistry::Project endpoint, const std::string& project,
                 std::stop_token stop);
  std::stop_token stop_;
  std::stop_callback<std::function<void()>> cancelled_;
};
}  // namespace tsugumi::host
