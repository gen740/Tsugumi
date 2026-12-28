#include "host/versions.hh"

#include "host/project_session.hh"
#include "agent/wire.hh"
#include "host/failure.hh"
#include "host/version_text.hh"
#include "host/wire_helpers.hh"
#include "tsugumi/protocol/tsugumi_generated.h"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::host {
namespace H = Tsugumi::Host;
namespace R = Tsugumi::RPC;
namespace json = ::tsugumi::json;
namespace wire = agent::wire;
auto HandleVersions(ProjectRegistry& registry, const RequestIn& request,
                    bool human, std::unique_lock<std::recursive_mutex>& lock)
    -> std::string {
  const auto* r = H::GetMessage(request.frame->data())->payload_as_Request();
  if (const auto* p = r->value_as_VersionNoteRequest()) {
    Human(human);
    const bool english = p->language() == H::Language::En;
    lock.unlock();
    // Browsing versions never invokes a model.
    const auto note =
        ProjectSession(registry, p->project_id()->str())
            .Query<R::VersionNote>(
                "version_note", {{"commit", json::Quote(p->commit()->str())}});
    Tsugumi::Service::TextResultT result;
    result.text = host::ChangeText(*note->changes, english);
    return wire::HostReply(request.request_id, std::move(result));
  }
  if (const auto* graph = r->value_as_HostVersionGraphRequest()) {
    const auto project = graph->project()->str();
    const bool english = graph->language() == H::Language::En;
    const auto limit = graph->limit();
    lock.unlock();
    auto result = ProjectSession(registry, project)
                      .Query<R::VersionGraph>(
                          "version_graph", {{"limit", std::to_string(limit)}});
    host::PresentGraph(*result, english);
    return wire::HostReply(request.request_id, std::move(*result));
  }
  Human(human);
  const auto* p = r->value_as_VersionCommentsRequest();
  lock.unlock();
  auto result = ProjectSession(registry, p->project()->str())
                    .Query<R::VersionComments>(
                        "version_comments",
                        {{"commit", json::Quote(p->commit()->str())}});
  return wire::HostReply(request.request_id, std::move(*result));
}
}  // namespace tsugumi::host
