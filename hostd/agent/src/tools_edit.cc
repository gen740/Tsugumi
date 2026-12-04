#include <algorithm>

#include "agent/tools.hh"
#include "host/failure.hh"
#include "host/identifiers.hh"
#include "host/layout_saving.hh"
#include "host/project_edit.hh"
#include "host/save.hh"
#include "host/structured_value.hh"
#include "tsugumi/document/document.hh"

namespace tsugumi::agent {
namespace {
namespace H = Tsugumi::Host;
using host::Failure;
using host::FailureCode;
auto Edits(const json::Members& arguments) -> H::ProjectEditsT {
  H::ProjectEditsT result;
  for (const auto& raw :
       json::Array(json::Get(arguments, "edits", "[]"), "edits")) {
    const auto at = "edits[" + std::to_string(result.edits.size()) + "]";
    const auto args = json::Object(raw, at);
    const auto path = json::Text(args, "file_path");
    auto edit = std::make_unique<H::ProjectEditT>();
    if (args.contains("selector")) {
      H::ProjectFieldEditT field;
      field.file_path = path;
      for (const auto& raw_step :
           json::Array(args.at("selector"), at + ".selector")) {
        const auto step_at =
            at + ".selector[" + std::to_string(field.selector.size()) + "]";
        const auto step = json::Object(raw_step, step_at);
        auto selector = std::make_unique<H::ProjectSelectorT>();
        selector->field = json::Text(step, "field");
        if (step.contains("match"))
          selector->match = host::ParseStructuredValue(step.at("match"));
        field.selector.push_back(std::move(selector));
      }
      auto value = [&](const char* key) {
        const auto raw_value =
            json::Object(json::Get(args, key, "{}"), at + "." + key);
        if (!raw_value.contains("present"))
          throw Failure(FailureCode::invalid_request,
                        "value requires an explicit presence discriminator");
        auto out = std::make_unique<H::ProjectValueT>();
        out->present = json::Bool(raw_value.at("present"));
        if (out->present && !raw_value.contains("value"))
          throw Failure(FailureCode::invalid_request,
                        "present value is missing");
        out->json = json::Get(raw_value, "value", "");
        return out;
      };
      field.old_value = value("old_value");
      field.new_value = value("new_value");
      edit->value.Set(std::move(field));
    } else if (args.contains("old_string")) {
      H::ProjectTextEditT text;
      text.file_path = path;
      text.old_string = json::Text(args, "old_string");
      text.new_string = json::Text(args, "new_string");
      const auto count =
          json::UInt(json::Get(args, "expected_matches", "1"), UINT64_MAX);
      if (count > UINT32_MAX)
        throw Failure(FailureCode::invalid_request, "invalid expected_matches");
      text.expected_matches = static_cast<uint32_t>(count);
      edit->value.Set(std::move(text));
    } else if (args.contains("put")) {
      H::ProjectFilePutT put;
      put.file_path = path;
      put.expected_hash = json::Text(args, "expected_hash");
      put.expect_missing = json::Bool(json::Get(args, "expect_missing"));
      const auto bytes = json::Text(args, "put");
      put.bytes.assign(bytes.begin(), bytes.end());
      edit->value.Set(std::move(put));
    } else if (args.contains("remove")) {
      if (!json::Bool(args.at("remove")))
        throw Failure(FailureCode::invalid_request, "remove must be true");
      H::ProjectFileRemoveT remove;
      remove.file_path = path;
      remove.expected_hash = json::Text(args, "expected_hash");
      edit->value.Set(std::move(remove));
    } else if (args.contains("move_to")) {
      H::ProjectFileMoveT move;
      move.file_path = path;
      move.expected_hash = json::Text(args, "expected_hash");
      move.to = json::Text(args, "move_to");
      move.expected_destination_hash =
          json::Text(args, "expected_destination_hash");
      move.destination_missing =
          json::Bool(json::Get(args, "destination_missing"));
      edit->value.Set(std::move(move));
    } else
      throw Failure(FailureCode::invalid_request,
                    "missing project_edit variant");
    result.edits.push_back(std::move(edit));
  }
  return result;
}
auto Outcome(const std::string& response) -> json::Members {
  const auto reply = json::Object(response);
  const auto value = json::Object(json::Get(reply, "value", "{}"));
  if (json::Text(reply, "reply") == "Failure")
    throw Failure(host::FailureCodeNamed(json::Text(value, "kind")),
                  json::Text(value, "diagnostic"));
  return value;
}
}  // namespace

auto Tools::EditProjectTool(const std::string& project, const ToolCall& call,
                            const json::Members& args,
                            const std::string& operation, HelperScope* boundary,
                            bool recovering, std::stop_token stop,
                            H::ProjectEditsT* edits) -> std::string {
  if (recovering) {
    const auto status = Outcome(RawProjectCall(
        project, "operation_get",
        json::Encode(json::Members{{"op_id", json::Quote(operation)}}), stop));
    if (const auto state = json::Text(status, "state"); state != "completed")
      throw Failure(FailureCode::outcome_unknown,
                    "operation_get reports op_id=" + operation + " as " +
                        state);
    const auto receipt = json::Object(json::Get(status, "receipt"));
    return json::Encode(
        json::Members{{"reply", json::Get(receipt, "result_type")},
                      {"value", json::Get(receipt, "result", "{}")}});
  }
  auto refused = [](FailureCode kind, const std::string& message) {
    return json::Encode(json::Members{
        {"reply", json::Quote("Failure")},
        {"value", json::Encode(json::Members{
                      {"kind", json::Quote(host::FailureName(kind))},
                      {"message", json::Quote(message)},
                      {"diagnostic", json::Quote(message)},
                      {"args", "[]"}})}});
  };
  try {
    H::ProjectOperateRequestT request;
    request.project_id = project;
    std::optional<uint64_t> expected_rev;
    std::vector<std::string> deleted;
    std::string note_id;
    request.op_id = operation;
    const auto store = json::Text(args, "store");
    auto selected_store = [&] {
      if (store == "project") return H::TemplateStore::Project;
      if (store == "host") return H::TemplateStore::Host;
      throw Failure(FailureCode::invalid_request,
                    "Choose the project or host template store");
    };
    const bool adding =
        call.name == "template_add" || call.name == "template_import";
    if (call.name == "nix_path_lock_update") {
      H::ProjectUpdateNixPathLockT value;
      value.project_path = json::Text(args, "project_path");
      value.name = json::Text(args, "name");
      request.body.Set(std::move(value));
    } else if (adding) {
      H::TemplateAddT value;
      value.name = json::Text(args, "name");
      if (!host::TemplateName(value.name))
        throw Failure(FailureCode::invalid_request,
                      "Choose a valid template name");
      if (call.name == "template_add") {
        H::TemplateFolderT folder;
        folder.path = json::Text(args, "path");
        value.source.Set(std::move(folder));
      } else {
        H::TemplateGitT git;
        git.url = json::Text(args, "url");
        git.ref = json::Text(args, "ref");
        git.subdirectory = json::Text(args, "subdirectory");
        value.source.Set(std::move(git));
      }
      if (selected_store() == H::TemplateStore::Host) {
        const auto policy = Exclusions(project, stop);
        policy.Check(dependencies.host_templates / value.name);
        AddHostTemplate(value, stop,
                        [&](const auto& path) { policy.Check(path); });
        return R"({"reply":"Acknowledgement","value":{}})";
      }
      request.body.Set(std::move(value));
    } else if (call.name == "template_copy") {
      H::ProjectTemplateCopyT value;
      value.project_path = json::Text(args, "project_path");
      value.name = json::Text(args, "name");
      value.store = selected_store();
      auto coordinate = [&](const char* field) {
        const auto raw = json::Get(args, field, "0");
        size_t end = 0;
        const auto number = std::stod(raw, &end);
        if (end != raw.size())
          throw Failure(FailureCode::invalid_request,
                        "Invalid template position");
        return number;
      };
      value.x = coordinate("x");
      value.y = coordinate("y");
      request.body.Set(std::move(value));
    } else if (call.name == "add_note") {
      // The note goes into the layout of the project holding the Card, above
      // the Card when it has a place, under an id the host reserves.
      const auto card = json::Text(args, "card");
      const auto slash = card.rfind('/');
      std::string prefix;
      for (size_t at = 0; slash != std::string::npos && at <= slash;) {
        const auto next = card.find('/', at);
        prefix += "externals/" + card.substr(at, next - at) + '/';
        at = next + 1;
      }
      const auto key = slash == std::string::npos ? card : card.substr(slash + 1);
      if (!valid_name(key))
        throw Failure(FailureCode::invalid_request, "Invalid Card path: " + card);
      const auto base = host::CaptureSaveBase(InspectProject(project, stop));
      if (!base.files.contains(prefix + "definitions/" + key + "/_card.json"))
        throw Failure(FailureCode::not_found, "No Card " + card);
      std::vector<std::string> occupied;
      json::Members place;
      for (const auto& [path, view] : base.files) {
        if (path != "layout.bin" && !host::IsExternalDocument(path, "layout.bin"))
          continue;
        const auto layout = json::Object(view);
        for (const auto& raw : json::Array(json::Get(layout, "notes", "[]")))
          occupied.push_back(json::Text(json::Object(raw), "id"));
        if (path == prefix + "layout.bin")
          place = json::Object(json::Get(
              json::Object(json::Get(layout, "cards", "{}")), key, "{}"));
      }
      {
        std::lock_guard lock(mutex);
        note_id = host::ReserveOrdinal(
            db, "annotation:" + project + ":note:", "note-", occupied);
      }
      json::Members note{{"id", json::Quote(note_id)},
                         {"scope", json::Quote("")},
                         {"card", json::Quote(key)},
                         {"text", json::Get(args, "text", "\"\"")},
                         {"color", json::Quote("yellow")},
                         {"width", "240"},
                         {"height", "120"}};
      if (place.contains("x") && place.contains("y")) {
        note["x"] = place.at("x");
        note["y"] = std::to_string(std::stod(place.at("y")) - 150);
      }
      H::ProjectFieldEditT field;
      field.file_path = prefix + "layout.bin";
      for (const auto& step : {std::pair<std::string, std::string>{"notes", ""},
                               {"", json::Encode(json::Members{
                                        {"id", json::Quote(note_id)}})}}) {
        auto selector = std::make_unique<H::ProjectSelectorT>();
        selector->field = step.first;
        if (!step.second.empty())
          selector->match = host::ParseStructuredValue(step.second);
        field.selector.push_back(std::move(selector));
      }
      field.old_value = std::make_unique<H::ProjectValueT>();
      field.new_value = std::make_unique<H::ProjectValueT>();
      field.new_value->present = true;
      field.new_value->json = json::Encode(note);
      H::ProjectEditsT edits;
      edits.edits.push_back(std::make_unique<H::ProjectEditT>());
      edits.edits.back()->value.Set(std::move(field));
      request.body.Set(std::move(edits));
    } else if (call.name == "project_edit")
      request.body.Set(edits ? std::move(*edits) : Edits(args));
    else if (call.name == "project_connect") {
      H::ProjectConnectT value;
      value.project_path = json::Text(args, "project_path");
      value.from_card = json::Text(args, "from_card");
      value.from_port = json::Text(args, "from_port");
      value.to_card = json::Text(args, "to_card");
      value.to_port = json::Text(args, "to_port");
      request.body.Set(std::move(value));
    } else if (call.name == "project_delete_cards") {
      // The canvas's delete: the same selection operation as the UIs, which
      // also removes the Cards' wires, boundary ends and layout.
      const auto rev = json::Get(args, "base_rev", "");
      if (rev.empty())
        throw Failure(FailureCode::invalid_request, "base_rev is required");
      expected_rev = json::UInt(json::String(rev, rev));
      H::ProjectSelectionT value;
      value.action = H::ProjectSelectionAction::Delete;
      std::optional<std::string> parent;
      for (const auto& raw :
           json::Array(json::Get(args, "cards", "[]"), "cards")) {
        const auto path = json::String(raw);
        std::vector<std::string> segments;
        for (size_t at = 0;;) {
          const auto slash = path.find('/', at);
          segments.push_back(path.substr(at, slash - at));
          if (slash == std::string::npos) break;
          at = slash + 1;
        }
        std::string folder;
        for (size_t i = 0; i < segments.size(); ++i) {
          if (!valid_name(segments[i]))
            throw Failure(FailureCode::invalid_request,
                          "Invalid Card path: " + path);
          if (i + 1 < segments.size())
            folder += (folder.empty() ? "" : "/") + std::string("externals/") +
                      segments[i];
        }
        if (parent && *parent != folder)
          throw Failure(FailureCode::invalid_request,
                        "Delete the Cards of one project per call: " + path);
        parent = folder;
        if (!std::ranges::contains(value.cards, segments.back())) {
          value.cards.push_back(segments.back());
          deleted.push_back(path);
        }
      }
      if (value.cards.empty())
        throw Failure(FailureCode::invalid_request,
                      "Choose the Cards to delete");
      value.project_path = *parent;
      request.body.Set(std::move(value));
    } else if (call.name == "project_make_subgraph") {
      H::ProjectMakeSubgraphT value;
      value.project_path = json::Text(args, "project_path");
      value.id = json::Text(args, "id");
      for (const auto& raw :
           json::Array(json::Get(args, "cards", "[]"), "cards"))
        value.cards.push_back(json::String(raw));
      request.body.Set(std::move(value));
    } else {
      H::ProjectLayoutT value;
      value.project_path = json::Text(args, "project_path");
      const auto action = json::Text(args, "action");
      if (action != "arrange" && action != "untangle")
        throw Failure(FailureCode::invalid_request, "unknown layout action");
      value.action = action == "arrange" ? H::ProjectLayoutAction::Arrange
                                         : H::ProjectLayoutAction::Untangle;
      request.body.Set(std::move(value));
    }
    std::optional<host::AgentExclude> policy;
    HelperScope::Reader read;
    auto use_inspection = [&](const host::SaveBase& base) {
      if (policy) return;
      policy = ExclusionsFor(project, base);
      if (boundary && boundary->scoped())
        read = HelperReader(project, stop, {}, &base);
    };
    host::OperationContext context;
    context.origin = "agent";
    context.authorize_file = [&](const std::string& path,
                                 const host::SaveBase& base) {
      use_inspection(base);
      policy->Check(path);
      if (std::filesystem::path(path).is_absolute()) return;
      if (!boundary || !boundary->scoped()) return;
      // Project documents are read by the host only; the expanded graph diff is
      // checked below. Source and definition reads require the exact read set.
      if (path == "tsugumi.json" ||
          host::IsExternalDocument(path, "tsugumi.json"))
        return;
      boundary->Check("project_file_read", {{"path", json::Quote(path)}}, read);
    };
    if (adding)
      context.read_template_source = [&](const auto& input) {
        const auto excluded = Exclusions(project, stop);
        return host::ReadTemplateSource(
            input, stop, [&](const auto& path) { excluded.Check(path); });
      };
    context.authorize = [&](host::SavePlan& plan, const host::SaveBase& base) {
      {
        std::lock_guard lock(mutex);
        if (boundary) RequireHelperPermission(*boundary);
      }
      if (expected_rev) {
        // The selection is checked against the revision the caller read, in
        // the same inspection the save is based on.
        if (base.revision != *expected_rev)
          throw Failure(FailureCode::revision_conflict,
                        "The project changed since base_rev; read it again");
        const auto paths = host::ProjectPaths(base);
        const auto* selection = request.body.AsProjectSelection();
        const auto prefix = selection->project_path.empty()
                                ? std::string()
                                : selection->project_path + '/';
        for (size_t i = 0; i < deleted.size(); ++i)
          if (!paths.contains(prefix + "definitions/" + selection->cards[i] +
                              "/_card.json"))
            throw Failure(FailureCode::not_found, "No Card " + deleted[i]);
      }
      use_inspection(base);
      if (read) boundary->CheckCurrentSave(plan, read);
      policy->CheckSave(plan, base, {}, adding);
      if (args.contains("approved_permissions"))
        for (const auto& p : json::Array(args.at("approved_permissions")))
          plan.approved_permissions.push_back(json::String(p));
    };
    auto result = OperateProject(request, context, stop).json;
    if (note_id.empty()) return result;
    auto envelope = json::Object(result);
    if (json::Text(envelope, "reply") == "Failure") return result;
    auto value = json::Object(json::Get(envelope, "value", "{}"));
    value["note_id"] = json::Quote(note_id);
    envelope["value"] = json::Encode(value);
    return json::Encode(envelope);
  } catch (const json::DecodeFailure& error) {
    return refused(FailureCode::invalid_request, error.what());
  } catch (const Cancelled&) {
    throw;
  } catch (const Failure& error) {
    if (!error.request_id.empty() ||
        error.code == FailureCode::outcome_unknown ||
        error.code == FailureCode::unavailable ||
        error.code == FailureCode::busy)
      throw;
    // Preflight scope refusals also need a terminal receipt. ScopedResult
    // redacts the diagnostic when delivering it to a helper.
    return refused(error.code, error.what());
  } catch (const std::exception& error) {
    return refused(FailureCode::validation_failed, error.what());
  }
}

}  // namespace tsugumi::agent
