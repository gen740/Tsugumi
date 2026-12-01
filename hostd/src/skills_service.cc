#include "host/skills_service.hh"

#include <filesystem>

#include "agent/wire.hh"
#include "host/failure.hh"
#include "host/skills.hh"
#include "host/state_file.hh"
#include "host/wire_helpers.hh"
#include "tsugumi/protocol/host_state_generated.h"

namespace tsugumi::host {
namespace H = Tsugumi::Host;
namespace wire = agent::wire;
SkillsService::SkillsService(sql::Db& db) : db(db) {}

auto SkillsService::Handle(const RequestIn& request, bool human,
                           std::unique_lock<std::recursive_mutex>& lock)
    -> std::string {
  const auto* r = H::GetMessage(request.frame->data())->payload_as_Request();
  Human(human);
  if (const auto* trust = r->value_as_ProjectTrustRequest()) {
    const auto path = std::filesystem::canonical(trust->path()->str()).string();
    if (!std::filesystem::is_regular_file(std::filesystem::path(path) /
                                          "tsugumi.json"))
      throw Failure(FailureCode::invalid_request, "Choose a project folder");
    if (trust->decision() > H::ProjectTrustDecision::MAX)
      throw Failure(FailureCode::invalid_request,
                    "Unknown project trust decision");
    if (trust->decision() != H::ProjectTrustDecision::Unknown) {
      SetProjectTrust(db, path, trust->decision());
    }
    return wire::HostReply(request.request_id, ProjectTrust(db, path));
  }
  const auto* p = r->value_as_SkillsListRequest();
  std::vector<std::string> folders;
  if (p->folders())
    for (const auto* folder : *p->folders())
      folders.push_back(
          std::filesystem::path(folder->str()).lexically_normal().string());
  const auto path = Text(p->project_path()).empty()
                        ? ""
                        : std::filesystem::path(p->project_path()->str())
                              .lexically_normal()
                              .string();
  if (!Text(p->conversation_id()).empty()) {
    Tsugumi::HostState::SkillFoldersT stored;
    stored.folders = folders;
    auto q = db.prepare("INSERT OR REPLACE INTO skill_catalogs VALUES(?,?,?)");
    q.bind(1, p->conversation_id()->str())
        .bind(2, path)
        .bind_blob(3,
                   state_file::Pack<Tsugumi::HostState::SkillFolders>(stored))
        .run();
  }
  const auto trusted = ProjectTrusted(db, path);
  lock.unlock();
  return wire::HostReply(request.request_id,
                         host::ListSkills(path, folders, trusted));
}
}  // namespace tsugumi::host
