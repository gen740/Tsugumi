#pragma once

#include "host/failure.hh"
#include "host/project_operations.hh"
#include "tsugumi/document/text.hh"
#include "tsugumi/util/crypto.hh"

namespace tsugumi::host {
inline auto SaveArguments(const SavePlan& plan) -> json::Members {
  std::vector<std::string> changes;
  const auto bytes = [](const auto& data) {
    return json::Encode(json::Members{
        {"base64",
         json::Quote(crypto::base64(std::string(data.begin(), data.end())))}});
  };
  for (const auto& change : plan.changes) {
    const auto& value = change->value;
    json::Members fields;
    if (auto v = value.AsSetProject())
      fields["json"] = json::Quote(v->json);
    else if (auto v = value.AsSetLayout())
      fields["layout"] = bytes(v->layout);
    else if (auto v = value.AsPutDefinition()) {
      fields = {{"id", json::Quote(v->id)},
                {"card_json", json::Quote(v->card_json)}};
      if (v->readme) fields["readme"] = json::Quote(v->readme->text);
      if (v->comments) fields["comments_json"] = json::Quote(v->comments->text);
      if (v->fill_description)
        fields["fill_description"] = json::Quote(v->fill_description->text);
      if (v->keep_readme) fields["keep_readme"] = "true";
      if (v->keep_comments) fields["keep_comments"] = "true";
    } else if (auto v = value.AsRemoveDefinition())
      fields["id"] = json::Quote(v->id);
    else if (auto v = value.AsSetProjectLock()) {
      fields["path"] = json::Quote(v->path);
      if (const auto* pins = v->content.AsUpdate()) {
        fields["content_type"] = json::Quote("Update");
        fields["content"] = document_text::print(
            document_text::Schema::Lock,
            document_text::pack<Tsugumi::Document::ProjectLock>(*pins));
      } else if (const auto* file = v->content.AsLockFileCopy()) {
        fields["content_type"] = json::Quote("LockFileCopy");
        fields["content"] =
            json::Encode(json::Members{{"bytes", bytes(file->bytes)}});
      }
      if (!v->base_hash.empty())
        fields["base_hash"] = json::Quote(v->base_hash);
    } else if (auto v = value.AsPutSource()) {
      fields = {{"path", json::Quote(v->path)}, {"bytes", bytes(v->bytes)}};
      if (!v->base_hash.empty())
        fields["base_hash"] = json::Quote(v->base_hash);
    } else if (auto v = value.AsRemoveSource()) {
      fields = {{"path", json::Quote(v->path)},
                {"base_hash", json::Quote(v->base_hash)}};
    } else if (auto v = value.AsPatchSource()) {
      std::vector<std::string> patches;
      for (const auto& patch : v->patches) {
        json::Members p{{"text", json::Quote(patch->text)}};
        if (patch->offset) p["offset"] = std::to_string(*patch->offset);
        if (patch->remove) p["remove"] = std::to_string(*patch->remove);
        patches.push_back(json::Encode(p));
      }
      fields = {{"path", json::Quote(v->path)},
                {"base_hash", json::Quote(v->base_hash)},
                {"patches", json::Encode(patches)}};
    } else
      throw std::logic_error("Missing save change");
    changes.push_back(json::Encode(json::Members{
        {"value_type",
         json::Quote(Tsugumi::HostSave::EnumNameSaveValue(value.type))},
        {"value", json::Encode(fields)}}));
  }
  json::Members result{
      {"base_rev",
       plan.base_rev ? json::Quote(std::to_string(*plan.base_rev)) : "null"},
      {"changes", json::Encode(changes)}};
  result["op_id"] = json::Quote(plan.op_id);
  result["origin"] = json::Quote(plan.origin);
  result["check_permissions"] = plan.check_permissions ? "true" : "false";
  if (!plan.save_intent.empty())
    result["save_intent"] = json::Quote(plan.save_intent);
  if (!plan.operation_data.empty())
    result["operation_data"] = bytes(plan.operation_data);
  if (!plan.approved_permissions.empty()) {
    std::vector<std::string> permissions;
    for (const auto& p : plan.approved_permissions)
      permissions.push_back(json::Quote(p));
    result["approved_permissions"] = json::Encode(permissions);
  }
  return result;
}
// The simulated project stores in these tests accept model-shaped fixtures.
inline auto ExecuteTestOperation(
    const Tsugumi::Host::ProjectOperateRequestT& request,
    const OperationContext& context, const OperationCall& call)
    -> OperationReply {
  return ProjectOperations().Execute(
      request, context, call,
      [&](const SavePlan& plan) {
        return call("project_save", SaveArguments(plan));
      },
      [](const OperationReply& inspection) {
        const auto envelope = json::Object(inspection.json);
        const auto value = json::Object(envelope.at("value"));
        if (json::Text(envelope, "reply") == "Failure")
          throw Failure(host::FailureCodeNamed(json::Text(value, "kind")),
                        json::Text(value, "diagnostic"));
        return CaptureSaveBase(value);
      });
}
}  // namespace tsugumi::host
