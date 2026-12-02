#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <mutex>
#include <thread>

#include "tsugumi/protocol/runtime_state_generated.h"
#include "tsugumi/util/flat_file.hh"
#include "agent/wire.hh"
#include "host/service.hh"
#include "host/wire_endpoint.hh"
#include "tsugumi/client/client.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/rpc/lanes.hh"
#include "tsugumi/util/fs.hh"

namespace tsugumi::test {
namespace {
using namespace std::chrono_literals;
namespace A = Tsugumi::Agent;
namespace H = Tsugumi::Host;
namespace S = Tsugumi::Service;

// hostd's host socket ends a connection with host_disconnected (main.cc).
class HostSink final : public RequestSink {
 public:
  explicit HostSink(host::Service& host) : host_(host) {}
  auto hello(const RequestIn& r) -> std::pair<std::string, bool> override {
    return host_.hello(r);
  }
  auto dispatch(RequestIn r) -> void override { host_.dispatch(std::move(r)); }
  auto disconnected(ConnId connection) -> void override {
    host_.host_disconnected(connection);
  }

 private:
  host::Service& host_;
};

class RuntimeDouble final : public host::EnvironmentProcess {
 public:
  std::atomic<bool> busy = false, running = false, stopped = false;
  std::mutex mutex;
  std::condition_variable changed;
  bool terminal_started = false, release_terminal = false;
  auto Busy(const H::EnvironmentStateT&) -> bool override { return busy; }
  auto Requirements(const H::EnvironmentStateT&)
      -> Tsugumi::RPC::ProjectHostRequirementsT override {
    return {};
  }
  auto Launch(const host::EnvironmentLaunch& launch) -> int64_t override {
    // The ready file must report the identity assigned by hostd, matching the
    // real daemon. A made-up id fails registration before activity is queried.
    const auto id = fs::read_file(std::filesystem::path(launch.project) /
                                  ".tsugumi/project-id");
    if (!id) throw std::runtime_error("Host did not prepare project identity");
    Tsugumi::State::ServerReadyT ready;
    ready.pid = 42;
    ready.endpoint = "ws://localhost:1/rpc";
    ready.token = "fixture";
    ready.project_id = *id;
    ready.unix_socket = "fixture";
    fs::write_atomic(std::filesystem::path(launch.control) / "server.ready",
                     flat::encode<Tsugumi::State::ServerReady>(ready), 0600);
    running = true;
    return 42;
  }
  auto Poll(int64_t, bool) -> std::optional<int> override {
    return running ? std::nullopt : std::optional<int>(0);
  }
  auto Signal(int64_t, int) -> void override { running = false; }
  auto Verify(const H::EnvironmentStateT&) -> bool override { return running; }
  auto Shutdown() -> void override {
    stopped = true;
    running = false;
    {
      std::lock_guard lock(mutex);
      release_terminal = true;
    }
    changed.notify_all();
  }
  auto Terminal(const H::HostTerminalRequestT&) -> H::HostTerminalT override {
    std::unique_lock lock(mutex);
    terminal_started = true;
    changed.notify_all();
    changed.wait(lock, [&] { return release_terminal; });
    return {};
  }
};

class VMLifetime : public ::testing::Test {
 protected:
  std::shared_ptr<RuntimeDouble> runtime = std::make_shared<RuntimeDouble>();
  std::promise<void> exit_signal;
  std::future<void> exited = exit_signal.get_future();
  std::mutex check_mutex;
  std::condition_variable check_changed;
  bool checking = false, allow_check = false;
  unsigned checks = 0;
  std::unique_ptr<host::Service> service;
  std::unique_ptr<HostSink> sink;
  std::unique_ptr<TransportServer> server, agent_server;
  std::filesystem::path directory;
  client::Options options, agent_options;
  auto SetUp() -> void override {
    char pattern[] = "/tmp/t-life-XXXXXX";
    const auto* made = ::mkdtemp(pattern);
    ASSERT_NE(made, nullptr);
    directory = made;
    std::filesystem::create_directories(directory / "project/.tsugumi");
    fs::write_atomic(directory / "project/tsugumi.json",
                     initial_project_json("project", {}), 0600);
    host::HostOptions config;
    config.state_dir = directory / "state";
    // Use the production preparation: the store and broker require a private,
    // versioned state directory, not an ordinary mkdir with the process umask.
    std::filesystem::create_directories(config.state_dir);
    ::chmod(config.state_dir.c_str(), 0700);
    config.user_token = "user";
    config.external_token = "external";
    config.server_id = "fixture";
    config.broker_socket = (directory / "broker").string();
    config.environment.directory = directory / "env";
    config.environment.socket_directory = directory / "sockets";
    config.environment.run_scratch_directory = directory / "scratch";
    config.environment.process = runtime;
    config.release_poll = 20ms;
    config.check_release = [this](const auto& check) {
      std::unique_lock lock(check_mutex);
      checking = true;
      check_changed.notify_all();
      check_changed.wait(lock, [&] { return allow_check; });
      check();
      ++checks;
      check_changed.notify_all();
    };
    config.request_exit = [this] { exit_signal.set_value(); };
    service = std::make_unique<host::Service>(config);
    sink = std::make_unique<HostSink>(*service);
    ServerOptions listen;
    HostEndpoint(listen);
    listen.unix_path = (directory / "s").string();
    options.endpoint = "unix:" + listen.unix_path;
    options.protocol = client::Protocol::Host;
    server = std::make_unique<TransportServer>(listen, sink.get());
    ServerOptions agent_listen;
    AgentEndpoint(agent_listen);
    agent_listen.unix_path = (directory / "a").string();
    agent_options.endpoint = "unix:" + agent_listen.unix_path;
    agent_options.protocol = client::Protocol::Agent;
    agent_server =
        std::make_unique<TransportServer>(agent_listen, service.get());
    service->Attach(agent_server.get(), server.get());
    server->start();
    agent_server->start();
  }
  auto TearDown() -> void override {
    {
      std::lock_guard lock(check_mutex);
      allow_check = true;
    }
    check_changed.notify_all();
    if (service) service->Shutdown();
    if (server) server->stop();
    if (agent_server) agent_server->stop();
    server.reset();
    agent_server.reset();
    service.reset();
    std::filesystem::remove_all(directory);
  }
  template <class T>
  auto Call(client::Connection& connection, T value) -> client::Bytes {
    auto result =
        connection
            .Call(
                [value = std::move(value)](uint64_t id) mutable {
                  H::RequestT request;
                  request.value.Set(value);
                  H::MessageT message;
                  message.request_id = id;
                  message.payload.Set(std::move(request));
                  flatbuffers::FlatBufferBuilder b;
                  H::FinishMessageBuffer(b, H::Message::Pack(b, &message));
                  return client::Bytes(b.GetBufferPointer(),
                                       b.GetBufferPointer() + b.GetSize());
                },
                2s)
            .get();
    if (result.error) throw std::runtime_error(result.error.message);
    const auto* reply = H::GetMessage(result.bytes.data())->payload_as_Reply();
    if (const auto* failure = reply->value_as_Failure())
      throw std::runtime_error(failure->message()->str());
    return result.bytes;
  }
  auto Connect() -> std::unique_ptr<client::Connection> {
    auto connection = std::make_unique<client::Connection>(options);
    if (auto error = connection->Start().get())
      throw std::runtime_error(error.message);
    S::HelloRequestT hello;
    hello.token = "user";
    Call(*connection, hello);
    return connection;
  }
  // An external Agent (tsugumi mcp) that shows the project holds it.
  auto ConnectAgent() -> std::unique_ptr<client::Connection> {
    auto connection = std::make_unique<client::Connection>(agent_options);
    if (auto error = connection->Start().get())
      throw std::runtime_error(error.message);
    S::HelloRequestT hello;
    hello.token = "external";
    AgentCall(*connection, hello);
    A::ShowRequestT show;
    show.path = (directory / "project").string();
    show.browser = false;
    AgentCall(*connection, show);
    return connection;
  }
  template <class T>
  auto AgentCall(client::Connection& connection, T value) -> void {
    auto result =
        connection
            .Call(
                [value = std::move(value)](uint64_t id) mutable {
                  A::RequestT request;
                  request.value.Set(value);
                  A::MessageT message;
                  message.request_id = id;
                  message.payload.Set(std::move(request));
                  flatbuffers::FlatBufferBuilder b;
                  A::FinishMessageBuffer(b, A::Message::Pack(b, &message));
                  return client::Bytes(b.GetBufferPointer(),
                                       b.GetBufferPointer() + b.GetSize());
                },
                2s)
            .get();
    if (result.error) throw std::runtime_error(result.error.message);
    const auto* reply = A::GetMessage(result.bytes.data())->payload_as_Reply();
    if (const auto* failure = reply->value_as_Failure())
      throw std::runtime_error(failure->message()->str());
  }
  auto Page(client::Connection& connection, std::string page) -> void {
    H::HostPageRequestT request;
    request.page = std::move(page);
    request.project = (directory / "project").string();
    Call(connection, request);
  }
  auto Release(client::Connection& connection) -> void {
    Call(connection, H::HostReleaseRequestT{});
  }
  auto AllowChecks() -> void {
    std::unique_lock lock(check_mutex);
    allow_check = true;
    check_changed.notify_all();
    ASSERT_TRUE(check_changed.wait_for(lock, 5s, [&] { return checks > 0; }));
  }
  auto WaitForExit() -> bool {
    return exited.wait_for(5s) == std::future_status::ready;
  }
  auto Busy(client::Connection& connection) -> bool {
    const auto bytes = Call(connection, H::HostActivityRequestT{});
    return H::GetMessage(bytes.data())
        ->payload_as_Reply()
        ->value_as_HostActivity()
        ->busy();
  }
  // Host replies can arrive while their request is still leaving the lane.
  auto WaitUntilIdle(client::Connection& connection) -> bool {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do {
      if (!Busy(connection)) return true;
      std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
  }
  auto Start(client::Connection& connection) -> void {
    H::EnvironmentRequestT start;
    start.project = (directory / "project").string();
    start.action = H::EnvironmentAction::Start;
    const auto bytes = Call(connection, start);
    ASSERT_EQ(H::GetMessage(bytes.data())
                  ->payload_as_Reply()
                  ->value_as_EnvironmentState()
                  ->phase(),
              H::EnvironmentPhase::Ready);
  }
};

TEST_F(VMLifetime,
       IdleConnectionsDoNotCountAsWorkAndObservationDoesNotStopRuntime) {
  auto app = Connect(), other = Connect();
  EXPECT_TRUE(WaitUntilIdle(*app));
  Start(*other);
  EXPECT_TRUE(WaitUntilIdle(*app));
  EXPECT_TRUE(runtime->running);
  EXPECT_FALSE(runtime->stopped);
  service->Shutdown();
  EXPECT_TRUE(runtime->stopped);
  EXPECT_FALSE(runtime->running);
}
TEST_F(VMLifetime, WorkInAnotherClientsProjectCountsForQuit) {
  auto app = Connect(), other = Connect();
  Start(*other);
  runtime->busy = true;
  EXPECT_TRUE(Busy(*app));
  EXPECT_TRUE(runtime->running);
  runtime->busy = false;
  EXPECT_TRUE(WaitUntilIdle(*app));
}
TEST_F(VMLifetime, RunningHostRequestCountsAfterItsQueueIsEmpty) {
  auto app = Connect(), other = Connect();
  Start(*other);
  auto pending = std::async(std::launch::async, [&] {
    H::HostTerminalRequestT request;
    request.project = (directory / "project").string();
    request.action = H::TerminalAction::Open;
    return Call(*other, request);
  });
  {
    std::unique_lock lock(runtime->mutex);
    runtime->changed.wait(lock, [&] { return runtime->terminal_started; });
  }
  EXPECT_TRUE(Busy(*app));
  service->Shutdown();
  EXPECT_TRUE(runtime->stopped);
  EXPECT_NO_THROW(pending.get());
}
// The app's Quit releases the host; it does not stop another client's run,
// its project environment or the VM (2026-11-29: an MCP run ended with
// "tsugumid restarted while the run was active").
TEST_F(VMLifetime, ReleaseKeepsAnotherClientsRunningWork) {
  auto app = Connect(), other = Connect();
  Start(*other);
  runtime->busy = true;
  Page(*app, "window");
  Release(*app);
  app.reset();
  AllowChecks();
  EXPECT_EQ(exited.wait_for(0s), std::future_status::timeout);
  EXPECT_TRUE(runtime->running);
  EXPECT_FALSE(runtime->stopped);
  runtime->busy = false;
  EXPECT_TRUE(WaitForExit());
}
TEST_F(VMLifetime, ReleaseKeepsAProjectAnAgentHolds) {
  auto agent = ConnectAgent();
  auto app = Connect();
  Start(*app);
  Release(*app);
  app.reset();
  AllowChecks();
  EXPECT_EQ(exited.wait_for(0s), std::future_status::timeout);
  EXPECT_TRUE(runtime->running);
  agent.reset();
  EXPECT_TRUE(WaitForExit());
}
TEST_F(VMLifetime, ReleaseKeepsAnotherClientsPage) {
  auto app = Connect(), other = Connect();
  Start(*app);
  Page(*app, "window");
  Page(*other, "tab");
  Release(*app);
  AllowChecks();
  EXPECT_EQ(exited.wait_for(0s), std::future_status::timeout);
  other.reset();
  EXPECT_TRUE(WaitForExit());
  EXPECT_FALSE(runtime->stopped);  // main's Shutdown stops it afterwards
}
TEST_F(VMLifetime, ReleaseOfAnUnusedHostEndsIt) {
  auto app = Connect(), idle = Connect();
  Start(*app);
  Page(*app, "window");
  Release(*app);
  AllowChecks();
  EXPECT_TRUE(WaitForExit());
}
TEST_F(VMLifetime, HostClientArrivingAfterReleaseKeepsIt) {
  auto app = Connect();
  Release(*app);
  {
    std::unique_lock lock(check_mutex);
    ASSERT_TRUE(check_changed.wait_for(lock, 5s, [&] { return checking; }));
  }
  auto relaunched = Connect();
  app.reset();
  AllowChecks();
  EXPECT_EQ(exited.wait_for(0s), std::future_status::timeout);
}
TEST(VMLifetimeLane, QueuedAndRunningTasksCountAsWork) {
  Lane lane(1);
  std::mutex mutex;
  std::condition_variable changed;
  bool started = false, release = false;
  ASSERT_TRUE(lane.submit([&]() {
    std::unique_lock lock(mutex);
    started = true;
    changed.notify_all();
    changed.wait(lock, [&] { return release; });
  }));
  {
    std::unique_lock lock(mutex);
    changed.wait(lock, [&] { return started; });
  }
  EXPECT_EQ(lane.pending(), 1);
  EXPECT_FALSE(lane.idle());
  EXPECT_TRUE(lane.submit([]() {}));
  EXPECT_EQ(lane.pending(), 2);
  {
    std::lock_guard lock(mutex);
    release = true;
  }
  changed.notify_all();
  lane.stop();
  EXPECT_TRUE(lane.idle());
  EXPECT_EQ(lane.pending(), 0);
}
}  // namespace
}  // namespace tsugumi::test
