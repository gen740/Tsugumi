#include "host/conversation_host.hh"

#include "host/decisions.hh"
#include "host/identifiers.hh"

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
}  // namespace tsugumi::host
