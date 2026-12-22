// Local desktop adapter. Keep the Host and Project handshakes here so
// neither the project token nor the endpoint crosses into QML or argv.
#include <flatbuffers/idl.h>

#include <algorithm>
#include <iostream>
#include <iterator>
#include <type_traits>

#include "agent_tools.hh"
#include "commands.hh"
#include "desktop_events.hh"
#include "launch.hh"
#include "rpc.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/text.hh"

extern const unsigned char tsugumi_host_bfbs[];
extern const unsigned long tsugumi_host_bfbs_size;
extern const unsigned char tsugumi_rpc_bfbs[];
extern const unsigned long tsugumi_rpc_bfbs_size;

namespace tsugumi::cli {
namespace {
namespace C = tsugumi::client;
namespace H = Tsugumi::Host;
namespace R = Tsugumi::RPC;

void Check(const R::Reply* reply) {
  if (!reply) throw std::runtime_error("Missing project reply");
  if (auto failure = reply->value_as_Failure()) {
    auto text = flatbuffers::GetString(failure->diagnostic());
    if (text.empty())
      text = Tsugumi::Data::EnumNameFailureKind(failure->kind());
    throw std::runtime_error(text);
  }
}

template <class T, class Value>
auto Read(C::Connection& connection, Value value) -> Reply<T> {
  Reply<T> result;
  result.bytes = detail::Call<R::MessageT, R::RequestT>(
      connection, std::move(value),
      [](auto& b, const R::MessageT& message) {
        R::FinishMessageBuffer(b, R::Message::Pack(b, &message));
      },
      [](const C::Bytes& bytes) {
        flatbuffers::Verifier verifier(bytes.data(), bytes.size());
        if (!R::VerifyMessageBuffer(verifier))
          throw std::runtime_error("Invalid project reply");
      },
      {});
  const auto* reply = R::GetMessage(result.bytes.data())->payload_as_Reply();
  Check(reply);
  result.view = reply->template value_as<T>();
  if (!result.view) throw std::runtime_error("Unexpected project reply");
  return result;
}

auto Wire(const json::Members& data) -> std::unique_ptr<H::StructuredValueT> {
  auto wire = std::make_unique<H::StructuredValueT>();
  wire->kind = H::ValueKind::Object;
  for (const auto* side : {"from", "to"}) {
    auto end = std::make_unique<H::StructuredValueT>();
    end->key = side;
    end->kind = H::ValueKind::Object;
    for (const auto* key : {"card", "port"}) {
      auto field = std::make_unique<H::StructuredValueT>();
      field->kind = H::ValueKind::String;
      field->key = key;
      field->text = json::String(data.at(end->key + "_" + key));
      // Draft endpoints in the document omit the port. Selection matches
      // the stored endpoints exactly, including which fields are present.
      if (field->key == "port" && field->text.empty()) continue;
      end->children.push_back(std::move(field));
    }
    wire->children.push_back(std::move(end));
  }
  return wire;
}

auto Entity(H::ProjectFieldEditT edit, std::initializer_list<const char*> path,
            const std::string& id) -> H::ProjectEditsT {
  for (const auto* step : path) {
    auto field = std::make_unique<H::ProjectSelectorT>();
    field->field = step;
    edit.selector.push_back(std::move(field));
  }
  auto entity = std::make_unique<H::ProjectSelectorT>();
  entity->match = std::make_unique<H::StructuredValueT>();
  entity->match->kind = H::ValueKind::Object;
  auto member = std::make_unique<H::StructuredValueT>();
  member->kind = H::ValueKind::String;
  member->key = "id";
  member->text = id;
  entity->match->children.push_back(std::move(member));
  edit.selector.push_back(std::move(entity));
  H::ProjectEditsT edits;
  auto entry = std::make_unique<H::ProjectEditT>();
  entry->value.Set(std::move(edit));
  edits.edits.push_back(std::move(entry));
  return edits;
}

// Match a group by id and compare the full previous value. A concurrent
// edit of another frame, note or Card does not invalidate this one.
auto Group(C::Connection& host, const std::string& project,
           const json::Members& data) -> H::ProjectEditsT {
  std::string id;
  H::ProjectFieldEditT edit;
  auto prefix = json::Text(data, "project_path");
  edit.file_path = prefix.empty() ? "layout.bin" : prefix + "/layout.bin";
  edit.old_value = std::make_unique<H::ProjectValueT>();
  edit.new_value = std::make_unique<H::ProjectValueT>();
  if (data.contains("before")) {
    edit.old_value->present = true;
    edit.old_value->json = data.at("before");
    id = json::String(json::Object(edit.old_value->json).at("id"));
  } else {
    H::IdentifierReserveRequestT reserve;
    reserve.project_id = project;
    reserve.kind = H::IdentifierKind::group;
    for (const auto& value : json::Array(json::Get(data, "occupied", "[]")))
      reserve.occupied.push_back(json::String(value));
    id = HostCall<H::Identifier>(host, std::move(reserve)).view->id()->str();
  }
  if (data.contains("after")) {
    auto group = json::Object(data.at("after"));
    group["id"] = json::Quote(id);
    group["scope"] = json::Quote("");
    edit.new_value->present = true;
    edit.new_value->json = json::Encode(group);
  }
  return Entity(std::move(edit), {"groups"}, id);
}

auto Draft(const json::Members& data) -> H::ProjectEditsT {
  auto prefix = json::Text(data, "project_path");
  if (!prefix.empty()) prefix += "/";
  const auto id = json::String(data.at("id"));
  H::ProjectFieldEditT edit;
  edit.file_path = prefix + "tsugumi.json";
  edit.old_value = std::make_unique<H::ProjectValueT>();
  edit.new_value = std::make_unique<H::ProjectValueT>();
  edit.new_value->present = true;
  edit.new_value->json = json::Encode(json::Members{{"id", json::Quote(id)}});
  auto changes = Entity(std::move(edit), {"canvas", "cards"}, id);
  H::ProjectTreeEditT tree;
  tree.prefix = prefix + "definitions/" + id + "/";
  const auto add = [&](const std::string& path, const std::string& bytes) {
    auto file = std::make_unique<H::ProjectFileT>();
    file->path = tree.prefix + path;
    file->bytes.assign(bytes.begin(), bytes.end());
    tree.files.push_back(std::move(file));
  };
  add("_card.json", R"({"type":"draft","symbol":"pencil.and.outline"})");
  add("README.md", "---\ntitle: " + id + "\ndescription:\n---\n\n" +
                       json::String(data.at("description")) + "\n");
  auto entry = std::make_unique<H::ProjectEditT>();
  entry->value.Set(std::move(tree));
  changes.edits.push_back(std::move(entry));
  return changes;
}

void Change(C::Connection& host, const std::string& project,
            const std::string& action, const json::Members& data) {
  H::ProjectOperateRequestT op;
  op.project_id = project;
  op.op_id = json::String(data.at("op_id"));
  if (action == "group") {
    op.body.Set(Group(host, project, data));
  } else if (action == "draft") {
    op.body.Set(Draft(data));
  } else if (action == "reload") {
    H::ProjectReloadT reload;
    reload.expected_rev = json::UInt(data.at("revision"));
    for (const auto& permission : json::Array(data.at("approved")))
      reload.approved_permissions.push_back(json::String(permission));
    op.body.Set(std::move(reload));
  } else if (action == "replace") {
    H::ProjectReplaceDocumentsT replace;
    replace.expected_rev = json::UInt(data.at("revision"));
    for (const auto& raw : json::Array(data.at("documents"))) {
      auto item = json::Object(raw);
      auto doc = std::make_unique<H::ProjectDocumentT>();
      doc->path = json::String(item.at("path"));
      doc->present = json::Bool(json::Get(item, "present"), true);
      if (doc->present) doc->json = json::String(item.at("json"));
      replace.documents.push_back(std::move(doc));
    }
    op.body.Set(std::move(replace));
  } else if (action == "connect") {
    H::ProjectConnectT connect;
    connect.project_path = json::Text(data, "project_path");
    connect.from_card = json::String(data.at("from_card"));
    connect.from_port = json::String(data.at("from_port"));
    connect.to_card = json::String(data.at("to_card"));
    connect.to_port = json::String(data.at("to_port"));
    op.body.Set(std::move(connect));
  } else {
    H::ProjectSelectionT selection;
    selection.project_path = json::Text(data, "project_path");
    if (action == "disconnect") {
      selection.action = H::ProjectSelectionAction::RemoveConnections;
      selection.connections.push_back(Wire(data));
    } else {
      selection.action = action == "disconnectInputs"
                             ? H::ProjectSelectionAction::DisconnectInputs
                             : H::ProjectSelectionAction::DisconnectOutputs;
      selection.cards.push_back(json::String(data.at("card")));
    }
    op.body.Set(std::move(selection));
  }
  const auto result = HostCall<H::ProjectOperationResult>(host, std::move(op));
  const auto* reply = result.view->reply();
  if (action == "reload" && reply) {
    const auto* failure = reply->value_as_Failure();
    if (failure &&
        failure->kind() == Tsugumi::Data::FailureKind::approval_required &&
        failure->args()) {
      std::vector<std::string> missing;
      for (const auto* arg : *failure->args())
        if (arg->key()->string_view() == "permission")
          missing.push_back(json::Quote(arg->value()->string_view()));
      if (!missing.empty()) {
        std::cout << json::Encode(
                         json::Members{{"permissions", json::Encode(missing)}})
                  << '\n';
        return;
      }
    }
  }
  Check(reply);
  const auto* saved = reply->value_as_SaveResult();
  if (!saved || !saved->rev())
    throw std::runtime_error("Missing save revision");
  std::cout << "{\"rev\":" << *saved->rev() << "}\n";
}

// Small, typed read results share the client schema. Bytes and credentials
// never go through this JSON representation.
template <class T>
void PrintValue(const Reply<T>& result) {
  flatbuffers::Parser parser;
  parser.opts.strict_json = true;
  parser.opts.indent_step = -1;
  parser.opts.output_default_scalars_in_json = true;
  std::string text;
  constexpr bool host = std::is_same_v<T, H::ExecutionServices> ||
                        std::is_same_v<T, H::BinaryCaches> ||
                        std::is_same_v<T, H::ProviderStatus>;
  if (!parser.Deserialize(
          host ? tsugumi_host_bfbs : tsugumi_rpc_bfbs,
          host ? tsugumi_host_bfbs_size : tsugumi_rpc_bfbs_size) ||
      flatbuffers::GenerateText(parser, result.bytes.data(), &text))
    throw std::runtime_error("Cannot decode desktop reply");
  std::cout << json::Object(json::Object(text).at("payload")).at("value")
            << '\n';
}

// Desktop-only settings go to the human Host connection. Never return a
// stored credential or add one to the command line or project documents.
void Settings(C::Connection& host, const std::string& action,
              const json::Members& data) {
  using Provider = Tsugumi::Service::ProviderId;
  if (action == "services") {
    PrintValue(
        HostCall<H::ExecutionServices>(host, H::ExecutionServicesRequestT{}));
  } else if (action == "putService") {
    H::ExecutionServicePutRequestT request;
    request.id = json::String(data.at("id"));
    request.name = json::String(data.at("name"));
    request.endpoint = json::Text(data, "endpoint");
    request.worker_public_key = json::Text(data, "worker_public_key");
    request.verify = json::Bool(json::Get(data, "verify"));
    PrintValue(HostCall<H::ExecutionServices>(host, std::move(request)));
  } else if (action == "removeService") {
    H::ExecutionServiceRemoveRequestT request;
    request.id = json::String(data.at("id"));
    PrintValue(HostCall<H::ExecutionServices>(host, std::move(request)));
  } else if (action == "measureService") {
    H::ExecutionProbeRemeasureRequestT request;
    request.id = json::Text(data, "id");
    PrintValue(HostCall<H::ExecutionServices>(host, std::move(request)));
  } else if (action == "binaryCaches") {
    PrintValue(HostCall<H::BinaryCaches>(host, H::BinaryCachesGetRequestT{}));
  } else if (action == "putCaches") {
    H::BinaryCachesPutRequestT request;
    for (const auto& raw : json::Array(data.at("caches"))) {
      const auto item = json::Object(raw);
      auto cache = std::make_unique<H::BinaryCacheEditT>();
      cache->id = json::String(item.at("id"));
      cache->name = json::String(item.at("name"));
      cache->url = json::String(item.at("url"));
      cache->public_key = json::String(item.at("public_key"));
      cache->username = json::Text(item, "username");
      cache->password = json::Text(item, "password");
      request.caches.push_back(std::move(cache));
    }
    PrintValue(HostCall<H::BinaryCaches>(host, std::move(request)));
  } else if (action == "providerStatus" || action == "putProvider") {
    const auto id = json::String(data.at("id"));
    if (id != "openai" && id != "anthropic")
      throw std::runtime_error("Unknown provider");
    const auto provider =
        id == "openai" ? Provider::openai : Provider::anthropic;
    if (action == "providerStatus") {
      H::ProviderStatusRequestT request;
      request.profile = "desktop";
      request.id = provider;
      PrintValue(HostCall<H::ProviderStatus>(host, std::move(request)));
    } else {
      H::ProviderSetRequestT request;
      request.profile = "desktop";
      request.id = provider;
      request.remove = json::Bool(json::Get(data, "remove"));
      if (!request.remove) {
        request.provider = std::make_unique<H::ProviderInputT>();
        request.provider->api_key = json::String(data.at("api_key"));
      }
      PrintValue(HostCall<H::ProviderStatus>(host, std::move(request)));
    }
  } else
    throw std::runtime_error("Unknown desktop setting");
}

auto CardPath(const json::Members& data)
    -> std::unique_ptr<Tsugumi::Data::CardPathT> {
  auto path = std::make_unique<Tsugumi::Data::CardPathT>();
  for (const auto& id : json::Array(data.at("card")))
    path->segments.push_back(json::String(id));
  return path;
}

void List(C::Connection& project, const json::Members& data) {
  R::ArtifactListRequestT list;
  list.run_id = json::String(data.at("run_id"));
  list.cursor = json::Text(data, "cursor");
  list.limit = 100;
  if (data.contains("card")) list.card = CardPath(data);
  if (data.contains("invocation"))
    list.invocation = json::UInt(data.at("invocation"));
  PrintValue(Read<R::ArtifactPage>(project, std::move(list)));
}

void Sources(C::Connection& project, const json::Members& data) {
  R::ProjectFileListRequestT list;
  list.path = json::String(data.at("folder"));
  list.at_rev = json::UInt(data.at("revision"));
  list.depth = 8;
  list.limit = 500;
  list.cursor = json::Text(data, "cursor");
  const auto result = Read<R::SourcePage>(project, std::move(list));
  std::vector<std::string> paths;
  for (auto* entry : *result.view->entries())
    paths.push_back(json::Quote(entry->path()->string_view()));
  std::cout << json::Encode(
                   json::Members{{"paths", json::Encode(paths)},
                                 {"next", json::Quote(flatbuffers::GetString(
                                              result.view->next_cursor()))}})
            << '\n';
}

// Stream a bounded preview or a complete download. The caller commits
// its temporary file only after a successful exit, including the last page.
void Member(C::Connection& project, const json::Members& data) {
  const auto id = json::String(data.at("artifact_id"));
  const auto member = json::String(data.at("member"));
  const auto hash = json::String(data.at("hash"));
  const auto size = json::UInt(data.at("size_bytes"));
  const bool broken = json::Bool(json::Get(data, "open_anyway"));
  auto offset = json::UInt(json::Get(data, "offset"));
  auto remaining = json::UInt(json::Get(data, "limit"), size);
  do {
    R::ArtifactReadRequestT read;
    read.artifact_id = id;
    read.member = member;
    read.open_anyway = broken;
    read.offset = offset;
    read.limit_bytes =
        std::max<uint64_t>(1, std::min<uint64_t>(1 << 20, remaining));
    const auto page = Read<R::FileContent>(project, std::move(read));
    const auto& file = *page.view;
    const auto* bytes = file.bytes();
    if (file.hash()->string_view() != hash || file.size_bytes() != size ||
        file.offset() != offset || bytes->size() > remaining ||
        file.next_offset() != offset + bytes->size() ||
        !file.eof().has_value() ||
        *file.eof() != (offset + bytes->size() == size) ||
        (!bytes->size() && !*file.eof()))
      throw std::runtime_error("Artifact changed while reading");
    std::cout.write(reinterpret_cast<const char*>(bytes->Data()),
                    bytes->size());
    if (!std::cout) throw std::runtime_error("Cannot write artifact data");
    if (*file.eof()) break;
    offset += bytes->size();
    remaining -= bytes->size();
  } while (remaining);
}

// Desktop conversations belong to the person, including a Draft request.
// Don't expose arbitrary user-principal RPC or relay the model transcript.
void Conversation(const Ready& ready, const std::string& action,
                  const json::Members& data) {
  namespace A = Tsugumi::Agent;
  auto agent = ConnectAgent(ready, true);
  auto id = json::Text(data, "conversation_id");
  if (action == "ConversationListRequest") {
    A::ConversationListRequestT list;
    list.project_id = json::String(data.at("project_id"));
    auto page = AgentCall<A::ConversationList>(*agent, std::move(list));
    std::vector<std::string> entries;
    if (auto* conversations = page.view->conversations())
      for (auto* item : *conversations)
        entries.push_back(json::Encode(json::Members{
            {"id", json::Quote(flatbuffers::GetString(item->id()))},
            {"title", json::Quote(flatbuffers::GetString(item->title()))}}));
    std::cout << json::Encode(
                     json::Members{{"conversations", json::Encode(entries)}})
              << '\n';
    return;
  }
  auto read = [&]() -> Reply<A::ConversationResult> {
    if (action == "ConversationCreateRequest") {
      A::ConversationCreateRequestT create;
      if (json::Text(data, "role") == "guide")
        create.role = A::ConversationRole::guide;
      else
        create.project_id = json::String(data.at("project_id"));
      return AgentCall<A::ConversationResult>(*agent, std::move(create));
    }
    if (action == "ConversationSendRequest") {
      A::ConversationSendRequestT send;
      send.conversation_id = id;
      send.text = json::String(data.at("text"));
      send.display = json::Text(data, "display");
      send.turn_id = json::String(data.at("turn_id"));
      for (const auto& card :
           json::Array(json::Get(data, "selected_cards", "[]")))
        send.selected_cards.push_back(json::String(card));
      AgentCall<Tsugumi::Service::Acknowledgement>(*agent, std::move(send));
    } else if (action == "ConversationCancelRequest") {
      A::ConversationCancelRequestT stop;
      stop.conversation_id = id;
      AgentCall<Tsugumi::Service::Acknowledgement>(*agent, std::move(stop));
    } else if (action != "ConversationGetRequest") {
      throw std::runtime_error("Unknown desktop conversation action");
    }
    // Send and Cancel acknowledge the command. Read the accepted state,
    // including a turn that finished before this second call.
    A::ConversationGetRequestT get;
    get.conversation_id = id;
    return AgentCall<A::ConversationResult>(*agent, std::move(get));
  };
  const auto state = read();
  const auto* chat = state.view->conversation();
  std::vector<std::string> rows;
  if (auto* visible = chat->rows()) {
    for (auto* row : *visible) {
      if (row->archived()) continue;
      rows.push_back(json::Encode(json::Members{
          {"role", json::Quote(A::EnumNameRole(row->role()))},
          {"text", json::Quote(flatbuffers::GetString(row->text()))},
          {"name", json::Quote(flatbuffers::GetString(row->name()))},
          {"summary_ja",
           json::Quote(flatbuffers::GetString(row->summary_ja()))},
          {"summary_en",
           json::Quote(flatbuffers::GetString(row->summary_en()))}}));
    }
  }
  const auto* model = state.view->model_binding();
  std::cout
      << json::Encode(json::Members{
             {"busy", state.view->busy() ? "true" : "false"},
             {"model_binding",
              json::Encode(json::Members{
                  {"model",
                   json::Quote(model ? flatbuffers::GetString(model->model())
                                     : "")}})},
             {"conversation",
              json::Encode(json::Members{
                  {"id", json::Quote(chat->id()->string_view())},
                  {"title", json::Quote(flatbuffers::GetString(chat->title()))},
                  {"rows", json::Encode(rows)}})}})
      << '\n';
}

void Documents(C::Connection& project, const json::Members& data) {
  // Pin every file to the same revision, including the Markdown metadata.
  const auto rev = json::UInt(data.at("revision"));
  json::Members docs;
  for (const auto& file : json::Array(data.at("paths"))) {
    R::ProjectFileReadRequestT read;
    read.path = json::String(file);
    read.at_rev = rev;
    read.limit_bytes = 1 << 20;
    const auto page = Read<R::FileContent>(project, std::move(read));
    if (!page.view->eof().value_or(false))
      throw std::runtime_error("Settings document exceeds 1 MiB");
    const auto* bytes = page.view->bytes();
    const std::string_view text(reinterpret_cast<const char*>(bytes->Data()),
                                bytes->size());
    if (!tsugumi::text::valid_utf8(text) ||
        std::ranges::any_of(text, [](unsigned char c) {
          return (c < 32 && c != '\t' && c != '\n' && c != '\r') || c == 127;
        }))
      throw std::runtime_error("Cannot edit binary data");
    docs[json::String(file)] = json::Quote(text);
  }
  std::cout << json::Encode(docs) << '\n';
}
}  // namespace

auto RunDesktop(const std::filesystem::path& executable,
                const std::vector<std::string>& args) -> int {
  if (args.size() != 2 && (args.size() != 4 || args[2] != "--project"))
    throw std::runtime_error(
        "Usage: tsugumi desktop <operation> [--project <folder>]");
  const auto& action = args[1];
  if ((action == "chatgpt" && args.size() == 2) ||
      (action == "decisions" && args.size() == 4)) {
    DesktopEvents(LaunchFromEnvironment(executable, "tsugumi desktop"),
                  action == "decisions"
                      ? std::filesystem::canonical(args[3]).string()
                      : "");
    return 0;
  }
  const bool write = action == "connect" || action == "disconnect" ||
                     action == "disconnectInputs" ||
                     action == "disconnectOutputs" || action == "replace" ||
                     action == "group" || action == "draft" ||
                     action == "reload";
  if (args.size() == 4 && !write && action != "artifacts" &&
      action != "trust" && action != "member" && action != "documents" &&
      action != "sources" && action != "dependencies" && action != "cache" &&
      action != "clearCache")
    throw std::runtime_error("Unknown desktop operation");
  const auto data =
      json::Object(std::string(std::istreambuf_iterator<char>(std::cin), {}));
  auto launch = LaunchFromEnvironment(executable, "tsugumi desktop");
  if (args.size() == 2 && action == "show") {
    const auto result = AgentTools(std::move(launch)).Show(
        json::String(data.at("path")), json::Bool(json::Get(data, "create")),
        AgentTools::Display::Hold);
    std::cout << json::Encode(json::Members{
                     {"path", json::Quote(result.path)},
                     {"project_id", json::Quote(result.project_id)}})
              << '\n';
    return 0;
  }
  auto readyHost = EnsureHost(launch);
  if (args.size() == 2 && action.starts_with("Conversation")) {
    Conversation(readyHost, action, data);
    return 0;
  }
  auto host = ConnectUserHost(readyHost);
  if (args.size() == 2) {
    Settings(*host, action, data);
    return 0;
  }
  H::EnvironmentRequestT start;
  start.project = std::filesystem::canonical(args[3]).string();
  if (action == "trust") {
    H::ProjectTrustRequestT trust;
    trust.path = start.project;
    if (data.contains("trusted"))
      trust.decision = data.at("trusted") == "true"
                           ? H::ProjectTrustDecision::Trusted
                           : H::ProjectTrustDecision::Untrusted;
    const auto result = HostCall<H::ProjectTrust>(*host, std::move(trust));
    std::cout << json::Encode(json::Members{
                     {"decision", json::Quote(H::EnumNameProjectTrustDecision(
                                      result.view->decision()))},
                     {"folder", json::Quote(flatbuffers::GetString(
                                    result.view->trusted_folder()))}})
              << '\n';
    return 0;
  }
  start.action = H::EnvironmentAction::Start;
  const auto state = HostCall<H::EnvironmentState>(*host, std::move(start));
  const auto& ready = *state.view;
  if (ready.phase() != H::EnvironmentPhase::Ready || !ready.project_id())
    throw std::runtime_error(ready.message() ? ready.message()->str()
                                             : "Project failed to open");
  if (write) {
    Change(*host, ready.project_id()->str(), action, data);
  } else {
    C::Options options;
    const auto socket = flatbuffers::GetString(ready.unix_socket());
    options.endpoint = socket.empty() ? flatbuffers::GetString(ready.endpoint())
                                      : "unix:" + socket;
    C::Connection project(options);
    if (auto error = project.Start().get())
      throw std::runtime_error(error.message);
    R::SessionHelloRequestT hello;
    hello.expected_project_id = ready.project_id()->str();
    hello.token = flatbuffers::GetString(ready.token());
    Read<R::HelloResult>(project, std::move(hello));
    if (action == "artifacts")
      List(project, data);
    else if (action == "member")
      Member(project, data);
    else if (action == "sources")
      Sources(project, data);
    else if (action == "dependencies") {
      R::CardDependenciesRequestT request;
      request.card = CardPath(data);
      request.at_rev = json::UInt(data.at("revision"));
      PrintValue(Read<R::CardDependenciesResult>(project, std::move(request)));
    } else if (action == "cache") {
      PrintValue(Read<R::ProjectCacheUsageResult>(
          project, R::ProjectCacheUsageRequestT{}));
    } else if (action == "clearCache") {
      R::ProjectCacheClearRequestT request;
      request.op_id = json::String(data.at("op_id"));
      PrintValue(Read<R::ProjectCacheClearResult>(project, std::move(request)));
    } else
      Documents(project, data);
  }
  return 0;
}
}  // namespace tsugumi::cli
