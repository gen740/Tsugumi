#include <gtest/gtest.h>
#include <sys/stat.h>

#include <algorithm>
#include <future>
#include <set>

#include "../agent_fixture_server.hh"
#include "host/decisions.hh"
#include "host/demo_references.hh"
#include "host/failure.hh"
#include "host/registry.hh"
#include "host/settings.hh"
#include "host/state_gate.hh"
#include "host/store.hh"
#include "tsugumi/rpc/transport.hh"

#include "tsugumi/util/flat_file.hh"

namespace tsugumi::test {
namespace HS = Tsugumi::HostState;
// Core failures are forwarded into Host and Agent failures by name.
TEST(HostComponents, FailureCodeNamesEveryCoreFailureKind) {
  for (const auto kind : Tsugumi::Data::EnumValuesFailureKind()) {
    const std::string name = Tsugumi::Data::EnumNameFailureKind(kind);
    const auto code = host::FailureCodeOf(kind);
    if (kind == Tsugumi::Data::FailureKind::unspecified) continue;
    EXPECT_EQ(host::FailureName(code), name);
  }
  EXPECT_EQ(host::FailureCodeNamed("no such failure"),
            host::FailureCode::internal_error);
}

TEST(HostComponents, HostStoreKeepsOnePrivateWalDatabaseForHostTransactions) {
  TemporaryDirectory directory;
  host::HostStore store(directory.path);
  struct stat mode{};
  ASSERT_EQ(::stat((directory.path / "host.sqlite").c_str(), &mode), 0);
  EXPECT_EQ(mode.st_mode & 0777, 0600);
  auto journal = store.db.prepare("PRAGMA journal_mode");
  ASSERT_TRUE(journal.step());
  EXPECT_EQ(journal.text(0), "wal");
  for (const auto* table :
       {"projects", "folders", "decisions", "environment_projects", "project_paths",
        "mcp_calls", "mcp_handoffs", "setting_values", "settings_revision", "secrets"}) {
    auto query = store.db.prepare(
        "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?");
    query.bind(1, table);
    EXPECT_TRUE(query.step()) << table;
  }
  {
    sql::Transaction transaction(store.db);
    store.db.exec(
        "INSERT INTO projects VALUES('p','unix:/p','','P');"
        "INSERT INTO project_paths VALUES('p','/p');"
        "INSERT INTO environment_projects VALUES('env','p')");
  }
  for (const auto* table :
       {"projects", "project_paths", "environment_projects"}) {
    auto query = store.db.prepare(std::string("SELECT count(*) FROM ") + table);
    ASSERT_TRUE(query.step());
    EXPECT_EQ(query.i64(0), 0) << table;
  }
}
TEST(HostComponents, SaveLocksFollowActiveProjectsOnly) {
  TemporaryDirectory directory;
  host::HostStore store(directory.path);
  host::StateGate gate;
  host::ProjectRegistry registry(gate, store.db);
  std::weak_ptr<std::mutex> prior;
  {
    const auto first = registry.SaveMutex("first");
    prior = first;
    EXPECT_EQ(first, registry.SaveMutex("first"));
    EXPECT_NE(first, registry.SaveMutex("second"));
  }
  EXPECT_TRUE(prior.expired());
}

TEST(HostComponents, LargeApprovalListsPageWithinTheRpcFrame) {
  namespace A = Tsugumi::Agent;
  TemporaryDirectory directory;
  host::HostStore store(directory.path);
  host::StateGate gate;
  host::ProjectRegistry registry(gate, store.db);
  host::Decisions decisions{store.db, registry,
                            [](const auto&, const auto&) {}};
  std::lock_guard lock(gate.mutex);
  Tsugumi::HostState::OperationApprovalT approval;
  approval.project = "project";
  approval.arguments_digest = "digest";
  approval.permissions = {"network fetch"};
  approval.tool = "old request";
  for (int i = 0; i < 501; ++i)
    decisions.Request("session", std::to_string(i), approval);
  store.db.exec("UPDATE decisions SET state='allowed'");
  approval.tool.assign(480 * 1024, 'p');
  for (int i = 0; i < 40; ++i) {
    const auto decision = decisions.Request("session",
                                            "large-call-" + std::to_string(i),
                                            approval);
    if (i == 0) {
      auto answer =
          store.db.prepare("UPDATE decisions SET state='allowed' WHERE id=?");
      answer.bind(1, decision).run();
    }
  }
  approval.tool = "preview";
  const auto recent = decisions.Request("session", "operation-call", approval);
  const auto list = [&](A::DecisionListRequestT value) {
    flatbuffers::FlatBufferBuilder b;
    const auto request =
        A::CreateRequest(b, A::RequestPayload::DecisionListRequest,
                         A::DecisionListRequest::Pack(b, &value).Union());
    A::FinishMessageBuffer(
        b, A::CreateMessage(b, 1, A::Payload::Request, request.Union()));
    RequestIn in;
    in.request_id = 1;
    in.frame = std::make_shared<const std::string>(
        reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize());
    return decisions.Handle(in, true);
  };
  const auto parse = [](const std::string& reply) {
    return A::GetMessage(reply.data())
        ->payload_as_Reply()
        ->value_as_DecisionList();
  };
  for (const bool pending_only : {false, true}) {
    A::DecisionListRequestT filter;
    filter.project_id = "project";
    filter.pending_only = pending_only;
    std::set<std::string> ids;
    size_t pages = 0;
    do {
      const auto reply = list(filter);
      EXPECT_LE(reply.size(), TransportLimits{}.max_frame_bytes);
      const auto* page = parse(reply);
      ASSERT_NE(page, nullptr);
      ASSERT_NE(page->decisions(), nullptr);
      for (const auto* entry : *page->decisions()) {
        EXPECT_TRUE(ids.insert(entry->id()->str()).second);
        EXPECT_EQ(entry->project_id()->str(), "project");
        if (pending_only) EXPECT_EQ(entry->state(), Tsugumi::Agent::DecisionState::pending);
      }
      filter.cursor = page->next_cursor();
      ++pages;
    } while (filter.cursor);
    EXPECT_GT(pages, 1u);
    EXPECT_EQ(ids.size(), pending_only ? 40u : 542u);
    EXPECT_TRUE(ids.contains(recent));
  }
  A::DecisionListRequestT filter;
  filter.request_id = recent;
  const auto exact = list(filter);
  const auto* listed = parse(exact);
  ASSERT_EQ(listed->decisions()->size(), 1u);
  EXPECT_EQ(listed->decisions()->Get(0)->call_id()->str(), "operation-call");

  const auto global = list({});
  EXPECT_NE(parse(global)->next_cursor(), 0);
  // What waits is named for an agent without a UI.
  try {
    decisions.Claim(recent);
    ADD_FAILURE() << "A pending decision was claimed";
  } catch (const host::Failure& failure) {
    EXPECT_EQ(failure.code, Tsugumi::Service::FailureCode::decision_required);
    EXPECT_EQ(failure.request_id, recent);
    EXPECT_TRUE(
        std::string(failure.what()).contains("approval in Tsugumi: preview"))
        << failure.what();
  }
}

TEST(HostComponents, OnlyAnIdenticalRetryCanClaimAnApprovalOnce) {
  TemporaryDirectory directory;
  host::HostStore store(directory.path);
  host::StateGate gate;
  host::ProjectRegistry registry(gate, store.db);
  std::lock_guard lock(gate.mutex);
  int notifications = 0;
  host::Decisions decisions{store.db, registry,
                            [&](const auto&, const auto&) { ++notifications; }};
  Tsugumi::HostState::OperationApprovalT approval;
  approval.tool = "project_save";
  approval.project = "project";
  approval.arguments_digest = "digest";
  approval.permissions = {"network fetch"};
  const auto id = decisions.Request("session", "call", approval);
  EXPECT_THROW(decisions.Claim(id), host::Failure);
  store.db.exec("UPDATE decisions SET state='allowed'");
  EXPECT_EQ(decisions.Request("session", "call", approval), id);
  approval.permissions.push_back("host_folder_read fetch data");
  EXPECT_THROW(decisions.Request("session", "call", approval), host::Failure);
  EXPECT_EQ(notifications, 1);
  EXPECT_NO_THROW(decisions.Claim(id));
  EXPECT_THROW(decisions.Claim(id), host::Failure);
}

TEST(HostComponents, DecisionSummaryNamesWhatWaits) {
  Tsugumi::HostState::OperationApprovalT approval;
  approval.tool = "project_save";
  approval.permissions = {"network fetch", "secret fetch token"};
  EXPECT_EQ(host::Decisions::Summary(approval),
            "project_save gives Cards: network fetch, secret fetch token");
}

TEST(HostComponents, DemoReferencesKeepTheConfiguredRootAndReadLimit) {
  host::DemoReferences absent({});
  EXPECT_EQ(absent.List(), "[]");
  EXPECT_THROW(absent.Read("example.md"), host::Failure);
  TemporaryDirectory directory;
  Write(directory.path / "example.md", "reference");
  host::DemoReferences demos(directory.path);
  EXPECT_EQ(demos.ListFiles(), R"(["example.md"])");
  Write(
      directory.path / "ja/index.json",
      R"({"demos":[{"id":"sample","path":"sample","title":"Sample","description":"One line"}]})");
  EXPECT_EQ(
      demos.List(),
      R"([{"description":"One line","name":"Sample","path":"ja/sample"}])");
  EXPECT_EQ(demos.Read("example.md"), "reference");
  Write(directory.path / "ja/sample/definitions/a/src/main.py", "");
  EXPECT_EQ(demos.Read("ja/sample"), R"(["definitions/a/src/main.py"])");
  EXPECT_THROW(demos.Read("../example.md"), host::Failure);
  EXPECT_THROW(demos.Read("/example.md"), host::Failure);
  Write(directory.path / "boundary.md", std::string(1u << 20, 'x'));
  EXPECT_EQ(demos.Read("boundary.md").size(), 1u << 20);
  Write(directory.path / "large.md", std::string((1u << 20) + 1, 'x'));
  try {
    demos.Read("large.md");
    FAIL() << "Oversized demo was accepted";
  } catch (const host::Failure& error) {
    EXPECT_EQ(error.code, Tsugumi::Service::FailureCode::limit_exceeded);
  }
}
TEST(HostComponents,
     RegistryKeepsEnvironmentRegistrationAtomicAndRetainsLocations) {
  TemporaryDirectory directory;
  const auto root = directory.path / "project";
  const auto other = directory.path / "other";
  Write(root / ".tsugumi/project-id", "project");
  Write(other / ".tsugumi/project-id", "other");
  host::HostStore store(directory.path);
  host::StateGate gate;
  host::ProjectRegistry registry(gate, store.db);
  std::lock_guard lock(gate.mutex);
  Tsugumi::Host::EnvironmentStateT ready;
  ready.key = "env";
  ready.project_id = "project";
  ready.project = root.string();
  ready.endpoint = "ws://localhost:1/rpc";
  ready.unix_socket = "/tmp/project.sock";
  ready.token = "capability";
  auto attached = std::make_unique<Tsugumi::Host::AttachedRootT>();
  attached->host_path = "/etc";
  attached->execution_path = (directory.path / "mounted-mac-etc").string();
  const auto mounted = attached->execution_path;
  ready.attached_roots.push_back(std::move(attached));
  registry.RegisterReady(ready);
  EXPECT_EQ(registry.AttachedRoot("project", "/etc"), mounted);
  host::ProjectRegistry restored(gate, store.db);
  EXPECT_EQ(restored.AttachedRoot("project", "/etc"), mounted);
  EXPECT_THROW(registry.AttachedRoot("project", "/unmounted"), host::Failure);
  EXPECT_EQ(registry.Lookup("project").endpoint, "unix:/tmp/project.sock");
  EXPECT_EQ(registry.Lookup("project").token, "capability");
  EXPECT_EQ(registry.Root("project"), root);
  store.db.exec(
      "CREATE TRIGGER reject_location BEFORE INSERT ON project_paths "
      "WHEN NEW.id='other' BEGIN SELECT RAISE(ABORT,'fixture'); END");
  auto failed = ready;
  failed.key = "failed";
  failed.project_id = "other";
  failed.project = other.string();
  EXPECT_THROW(registry.RegisterReady(failed), sql::Error);
  EXPECT_THROW(registry.Lookup("other"), host::Failure);
  auto absent =
      store.db.prepare("SELECT 1 FROM environment_projects WHERE key='failed'");
  EXPECT_FALSE(absent.step());
  registry.UnregisterEnvironment("env");
  EXPECT_THROW(registry.Lookup("project"), host::Failure);
  auto location =
      store.db.prepare("SELECT path FROM project_paths WHERE id='project'");
  ASSERT_TRUE(location.step());
  EXPECT_EQ(location.text(0), root.string());
}
TEST(HostComponents, RegistryReplacesCanonicalPathAtRegistration) {
  namespace H = Tsugumi::Host;
  TemporaryDirectory directory;
  const auto root = directory.path / "project";
  Write(root / ".tsugumi/project-id", "old");
  host::HostStore store(directory.path);
  host::StateGate gate;
  host::ProjectRegistry registry(gate, store.db);
  const auto register_project = [&](const std::string& id,
                                    const std::filesystem::path& path) {
    H::RegisterProjectRequestT request;
    request.project_id = id;
    request.endpoint = "unix:/project";
    request.path = path.string();
    flatbuffers::FlatBufferBuilder builder;
    builder.Finish(H::RegisterProjectRequest::Pack(builder, &request));
    registry.RegisterProject(*flatbuffers::GetRoot<H::RegisterProjectRequest>(
        builder.GetBufferPointer()));
  };
  register_project("old", root);
  Write(root / ".tsugumi/project-id", "new");
  host::ProjectRegistry restored(gate, store.db);
  EXPECT_NO_THROW(restored.Lookup("old"));
  const auto alias = directory.path / "alias";
  std::filesystem::create_directory_symlink(root, alias);
  register_project("new", alias);
  EXPECT_FALSE(restored.Location("old").has_value());
  EXPECT_EQ(restored.Root("new"), std::filesystem::canonical(root));
  EXPECT_THROW(restored.Lookup("old"), host::Failure);
}

TEST(HostComponents,
     RegistryKeepsProjectAndFolderIdentitiesBoundToTheirLocations) {
  namespace H = Tsugumi::Host;
  TemporaryDirectory directory;
  const auto root = directory.path / "project";
  const auto other = directory.path / "other";
  Write(root / ".tsugumi/project-id", "project");
  Write(other / ".tsugumi/project-id", "other");
  host::HostStore store(directory.path);
  host::StateGate gate;
  host::ProjectRegistry registry(gate, store.db);
  std::lock_guard lock(gate.mutex);
  const auto register_project = [&](const H::RegisterProjectRequestT& input) {
    flatbuffers::FlatBufferBuilder builder;
    builder.Finish(H::RegisterProjectRequest::Pack(builder, &input));
    registry.RegisterProject(*flatbuffers::GetRoot<H::RegisterProjectRequest>(
        builder.GetBufferPointer()));
  };
  H::RegisterProjectRequestT project;
  project.project_id = "project";
  project.endpoint = "http://unsupported";
  project.path = root.string();
  EXPECT_THROW(register_project(project), host::Failure);
  project.endpoint = "unix:/project";
  project.token = "secret";
  EXPECT_NO_THROW(register_project(project));
  EXPECT_EQ(registry.Lookup("project").token, "secret");
  project.path = other.string();
  EXPECT_THROW(register_project(project), host::Failure);
  // A copied folder with the same identity is refused, naming the folder
  // that holds the registration.
  try {
    registry.ReserveLocation("project", std::filesystem::canonical(other));
    ADD_FAILURE() << "a second folder for one identity was accepted";
  } catch (const host::Failure& failure) {
    EXPECT_EQ(failure.code, Tsugumi::Service::FailureCode::conflict);
    EXPECT_TRUE(std::string_view(failure.what())
                    .contains(std::filesystem::canonical(root).string()));
  }
  const auto register_folder = [&](const H::RegisterFolderRequestT& input) {
    flatbuffers::FlatBufferBuilder builder;
    builder.Finish(H::RegisterFolderRequest::Pack(builder, &input));
    registry.RegisterFolder(*flatbuffers::GetRoot<H::RegisterFolderRequest>(
        builder.GetBufferPointer()));
  };
  H::RegisterFolderRequestT folder;
  folder.project_id = "project";
  folder.resource_id = "folder:attached";
  folder.folder = root.string();
  EXPECT_NO_THROW(register_folder(folder));
  EXPECT_NO_THROW(register_folder(folder));
  folder.folder = other.string();
  EXPECT_THROW(register_folder(folder), host::Failure);
}
}  // namespace tsugumi::test
