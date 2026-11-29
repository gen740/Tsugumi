#include "host/save_plan.hh"

#include "agent/catalog.hh"
#include "tsugumi/util/crypto.hh"

namespace tsugumi::host {
namespace R = Tsugumi::RPC;
namespace S = Tsugumi::HostSave;

auto NewSavePlan(uint64_t revision) -> SavePlan {
  SavePlan plan;
  plan.base_rev = revision;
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
  SavePlan plan;
  const auto revision = json::Get(args, "base_rev");
  if (!revision.empty() && revision != "null")
    plan.base_rev = json::UInt(json::String(revision, revision));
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

namespace {
auto PackChanges(flatbuffers::FlatBufferBuilder& b, const SavePlan& plan) {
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
  return b.CreateVector(changes);
}
}  // namespace

auto ValidateMessage(const SavePlan& plan,
                     const R::ProjectValidateRequest& options, uint64_t id)
    -> std::string {
  flatbuffers::FlatBufferBuilder b;
  std::vector<flatbuffers::Offset<Tsugumi::Data::CardPath>> targets;
  if (options.targets()) {
    for (const auto* t : *options.targets()) {
      Tsugumi::Data::CardPathT path;
      t->UnPackTo(&path);
      targets.push_back(Tsugumi::Data::CardPath::Pack(b, &path));
    }
  }
  const auto validate = R::CreateProjectValidateRequest(
      b, options.at_rev(), b.CreateVector(targets), options.mode(),
      PackChanges(b, plan));
  const auto request = R::CreateRequest(
      b, R::RequestPayload::ProjectValidateRequest, validate.Union());
  R::FinishMessageBuffer(
      b, R::CreateMessage(b, id, R::Payload::Request, request.Union()));
  return {reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()};
}

auto SaveMessage(const SavePlan& plan, uint64_t id) -> std::string {
  flatbuffers::FlatBufferBuilder b;
  std::vector<flatbuffers::Offset<R::SourceTransfer>> transfers;
  for (const auto& t : plan.transfers)
    transfers.push_back(R::SourceTransfer::Pack(b, t.get()));
  const auto save = R::CreateProjectSaveRequest(
      b, plan.base_rev, b.CreateString(plan.op_id), b.CreateString(plan.origin),
      PackChanges(b, plan), b.CreateVectorOfStrings(plan.approved_permissions),
      plan.check_permissions, b.CreateVector(transfers),
      plan.save_intent.empty() ? 0 : b.CreateString(plan.save_intent),
      b.CreateVector(plan.operation_data));
  const auto request =
      R::CreateRequest(b, R::RequestPayload::ProjectSaveRequest, save.Union());
  R::FinishMessageBuffer(
      b, R::CreateMessage(b, id, R::Payload::Request, request.Union()));
  return {reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()};
}

}  // namespace tsugumi::host
