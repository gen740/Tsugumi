// What every environment adapter shares unless it overrides it, and the
// checks that ask a running project core over its RPC.
#include <chrono>
#include <filesystem>
#include <thread>

#include "host/environment.hh"
#include "host/vm_process.hh"
#include "tsugumi/client/client.hh"
#include "tsugumi/protocol/tsugumi_generated.h"
#include "tsugumi/util/crypto.hh"

namespace tsugumi::host {
namespace H = Tsugumi::Host;
namespace {
using namespace std::chrono_literals;
}  // namespace

auto EnvironmentProcess::Runtime(const H::HostRuntimeRequestT& request)
    -> H::HostRuntimeT {
  if (request.action != H::RuntimeAction::State)
    throw std::runtime_error("This operation requires the VM runtime");
  H::HostRuntimeT runtime;
  runtime.vm_state = H::VMState::unavailable;
  runtime.store_path = "/nix/store";
  runtime.store_exists = std::filesystem::is_directory(runtime.store_path);
  return runtime;
}
auto EnvironmentProcess::Observe(std::stop_token stop,
                                 const std::function<void()>& check) -> void {
  // Poll every 100 ms unless the adapter watches its processes itself.
  while (!stop.stop_requested()) {
    check();
    std::this_thread::sleep_for(100ms);
  }
}
auto EnvironmentProcess::WaitForReady(const std::filesystem::path&,
                                      const std::string&, int64_t,
                                      std::stop_token stop,
                                      const std::function<bool()>& done)
    -> void {
  if (!stop.stop_requested()) done();
}
auto EnvironmentProcess::WaitForExit(int64_t pid, bool child) -> void {
  while (!Poll(pid, child)) std::this_thread::sleep_for(50ms);
}
auto EnvironmentProcess::Terminal(const H::HostTerminalRequestT&)
    -> H::HostTerminalT {
  throw std::runtime_error("This terminal requires the VM runtime");
}

namespace {
namespace R = Tsugumi::RPC;

// Sends one request whose payload `create` builds and waits for the result.
template <typename Create>
auto Call(client::Connection& connection, R::RequestPayload type,
          const Create& create) -> client::Result {
  return connection
      .Call([&](uint64_t id) {
        flatbuffers::FlatBufferBuilder b;
        auto value = create(b);
        auto request = R::CreateRequest(b, type, value.Union());
        R::FinishMessageBuffer(
            b, R::CreateMessage(b, id, R::Payload::Request, request.Union()));
        return client::Bytes(b.GetBufferPointer(),
                             b.GetBufferPointer() + b.GetSize());
      })
      .get();
}
auto ReplyOf(const client::Result& result) -> const R::Reply* {
  return R::GetMessage(result.bytes.data())->payload_as_Reply();
}
auto ProjectConnection(const Tsugumi::Host::EnvironmentStateT& ready)
    -> std::unique_ptr<client::Connection> {
  client::Options options;
  options.endpoint =
      ready.unix_socket.empty() ? ready.endpoint : "unix:" + ready.unix_socket;
  auto connection = std::make_unique<client::Connection>(options);
  if (connection->Start().get())
    throw std::runtime_error("Cannot connect to project core");
  const auto response =
      Call(*connection, R::RequestPayload::SessionHelloRequest,
           [&](flatbuffers::FlatBufferBuilder& b) {
             return R::CreateSessionHelloRequest(
                 b, b.CreateString(ready.project_id),
                 b.CreateString(ready.token), Tsugumi::Trace::Client::Host);
           });
  if (response.error) throw std::runtime_error("Project handshake failed");
  return connection;
}
}  // namespace
auto EnvironmentProcess::Busy(const Tsugumi::Host::EnvironmentStateT& ready)
    -> bool {
  auto connection = ProjectConnection(ready);
  const auto result =
      Call(*connection, R::RequestPayload::ProjectActivityRequest,
           [](flatbuffers::FlatBufferBuilder& b) {
             return R::CreateProjectActivityRequest(b);
           });
  if (result.error) throw std::runtime_error("Cannot read project activity");
  const auto* reply = ReplyOf(result);
  const auto* activity = reply ? reply->value_as_ProjectActivity() : nullptr;
  if (!activity) throw std::runtime_error("Missing project activity");
  return activity->busy();
}
auto EnvironmentProcess::ClearBuildCache(
    const Tsugumi::Host::EnvironmentStateT& ready)
    -> Tsugumi::RPC::ProjectCacheClearResultT {
  auto connection = ProjectConnection(ready);
  const auto result =
      Call(*connection, R::RequestPayload::ProjectCacheClearRequest,
           [](flatbuffers::FlatBufferBuilder& b) {
             return R::CreateProjectCacheClearRequest(
                 b, b.CreateString(crypto::uuid4()));
           });
  if (result.error) throw std::runtime_error(result.error.message);
  const auto* reply = ReplyOf(result);
  const auto* cache =
      reply ? reply->value_as_ProjectCacheClearResult() : nullptr;
  if (!cache) throw std::runtime_error("Missing project cache clear result");
  Tsugumi::RPC::ProjectCacheClearResultT out;
  cache->UnPackTo(&out);
  return out;
}
auto EnvironmentProcess::Requirements(
    const Tsugumi::Host::EnvironmentStateT& ready)
    -> Tsugumi::RPC::ProjectHostRequirementsT {
  auto connection = ProjectConnection(ready);
  const auto result =
      Call(*connection, R::RequestPayload::ProjectHostRequirementsRequest,
           [](flatbuffers::FlatBufferBuilder& b) {
             return R::CreateProjectHostRequirementsRequest(b);
           });
  if (result.error)
    throw std::runtime_error("Cannot read project host requirements");
  const auto* reply = ReplyOf(result);
  const auto* requirements =
      reply ? reply->value_as_ProjectHostRequirements() : nullptr;
  if (!requirements)
    throw std::runtime_error("Missing project host requirements");
  Tsugumi::RPC::ProjectHostRequirementsT out;
  requirements->UnPackTo(&out);
  return out;
}
auto VerifyEnvironmentEndpoint(const Tsugumi::Host::EnvironmentStateT& ready)
    -> bool {
  try {
    ProjectConnection(ready);
    return true;
  } catch (...) {
    return false;
  }
}
}  // namespace tsugumi::host
