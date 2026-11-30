#include "host/save_plan.hh"

#include <flatbuffers/reflection.h>

#include <algorithm>

#include "agent/catalog.hh"
#include "host/failure.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/document/text.hh"
#include "tsugumi/util/crypto.hh"

extern const unsigned char tsugumi_rpc_bfbs[];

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
  const auto changes = json::Array(json::Get(args, "changes", "[]"));
  const auto check_fields = [](const json::Members& fields,
                               std::initializer_list<std::string_view> names) {
    for (const auto& [key, _] : fields)
      if (!std::ranges::contains(names, key))
        throw Failure(FailureCode::invalid_request,
                      "Unknown save field: " + key);
  };
  std::vector<std::string> core_changes;
  plan.changes.resize(changes.size());
  for (size_t i = 0; i < changes.size(); ++i) {
    const auto change = json::Object(changes[i]);
    const auto tag = json::Text(change, "value_type");
    const auto value = json::Object(json::Get(change, "value", "{}"));
    const auto string = [&](const char* key) {
      const auto raw = json::Get(value, key);
      if (!raw.starts_with('"'))
        throw Failure(FailureCode::invalid_request,
                      std::string("Expected string for ") + key);
      return json::String(raw);
    };
    auto entry = std::make_unique<S::SaveChangeT>();
    if (tag == "SetProject") {
      check_fields(value, {"json"});
      S::SaveProjectT project;
      project.json = string("json");
      entry->value.Set(std::move(project));
    } else if (tag == "PutDefinition") {
      check_fields(value,
                   {"id", "card_json", "readme", "keep_readme", "comments_json",
                    "keep_comments", "fill_description"});
      S::SaveDefinitionT def;
      def.id = string("id");
      def.card_json = string("card_json");
      const auto authored =
          [&](const char* key) -> std::unique_ptr<S::AuthoredTextT> {
        const auto it = value.find(key);
        return it == value.end() || it->second == "null"
                   ? nullptr
                   : AuthoredText(string(key));
      };
      def.readme = authored("readme");
      def.comments = authored("comments_json");
      def.fill_description = authored("fill_description");
      const auto flag = [&](const char* key) {
        const auto raw = json::Get(value, key);
        if (raw == "true") return true;
        if (raw == "false" || raw == "null") return false;
        throw Failure(FailureCode::invalid_request,
                      std::string("Expected boolean for ") + key);
      };
      def.keep_readme = flag("keep_readme");
      def.keep_comments = flag("keep_comments");
      entry->value.Set(std::move(def));
    } else if (tag == "SetProjectLock" && value.contains("json")) {
      R::SetProjectLockT lock;
      check_fields(value, {"path", "json", "base_hash"});
      lock.path = string("path");
      lock.base_hash = json::Text(value, "base_hash");
      if (value.at("json") != "null") {
        const auto text = string("json");
        R::LockFileCopyT file;
        file.bytes.assign(text.begin(), text.end());
        lock.content.Set(std::move(file));
      }
      entry->value.Set(std::move(lock));
    } else {
      core_changes.push_back(changes[i]);
      continue;
    }
    check_fields(change, {"value_type", "value"});
    plan.changes[i] = std::move(entry);
  }
  // Decode ordinary core changes once at the model boundary. Editable
  // documents retain their exact text until the host finishes planning.
  auto fields = args;
  fields["changes"] = json::Encode(core_changes);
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
  size_t index = 0;
  for (auto& entry : plan.changes) {
    if (entry) continue;
    const auto* change = save->changes()->Get(index++);
    entry = std::make_unique<S::SaveChangeT>();
    const auto unpack = [&]<class T>(const T* v) {
      typename T::NativeTableType native;
      v->UnPackTo(&native);
      entry->value.Set(std::move(native));
    };
    if (auto v = change->value_as_SetProjectLock())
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
      throw Failure(FailureCode::invalid_request, "Missing save change");
  }
  return plan;
}

namespace {
// Native document objects collapse absent and explicitly empty vectors.
template <class T>
auto PackDocument(flatbuffers::FlatBufferBuilder& builder,
                  document_text::Schema kind, const char* name,
                  const std::string& path, const std::string& text)
    -> flatbuffers::Offset<T> try {
  const auto document = document_text::parse(kind, path, text);
  const auto& schema = *reflection::GetSchema(tsugumi_rpc_bfbs);
  const auto& table =
      *flatbuffers::GetRoot<flatbuffers::Table>(document.data());
  return flatbuffers::Offset<T>(
      flatbuffers::CopyTable(builder, schema,
                             *schema.objects()->LookupByKey(name), table)
          .o);
} catch (const DocumentError& error) {
  throw Failure(FailureCodeNamed(error.code), error.what());
}
auto PackChanges(flatbuffers::FlatBufferBuilder& b, const SavePlan& plan) {
  std::vector<flatbuffers::Offset<R::DocumentChange>> changes;
  const auto add = [&]<class T>(flatbuffers::Offset<T> body) {
    changes.push_back(R::CreateDocumentChange(
        b, R::DocumentChangeValueTraits<T>::enum_value, body.Union()));
  };
  const auto authored = [&](const auto& field) {
    return field ? b.CreateString(field->text) : 0;
  };
  for (const auto& change : plan.changes) {
    const auto& v = change->value;
    if (auto def = v.AsPutDefinition()) {
      const auto prefix = "definitions/" + def->id + "/";
      const auto card = PackDocument<Tsugumi::Document::Card>(
          b, document_text::Schema::Card, "Tsugumi.Document.Card",
          prefix + "_card.json", def->card_json);
      flatbuffers::Offset<Tsugumi::Document::Comments> comments;
      if (def->comments && !def->comments->text.empty())
        comments = PackDocument<Tsugumi::Document::Comments>(
            b, document_text::Schema::Comments, "Tsugumi.Document.Comments",
            prefix + "_comments.json", def->comments->text);
      add(R::CreatePutDefinition(
          b, b.CreateString(def->id), card, authored(def->readme),
          def->keep_readme, comments,
          def->keep_comments ||
              (def->comments && def->comments->text.empty())));
    } else if (auto lock = v.AsSetProjectLock())
      add(R::SetProjectLock::Pack(b, lock));
    else if (auto p = v.AsPutSource())
      add(R::PutSource::Pack(b, p));
    else if (auto p = v.AsRemoveSource())
      add(R::RemoveSource::Pack(b, p));
    else if (auto p = v.AsPatchSource())
      add(R::PatchSource::Pack(b, p));
    else if (auto p = v.AsSetProject())
      add(R::CreateSetProject(
          b, PackDocument<Tsugumi::Document::Project>(
                 b, document_text::Schema::Project, "Tsugumi.Document.Project",
                 "tsugumi.json", p->json)));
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
