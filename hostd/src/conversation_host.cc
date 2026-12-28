#include "host/conversation_host.hh"

#include "agent/tools.hh"
#include "host/decisions.hh"
#include "host/identifiers.hh"
#include "host/settings.hh"
#include "host/skills.hh"
#include "host/state_file.hh"
#include "tsugumi/util/flat_file.hh"

namespace tsugumi::host {
auto ConversationHostFor(sql::Db& db, ProjectRegistry& registry)
    -> agent::ConversationHost {
  agent::ConversationHost out;
  out.location = [&registry](const std::string& project) {
    return registry.Location(project);
  };
  out.locations = [&registry] { return registry.Locations(); };
  out.lookup = [&registry](const std::string& project) {
    registry.Lookup(project);
  };
  out.allocate_id = [&db] { return AllocateId(db, "conversation"); };
  out.approvals = [&db](const std::string& conversation) {
    std::vector<agent::ConversationHost::Approval> rows;
    auto q = db.prepare(
        "SELECT call,approval,state FROM decisions WHERE conversation=? "
        "ORDER BY rowid");
    q.bind(1, conversation);
    while (q.step())
      rows.push_back({q.text(0),
                      Decisions::Preview(Decisions::ReadApproval(q.blob(1))),
                      q.text(2)});
    return rows;
  };
  out.forget = [&db](const std::string& conversation) {
    sql::Transaction tx(db);
    for (const auto* table : {"providers", "skill_catalogs", "decisions"}) {
      auto q = db.prepare(std::string("DELETE FROM ") + table +
                          " WHERE conversation=?");
      q.bind(1, conversation).run();
    }
    tx.commit();
  };
  return out;
}

auto ConfigureProvider(sql::Db& db, const std::string& id,
                       const Tsugumi::Service::ProviderSelectionT& selection)
    -> void {
  db.prepare("INSERT OR REPLACE INTO providers VALUES(?,?)")
      .bind(1, id)
      .bind_blob(2,
                 flat::encode<Tsugumi::Service::ProviderSelection>(selection))
      .run();
}

auto ProviderHostFor(sql::Db& db, Settings& settings) -> agent::ProviderHost {
  namespace S = Tsugumi::Service;
  agent::ProviderHost out;
  out.selection = [&db](const std::string& id) -> S::ProviderSelectionT {
    auto q = db.prepare("SELECT record FROM providers WHERE conversation=?");
    q.bind(1, id);
    if (!q.step()) return {};
    return flat::decode<S::ProviderSelection>(q.blob(0)).value();
  };
  out.resolve = [&settings](const S::ProviderSelectionT& selection) {
    return settings.Resolve(selection);
  };
  return out;
}

// A conversation-scoped host setting; the conversation's own records stay
// unchanged.
auto TurnHostFor(sql::Db& db) -> agent::TurnHost {
  agent::TurnHost out;
  out.skill_sources = [&db](const std::string& conversation,
                            const std::string& project) {
    auto root = db.prepare("SELECT path FROM project_paths WHERE id=?");
    root.bind(1, project);
    auto path = root.step() ? root.text(0) : "";
    auto catalog = db.prepare(
        "SELECT folders FROM skill_catalogs WHERE conversation=? AND path=?");
    catalog.bind(1, conversation).bind(2, path);
    auto folders =
        catalog.step()
            ? state_file::Unpack<Tsugumi::HostState::SkillFolders>(
                  catalog.blob(0))
                  .folders
            : std::vector<std::string>{};
    const bool trusted = ProjectTrusted(db, path);
    return agent::TurnHost::SkillSources{std::move(path), std::move(folders),
                                         trusted};
  };
  out.project_trusted = [&db](const std::string& path) {
    return ProjectTrusted(db, path);
  };
  out.folder_id = [&db](const std::string& project, const std::string& path)
      -> std::optional<std::string> {
    auto q = db.prepare("SELECT id FROM folders WHERE project=? AND path=?");
    q.bind(1, project).bind(2, path);
    if (!q.step()) return std::nullopt;
    return q.text(0);
  };
  out.folder_path = [&db](const std::string& project, const std::string& id)
      -> std::optional<std::string> {
    auto q = db.prepare("SELECT path FROM folders WHERE id=? AND project=?");
    q.bind(1, id).bind(2, project);
    if (!q.step()) return std::nullopt;
    return q.text(0);
  };
  out.run_wake = [&db](const std::string& id) {
    auto q = db.prepare(
        "SELECT 1 FROM setting_values WHERE scope=? AND key='runWake'");
    q.bind(1, "conversation:" + id);
    return !q.step();
  };
  out.set_run_wake = [&db](const std::string& id, bool on) {
    if (on) {
      db.prepare("DELETE FROM setting_values WHERE scope=? AND key='runWake'")
          .bind(1, "conversation:" + id)
          .run();
      return;
    }
    Tsugumi::Host::StructuredValueT flag;
    flag.kind = Tsugumi::Host::ValueKind::BooleanFalse;
    db.prepare("INSERT OR REPLACE INTO setting_values VALUES(?,'runWake',?)")
        .bind(1, "conversation:" + id)
        .bind_blob(2, flat::encode<Tsugumi::Host::StructuredValue>(flag))
        .run();
  };
  return out;
}
auto ToolHostFor(sql::Db& db, agent::Tools& tools) -> agent::ToolHost {
  agent::ToolHost out;
  out.run_project_tool = [&tools](const auto& request, const auto& record,
                                  std::stop_token stop) {
    return tools.RunProjectTool(request, record, stop);
  };
  out.open_scope = [&tools](const auto& conversation, const auto& project,
                            const auto& identity, const auto& task,
                            bool direct, const auto& completed) {
    tools.OpenScope(conversation, project, identity, task, direct, completed);
  };
  out.close_scope = [&tools](const auto& conversation, const auto& identity) {
    tools.CloseScope(conversation, identity);
  };
  out.scoped_reconcile = [&tools](const auto& conversation,
                                  const auto& project, const auto& identity,
                                  const auto& call, auto stored) {
    return tools.ScopedReconcile(conversation, project, identity, call,
                                 std::move(stored));
  };
  out.pending_approval = [&db](const std::string& conversation,
                               const std::string& call) {
    auto q = db.prepare(
        "SELECT 1 FROM decisions WHERE conversation=? AND call=? AND "
        "state IN ('pending','allowed')");
    q.bind(1, conversation).bind(2, call);
    return q.step();
  };
  out.allow_unscoped = [&tools] {
    return tools.host_settings->AllowUnscopedHelpers();
  };
  return out;
}
}  // namespace tsugumi::host
