#include "host/save_plan.hh"

#include "agent/catalog.hh"
#include "tsugumi/util/crypto.hh"

namespace tsugumi::host {
namespace R = Tsugumi::RPC;
namespace S = Tsugumi::HostSave;

auto NewSavePlan(const std::string& revision) -> SavePlan {
  SavePlan plan;
  if (!revision.empty() && revision != "null")
    plan.base_rev = json::UInt(json::String(revision, revision));
  return plan;
}

auto AuthoredText(std::string text) -> std::unique_ptr<S::AuthoredTextT> {
  auto field = std::make_unique<S::AuthoredTextT>();
  field->text = std::move(text);
  return field;
}

auto EditSource(SavePlan& plan, const std::string& path, std::string hash,
                const std::optional<std::string>& content) -> void {
  if (content) {
    R::PutSourceT put;
    put.path = path;
    put.base_hash = std::move(hash);
    put.bytes.assign(content->begin(), content->end());
    AddChange(plan, std::move(put));
  } else {
    R::RemoveSourceT remove;
    remove.path = path;
    remove.base_hash = std::move(hash);
    AddChange(plan, std::move(remove));
  }
}

auto ReadSavePlan(const json::Members& args) -> SavePlan {
  auto plan = NewSavePlan(json::Get(args, "base_rev"));
  auto changes = json::Array(json::Get(args, "changes", "[]"));
  std::map<size_t, std::string> descriptions;
  for (size_t i = 0; i < changes.size(); ++i) {
    auto raw = json::Object(changes[i]);
    if (json::Text(raw, "value_type") != "PutDefinition") continue;
    auto value = json::Object(json::Get(raw, "value"));
    if (auto field = value.extract("fill_description"); field) {
      descriptions.emplace(i, json::String(field.mapped()));
      raw["value"] = json::Encode(value);
      changes[i] = json::Encode(raw);
    }
  }
  // The model uses the project RPC schema for its changes. Preserve field
  // presence when unpacking optional documents into the host's plan.
  auto fields = args;
  fields["changes"] = json::Encode(changes);
  fields.try_emplace("op_id", json::Quote(""));
  fields.try_emplace("origin", json::Quote(""));
  const auto frame =
      agent::EncodeProjectRequest("project_save", json::Encode(fields), 0);
  const auto* save = R::GetMessage(frame.data())
                         ->payload_as_Request()
                         ->value_as_ProjectSaveRequest();
  plan.op_id = save->op_id()->str();
  plan.origin = save->origin()->str();
  plan.check_permissions = save->check_permissions();
  if (save->save_intent()) plan.save_intent = save->save_intent()->str();
  if (save->approved_permissions())
    for (auto p : *save->approved_permissions())
      plan.approved_permissions.push_back(p->str());
  if (save->operation_data())
    plan.operation_data.assign(save->operation_data()->begin(),
                               save->operation_data()->end());
  if (save->transfers())
    for (auto t : *save->transfers()) plan.transfers.emplace_back(t->UnPack());
  if (!save->changes()) return plan;
  for (const auto* change : *save->changes()) {
    if (auto v = change->value_as_PutDefinition()) {
      S::SaveDefinitionT put;
      put.id = v->id()->str();
      put.card_json = v->card_json()->str();
      if (v->readme()) put.readme = AuthoredText(v->readme()->str());
      if (v->comments_json())
        put.comments = AuthoredText(v->comments_json()->str());
      if (auto it = descriptions.find(plan.changes.size());
          it != descriptions.end())
        put.fill_description = AuthoredText(std::move(it->second));
      put.keep_readme = v->keep_readme();
      put.keep_comments = v->keep_comments();
      AddChange(plan, std::move(put));
    } else if (auto v = change->value_as_SetProjectLock()) {
      S::SaveLockT lock;
      lock.path = v->path()->str();
      if (v->base_hash()) lock.base_hash = v->base_hash()->str();
      if (v->json()) lock.document = AuthoredText(v->json()->str());
      AddChange(plan, std::move(lock));
    } else {
      const auto unpack = [&]<class T>(const T* v) {
        typename T::NativeTableType native;
        v->UnPackTo(&native);
        AddChange(plan, std::move(native));
      };
      if (auto v = change->value_as_SetProject())
        unpack(v);
      else if (auto v = change->value_as_SetLayout())
        unpack(v);
      else if (auto v = change->value_as_PutSource())
        unpack(v);
      else if (auto v = change->value_as_PatchSource())
        unpack(v);
      else if (auto v = change->value_as_RemoveSource())
        unpack(v);
      else if (auto v = change->value_as_RemoveDefinition())
        unpack(v);
      else
        throw std::invalid_argument("Missing save change");
    }
  }
  return plan;
}

auto SaveMessage(const SavePlan& plan, uint64_t id) -> std::string {
  flatbuffers::FlatBufferBuilder b;
  std::vector<flatbuffers::Offset<R::DocumentChange>> changes;
  const auto add = [&]<class T>(flatbuffers::Offset<T> body) {
    changes.push_back(R::CreateDocumentChange(
        b, R::DocumentChangeValueTraits<T>::enum_value, body.Union()));
  };
  const auto optional = [&](const std::string& text) {
    return text.empty() ? 0 : b.CreateString(text);
  };
  const auto authored = [&](const auto& field) {
    return field ? b.CreateString(field->text) : 0;
  };
  for (const auto& change : plan.changes) {
    const auto& v = change->value;
    if (auto def = v.AsPutDefinition())
      add(R::CreatePutDefinition(b, b.CreateString(def->id),
                                 b.CreateString(def->card_json),
                                 authored(def->readme), def->keep_readme,
                                 authored(def->comments), def->keep_comments));
    else if (auto lock = v.AsSetProjectLock())
      add(R::CreateSetProjectLock(b, b.CreateString(lock->path),
                                  authored(lock->document),
                                  optional(lock->base_hash)));
    else if (auto p = v.AsPutSource())
      add(R::PutSource::Pack(b, p));
    else if (auto p = v.AsRemoveSource())
      add(R::RemoveSource::Pack(b, p));
    else if (auto p = v.AsPatchSource())
      add(R::PatchSource::Pack(b, p));
    else if (auto p = v.AsSetProject())
      add(R::SetProject::Pack(b, p));
    else if (auto p = v.AsSetLayout())
      add(R::SetLayout::Pack(b, p));
    else if (auto p = v.AsRemoveDefinition())
      add(R::RemoveDefinition::Pack(b, p));
    else
      throw std::logic_error("Missing save change");
  }
  std::vector<flatbuffers::Offset<R::SourceTransfer>> transfers;
  for (const auto& t : plan.transfers)
    transfers.push_back(R::SourceTransfer::Pack(b, t.get()));
  const auto save = R::CreateProjectSaveRequest(
      b, plan.base_rev, b.CreateString(plan.op_id), b.CreateString(plan.origin),
      b.CreateVector(changes),
      b.CreateVectorOfStrings(plan.approved_permissions),
      plan.check_permissions, b.CreateVector(transfers),
      optional(plan.save_intent), b.CreateVector(plan.operation_data));
  const auto request =
      R::CreateRequest(b, R::RequestPayload::ProjectSaveRequest, save.Union());
  R::FinishMessageBuffer(
      b, R::CreateMessage(b, id, R::Payload::Request, request.Union()));
  return {reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()};
}

auto SaveArguments(const SavePlan& plan) -> json::Members {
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
      if (v->document) fields["json"] = json::Quote(v->document->text);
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
        {"value_type", json::Quote(S::EnumNameSaveValue(value.type))},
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
}  // namespace tsugumi::host
