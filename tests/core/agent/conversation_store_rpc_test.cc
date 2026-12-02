#include <sqlite3.h>
#ifdef __APPLE__
#include <libproc.h>
#include <sys/sysctl.h>
#endif
#include <signal.h>
#include <sys/types.h>

#include <fstream>
#include <map>
#include <thread>
#include <sstream>

#include "project_fixture.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/sqlite.hh"

namespace tsugumi::test {
namespace {

// Inspect the public on-disk boundary, without linking Agent implementation
// APIs.
auto Scalar(const std::filesystem::path& path, const std::string& sql)
    -> int64_t {
  sqlite3* raw = nullptr;
  const auto opened =
      sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
  std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw,
                                                              sqlite3_close);
  if (opened != SQLITE_OK)
    throw std::runtime_error("cannot inspect " + path.string());
  sqlite3_stmt* statement = nullptr;
  if (sqlite3_prepare_v2(raw, sql.c_str(), -1, &statement, nullptr) !=
      SQLITE_OK)
    throw std::runtime_error(sqlite3_errmsg(raw));
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query(
      statement, sqlite3_finalize);
  if (sqlite3_step(statement) != SQLITE_ROW)
    throw std::runtime_error(sqlite3_errmsg(raw));
  return sqlite3_column_int64(statement, 0);
}

auto ParentOf(pid_t pid) -> pid_t {
#ifdef __APPLE__
  kinfo_proc info{};
  size_t size = sizeof info;
  int name[] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
  if (::sysctl(name, 4, &info, &size, nullptr, 0) != 0 || size == 0) return -1;
  return info.kp_eproc.e_ppid;
#else
  std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
  std::string stat;
  std::getline(in, stat);
  const auto end = stat.rfind(')');
  if (end == std::string::npos) return -1;
  std::istringstream fields(stat.substr(end + 2));
  std::string state;
  pid_t parent = -1;
  fields >> state >> parent;
  return parent;
#endif
}

// The Agent process a host started.
auto AgentOf(pid_t host) -> pid_t {
#ifdef __APPLE__
  std::vector<pid_t> children(64);
  const int count = ::proc_listchildpids(
      host, children.data(), static_cast<int>(children.size() * sizeof(pid_t)));
  for (int i = 0; i < count; ++i) {
    char path[PROC_PIDPATHINFO_MAXSIZE];
    if (::proc_pidpath(children[i], path, sizeof path) > 0 &&
        std::string_view(path).ends_with("/tsugumi-agentd"))
      return children[i];
  }
#else
  for (const auto& entry : std::filesystem::directory_iterator("/proc")) {
    const auto name = entry.path().filename().string();
    if (name.empty() || !std::isdigit(static_cast<unsigned char>(name[0])))
      continue;
    const pid_t pid = std::stoi(name);
    std::error_code error;
    const auto exe = std::filesystem::read_symlink(entry.path() / "exe", error);
    if (!error && exe.filename() == "tsugumi-agentd" && ParentOf(pid) == host)
      return pid;
  }
#endif
  return -1;
}

// A conversation file's records, with batch lines expanded.
auto Records(const std::filesystem::path& path) -> std::vector<json::Members> {
  std::vector<json::Members> records;
  std::ifstream in(path);
  for (std::string line; std::getline(in, line);) {
    if (line.starts_with('['))
      for (const auto& record : json::Array(line))
        records.push_back(json::Object(record));
    else
      records.push_back(json::Object(line));
  }
  return records;
}
auto CountRecords(const std::filesystem::path& path, std::string_view type)
    -> size_t {
  return std::ranges::count_if(Records(path), [&](const auto& record) {
    return json::Text(record, "type") == type;
  });
}
// Each turn's last recorded state.
auto TurnStates(const std::filesystem::path& path)
    -> std::map<std::string, std::string> {
  std::map<std::string, std::string> states;
  for (const auto& record : Records(path))
    if (json::Text(record, "type") == "turn")
      states[json::Text(record, "id")] = json::Text(record, "state");
  return states;
}
auto Files(const std::filesystem::path& folder) -> size_t {
  if (!std::filesystem::exists(folder)) return 0;
  return static_cast<size_t>(std::ranges::distance(
      std::filesystem::directory_iterator(folder),
      std::filesystem::directory_iterator()));
}

class ConversationStoreFixture : public AgentProjectFixture {
 protected:
  auto Register(const std::filesystem::path& folder,
                client::Connection& connection) -> Reply {
    return Call(
        connection, H::RequestPayload::RegisterProjectRequest, [&](Builder& b) {
          return H::CreateRegisterProjectRequest(
                     b, b.CreateString(project_id),
                     b.CreateString("unix:" +
                                    JsonString(project_ready, "/unix_socket")),
                     b.CreateString(JsonString(project_ready, "/token")),
                     b.CreateString("Project conversations"),
                     b.CreateString(folder.string()))
              .Union();
        });
  }
  auto StopAgent() -> void {
    host.reset();
    external.reset();
    human.reset();
    service.Stop();
  }
  auto List(const std::string& project = {}) -> Reply {
    return Call(
        *human, A::RequestPayload::ConversationListRequest, [&](Builder& b) {
          return A::CreateConversationListRequest(b, b.CreateString(project))
              .Union();
        });
  }
  auto Delete(const std::string& id) -> Reply {
    return Call(
        *human, A::RequestPayload::ConversationDeleteRequest, [&](Builder& b) {
          return A::CreateConversationDeleteRequest(b, b.CreateString(id))
              .Union();
        });
  }
};

TEST_F(ConversationStoreFixture, AFailedFinalWriteLeavesTurnResumable) {
  ModelServer model;
  Configure(model);
  StartProject();
  const auto conversation = Conversation("failed-finalization");
  const auto file = directory.path /
                    "project/.tsugumi/sessions/failed-finalization.jsonl";
  model.Queue(AnthropicText("First result."), true);
  ASSERT_TRUE(Send(conversation, "Finish and recover.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(1));
  // The disk refuses every write after the turn started.
  std::filesystem::permissions(file, std::filesystem::perms::owner_read);
  model.Release();
  WaitUntilIdle(conversation);
  const auto after_failure = Get(conversation, true);
  ASSERT_TRUE(after_failure.Code().empty()) << after_failure.View();
  ASSERT_TRUE(
      after_failure.Value()->value_as_ConversationResult()->resumable());
  std::filesystem::permissions(file, std::filesystem::perms::owner_read |
                                         std::filesystem::perms::owner_write);

  model.Queue(AnthropicText("Recovered result."));
  const auto resumed = Call(
      *human, A::RequestPayload::ConversationActionRequest, [&](Builder& b) {
        return A::CreateConversationActionRequest(
                   b, b.CreateString(conversation), A::Action::Resume)
            .Union();
      });
  ASSERT_TRUE(resumed.Code().empty()) << resumed.View();
  ASSERT_TRUE(model.WaitForRequests(2));
  WaitUntilIdle(conversation);
  const auto states = TurnStates(file);
  ASSERT_EQ(states.size(), 1u);
  EXPECT_EQ(states.begin()->second, "finished");
}

TEST_F(ConversationStoreFixture,
       TheHostStartsTheAgentAgainAndItsTurnIsInterrupted) {
  ModelServer model;
  Configure(model);
  StartProject();
  const auto conversation = Conversation("agent-restart");
  model.Queue(AnthropicText("Never delivered."), true);
  ASSERT_TRUE(Send(conversation, "Work until the Agent stops.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(1));
  const auto agent = AgentOf(service.Pid());
  ASSERT_GT(agent, 0);
  // The Agent process dies in the middle of a turn; hostd stays up.
  ASSERT_EQ(::kill(agent, SIGKILL), 0);
  model.Release();
  // The next request starts a new Agent process, which finds the turn
  // interrupted in the conversation file.
  Reply state = Get(conversation, true);
  for (int i = 0; i < 100 && state.Code() == "unavailable"; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    state = Get(conversation, true);
  }
  ASSERT_TRUE(state.Code().empty()) << state.View();
  EXPECT_TRUE(state.Value()->value_as_ConversationResult()->resumable());
  const auto restarted = AgentOf(service.Pid());
  EXPECT_GT(restarted, 0);
  EXPECT_NE(restarted, agent);
  model.Queue(AnthropicText("Resumed after the restart."));
  const auto resumed = Call(
      *human, A::RequestPayload::ConversationActionRequest, [&](Builder& b) {
        return A::CreateConversationActionRequest(
                   b, b.CreateString(conversation), A::Action::Resume)
            .Union();
      });
  ASSERT_TRUE(resumed.Code().empty()) << resumed.View();
  EXPECT_TRUE(WaitUntilIdle(conversation).contains("Resumed after the restart."));
}

TEST_F(ConversationStoreFixture,
       ProjectRecordsAndDeletionUseTheProjectDatabase) {
  ModelServer model;
  model.Queue(AnthropicText("HOME_RECORD"));
  model.Queue(AnthropicText("PROJECT_RECORD FIXTURE_API_KEY"));
  Configure(model);
  ASSERT_TRUE(
      StoreKey(Tsugumi::Service::ProviderId::anthropic, "FIXTURE_API_KEY")
          .Code()
          .empty());
  const auto home = Conversation("home-record");
  ASSERT_TRUE(Send(home, "Keep the Home conversation.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(1));
  WaitUntilIdle(home);
  StartProject();
  const auto conversation = Conversation("project-record");
  ASSERT_TRUE(Inspect(conversation).Code().empty());
  ASSERT_TRUE(Send(conversation, "PROJECT_RECORD FIXTURE_API_KEY " +
                                     JsonString(project_ready, "/token") + " " +
                                     JsonString(ready, "/user_token") + " " +
                                     JsonString(ready, "/external_token"))
                  .Code()
                  .empty());
  ASSERT_TRUE(model.WaitForRequests(2));
  const auto state = WaitUntilIdle(conversation);
  EXPECT_NE(state.find("[redacted]"), state.npos);
  const auto sessions = directory.path / "project/.tsugumi/sessions";
  const auto local = sessions / "project-record.jsonl";
  const auto host_db = directory.path / "state/host.sqlite";
  for (const auto* type :
       {"conversation", "turn", "receipt", "event", "binding", "context",
        "resource"})
    EXPECT_GT(CountRecords(local, type), 0u) << type;
  EXPECT_FALSE(std::filesystem::exists(directory.path /
                                       "state/sessions/project-record.jsonl"));
  // The host database keeps no conversation records.
  EXPECT_EQ(Scalar(host_db,
                   "SELECT count(*) FROM sqlite_master WHERE name LIKE "
                   "'conversation%'"),
            0);
  EXPECT_TRUE(
      std::filesystem::exists(directory.path / "state/sessions/home-record.jsonl"));
  EXPECT_FALSE(std::filesystem::exists(sessions / "home-record.jsonl"));
  EXPECT_FALSE(Read(local).contains("FIXTURE_API_KEY"));
  EXPECT_TRUE(List(project_id).View().contains(conversation));
  ASSERT_TRUE(Delete(conversation).Code().empty());
  EXPECT_EQ(Get(conversation, true).Code(), "not_found");
  EXPECT_EQ(List(project_id).View(), "[]");
  EXPECT_EQ(Files(sessions), 0u);
  EXPECT_EQ(Scalar(host_db,
                   "SELECT count(*) FROM decisions WHERE "
                   "conversation='project-record'"),
            0);
  EXPECT_TRUE(Get(home).View().contains("HOME_RECORD"));
  EXPECT_EQ(Conversation("project-record"), conversation);
  EXPECT_TRUE(Inspect(conversation).Code().empty());
}

TEST_F(ConversationStoreFixture,
       CopiedProjectKeepsHistoryButNoHostAuthorityOrSettings) {
  ModelServer model;
  for (int index = 0; index < 3; ++index)
    model.Queue(AnthropicText(
        "PORTABLE_EVIDENCE [Run](run:00000000-0000-4000-8000-000000000001)"));
  model.Queue(AnthropicText("## Goal\nA summary of the earlier work."));
  Configure(model);
  const auto home = Conversation("home-does-not-travel");
  StartProject();
  const auto conversation = Conversation("portable-history");
  ASSERT_TRUE(Inspect(conversation).Code().empty());
  for (int index = 0; index < 3; ++index) {
    ASSERT_TRUE(Send(conversation, "Keep this work.",
                     "portable-turn-" + std::to_string(index))
                    .Code()
                    .empty());
    ASSERT_TRUE(model.WaitForRequests(index + 1));
    WaitUntilIdle(conversation);
  }
  const auto compacted = Call(
      *human, A::RequestPayload::ConversationActionRequest, [&](Builder& b) {
        return A::CreateConversationActionRequest(
                   b, b.CreateString(conversation), A::Action::Compact)
            .Union();
      });
  ASSERT_TRUE(compacted.Code().empty());
  ASSERT_TRUE(model.WaitForRequests(4));
  WaitUntilIdle(conversation);
  const auto original = Get(conversation, true);
  const auto before = original.View();
  const auto transcript = test::View(
      original.Value()->value_as_ConversationResult()->conversation());
  const auto events = Events(conversation, true).View();
  const auto local =
      directory.path / "project/.tsugumi/sessions/portable-history.jsonl";
  ASSERT_GT(original.Value()
                ->value_as_ConversationResult()
                ->conversation()
                ->archive()
                ->size(),
            0u);
  StopAgent();
  project.Stop();
  const auto copy = directory.path / "copied-project";
  std::filesystem::copy(directory.path / "project", copy,
                        std::filesystem::copy_options::recursive);
  std::filesystem::remove_all(directory.path / "state");
  StartHost();
  EXPECT_EQ(List().View(), "[]");
  ASSERT_TRUE(Register(copy, *host).Code().empty());
  EXPECT_EQ(Get(conversation, true).View(), before);
  EXPECT_EQ(Events(conversation, true).View(), events);
  EXPECT_EQ(Get(home, true).Code(), "not_found");
  // Decisions belong to the host that asked them; none travel with a copy.
  const auto access =
      Call(*human, A::RequestPayload::DecisionListRequest, [&](Builder& b) {
        return A::CreateDecisionListRequest(b, b.CreateString(conversation))
            .Union();
      });
  ASSERT_TRUE(access.Code().empty());
  const auto* decisions = access.Value()->value_as_DecisionList()->decisions();
  EXPECT_TRUE(!decisions || decisions->size() == 0);
  EXPECT_EQ(test::View(Get(conversation)
                           .Value()
                           ->value_as_ConversationResult()
                           ->conversation()),
            transcript);
  EXPECT_EQ(model.Requests().size(), 4u);
  ASSERT_TRUE(Delete(conversation).Code().empty());
  EXPECT_EQ(Files(copy / ".tsugumi/sessions"), 0u);
  EXPECT_TRUE(std::filesystem::exists(local));
}

TEST_F(ConversationStoreFixture,
       HostResetKeepsProjectConversationsAndForgetsHome) {
  const auto home = Conversation("home-reset");
  StartProject();
  const auto conversation = Conversation("project-reset", true);
  StopAgent();
  std::filesystem::remove_all(directory.path / "state");
  StartHost();
  ASSERT_TRUE(Register(directory.path / "project", *host).Code().empty());
  EXPECT_EQ(JsonString(Get(conversation, true).View(), "/conversation/id"),
            conversation);
  EXPECT_EQ(Get(home, true).Code(), "not_found");
  EXPECT_EQ(JsonString(List(project_id).View(), "/0/id"), conversation);
}

TEST_F(ConversationStoreFixture,
       ASecondHostCannotWriteTheSameProjectUntilTheFirstStops) {
  StartProject();
  const auto conversation = Conversation("locked-project", true);
  const auto duplicate = directory.path / "duplicate-location";
  std::filesystem::create_directories(duplicate);
  EXPECT_EQ(Register(duplicate, *host).Code(), "conflict");
  EXPECT_EQ(JsonString(Get(conversation, true).View(), "/conversation/id"),
            conversation);
  ChildProcess other;
  other.Start(
      {TSUGUMI_HOST_BINARY, "--state-dir",
       (directory.path / "other-state").string(), "--unix",
       (directory.path / "other.sock").string(), "--listen", "127.0.0.1:0"},
      directory.path / "other.log");
  const auto original_ready = ready;
  ready = Readiness(other, directory.path / "other-state/host.ready",
                    directory.path / "other.log");
  auto other_human = Connect(true);
  auto other_host = ConnectHost();
  ready = original_ready;
  ASSERT_TRUE(Register(directory.path / "project", *other_host).Code().empty());
  const auto get = [&] {
    return Call(*other_human, A::RequestPayload::ConversationGetRequest,
                [&](Builder& b) {
                  return A::CreateConversationGetRequest(
                             b, b.CreateString(conversation))
                      .Union();
                });
  };
  const auto create = [&] {
    return Call(*other_human, A::RequestPayload::ConversationCreateRequest,
                [&](Builder& b) {
                  return A::CreateConversationCreateRequest(
                             b, b.CreateString("second-host-record"),
                             b.CreateString(project_id))
                      .Union();
                });
  };
  // An unscoped lookup skips the locked project and reports it in the host log.
  EXPECT_EQ(get().Code(), "not_found");
  const auto blocked = create();
  ASSERT_EQ(blocked.Code(), "busy");
  const auto* failure = blocked.Failure();
  const auto* owner = failure->conversation_lock();
  ASSERT_NE(owner, nullptr);
  ASSERT_NE(owner->application(), nullptr);
  EXPECT_EQ(owner->application()->str(), "Tsugumi RPC fixture");
  // The first host's Agent process holds the project's conversations.
  EXPECT_EQ(ParentOf(static_cast<pid_t>(owner->pid())), service.Pid());
  EXPECT_TRUE(failure->message()->str().contains(
      "Tsugumi RPC fixture (PID " + std::to_string(owner->pid()) +
      ") has this project's conversations open. Quit it"));
  const auto list = Call(
      *other_human, A::RequestPayload::ConversationListRequest,
      [&](Builder& b) {
        return A::CreateConversationListRequest(b, b.CreateString(project_id))
            .Union();
      });
  ASSERT_EQ(list.Code(), "busy");
  ASSERT_NE(list.Failure()->conversation_lock(), nullptr);
  EXPECT_EQ(list.Failure()->conversation_lock()->pid(), owner->pid());
  EXPECT_EQ(Files(directory.path / "project/.tsugumi/sessions"), 1u);
  StopAgent();
  EXPECT_EQ(JsonString(get().View(), "/conversation/id"), conversation);
  EXPECT_TRUE(create().Code().empty());
}

TEST_F(ConversationStoreFixture,
       BrokenProjectDoesNotBlockCreatingListingOrSendingElsewhere) {
  ModelServer model;
  model.Queue(AnthropicText("HEALTHY_PROJECT_REPLY"));
  Configure(model);
  StartProject();
  const auto existing = Conversation("existing-healthy");
  StopAgent();
  const auto broken = directory.path / "broken";
  Write(broken / ".tsugumi/project-id", "broken");
  std::filesystem::copy(directory.path / "project/.tsugumi/sessions",
                        broken / ".tsugumi/sessions");
  StartHost();
  const auto register_project = [&](const std::string& id,
                                    const std::filesystem::path& folder) {
    return Call(
        *host, H::RequestPayload::RegisterProjectRequest, [&](Builder& b) {
          return H::CreateRegisterProjectRequest(
                     b, b.CreateString(id), b.CreateString("unix:/unused"), 0,
                     0, b.CreateString(folder.string()))
              .Union();
        });
  };
  ASSERT_TRUE(register_project("broken", broken).Code().empty());
  const auto stale = directory.path / "stale";
  Write(stale / ".tsugumi/project-id", "stale");
  ASSERT_TRUE(register_project("stale", stale).Code().empty());
  Write(stale / ".tsugumi/project-id", "replacement");
  // The healthy database is initially unopened after the restart.
  const auto conversation = Conversation("created-healthy");
  ASSERT_EQ(conversation, "created-healthy");
  EXPECT_TRUE(List(project_id).View().contains(conversation));
  ASSERT_TRUE(
      Send(conversation, "Answer in the healthy project.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(1));
  EXPECT_TRUE(WaitUntilIdle(conversation).contains("HEALTHY_PROJECT_REPLY"));
  EXPECT_TRUE(List().View().contains(conversation));
  const auto failure = List("broken");
  ASSERT_EQ(failure.Code(), "conversation_identity_mismatch");
  EXPECT_EQ(Files(broken / ".tsugumi/sessions"), 1u);
  EXPECT_TRUE(List("stale").Code().empty());
  const auto log = Read(directory.path / "host.log");
  EXPECT_TRUE(log.contains("broken"));
}

TEST_F(ConversationStoreFixture,
       RecreatedProjectIdentitySupersedesItsOldRegistration) {
  StartProject();
  const auto old = project_id;
  Conversation("old-record", true);
  project.Stop();
  const auto root = directory.path / "project";
  std::filesystem::rename(root / ".tsugumi", root / "saved-state");
  Write(root / ".tsugumi/project-id", "replacement-pending");
  EXPECT_TRUE(List(old).Code().empty());
  std::filesystem::remove(root / ".tsugumi/project-id");
  StartProject();
  ASSERT_NE(project_id, old);
  EXPECT_EQ(Conversation("new-record", true), "new-record");
  EXPECT_TRUE(List(project_id).View().contains("new-record"));
  EXPECT_EQ(Scalar(directory.path / "state/host.sqlite",
                   "SELECT count(*) FROM project_paths"),
            1);
  EXPECT_EQ(Scalar(directory.path / "state/host.sqlite",
                   "SELECT count(*) FROM projects"),
            1);
  EXPECT_EQ(Files(root / "saved-state/sessions"), 1u);
}

TEST_F(ConversationStoreFixture, AConversationCannotBeReboundToAnotherProject) {
  const auto home = Conversation("fixed-home", true);
  StartProject();
  const auto rebound = Call(
      *human, A::RequestPayload::ConversationCreateRequest, [&](Builder& b) {
        return A::CreateConversationCreateRequest(b, b.CreateString(home),
                                                  b.CreateString(project_id))
            .Union();
      });
  EXPECT_EQ(rebound.Code(), "conflict");
  EXPECT_EQ(JsonString(Get(home, true).View(), "/project_id"), "");
  EXPECT_EQ(List(project_id).View(), "[]");
}

TEST_F(ConversationStoreFixture, ProjectStateSymlinksAreRejected) {
  StartProject();
  const auto outside = directory.path / "outside-sessions";
  Write(outside / "keep", "KEEP_OUTSIDE_STATE");
  std::filesystem::create_directory_symlink(
      outside, directory.path / "project/.tsugumi/sessions");
  const auto reply = Call(*human, A::RequestPayload::ConversationCreateRequest,
                          [&](Builder& b) {
                            return A::CreateConversationCreateRequest(
                                       b, b.CreateString("linked-state"),
                                       b.CreateString(project_id))
                                .Union();
                          });
  EXPECT_EQ(reply.Code(), "invalid_request");
  EXPECT_EQ(Read(outside / "keep"), "KEEP_OUTSIDE_STATE");
  EXPECT_EQ(Files(outside), 1u);
}

}  // namespace
}  // namespace tsugumi::test
