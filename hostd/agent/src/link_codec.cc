#include "agent/link_codec.hh"

#include <ranges>

#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"

namespace tsugumi::agent::link {
namespace A = Tsugumi::Agent;
namespace S = Tsugumi::Service;
using json::Quote;
namespace {
auto Number(uint64_t value) -> std::string { return std::to_string(value); }
auto Boolean(bool value) -> std::string { return value ? "true" : "false"; }
auto Bytes(std::string_view raw) -> std::string {
  std::string out;
  if (!crypto::base64_decode(json::String(raw), out))
    throw std::runtime_error("invalid base64 on the Agent link");
  return out;
}
template <class Table, class Native>
auto Flat(const Native& value) -> std::string {
  return Quote(crypto::base64(flat::encode<Table>(value)));
}
template <class Table>
auto Unflat(std::string_view raw) {
  auto value = flat::decode<Table>(Bytes(raw));
  if (!value) throw std::runtime_error("invalid value on the Agent link");
  return std::move(*value);
}
auto Role(ModelRole role) -> std::string {
  switch (role) {
    case ModelRole::Main: return "main";
    case ModelRole::Helper: return "helper";
    case ModelRole::ScopedHelper: return "scoped_helper";
    case ModelRole::Guide: return "guide";
  }
  return "main";
}
auto ReadRole(const std::string& role) -> ModelRole {
  if (role == "helper") return ModelRole::Helper;
  if (role == "scoped_helper") return ModelRole::ScopedHelper;
  if (role == "guide") return ModelRole::Guide;
  return ModelRole::Main;
}
}  // namespace

auto Encode(const ProviderConfig& c) -> std::string {
  return json::Encode(json::Members{
      {"api", Quote(c.api == ProviderAPI::OpenAIResponses ? "openai"
                                                           : "anthropic")},
      {"auth", Quote(c.auth == ProviderAuth::None      ? "none"
                     : c.auth == ProviderAuth::ChatGPT ? "chatgpt"
                                                       : "api_key")},
      {"baseUrl", Quote(c.base_url)},
      {"model", Quote(c.model)},
      {"credential", Quote(c.credential)},
      {"effort", Quote(c.effort)},
      {"maxTokens", Number(c.max_tokens)},
      {"contextLimitTokens", Number(c.context_limit_tokens)},
      {"webSearch", Boolean(c.web_search)},
      {"searchAllowedDomains", Strings(c.search_allowed_domains)},
      {"searchBlockedDomains", Strings(c.search_blocked_domains)},
      {"fast", Boolean(c.fast)}});
}
auto DecodeProviderConfig(std::string_view raw) -> ProviderConfig {
  const auto in = json::Object(raw);
  ProviderConfig c;
  c.api = json::Text(in, "api") == "openai" ? ProviderAPI::OpenAIResponses
                                            : ProviderAPI::AnthropicMessages;
  const auto auth = json::Text(in, "auth");
  c.auth = auth == "none"      ? ProviderAuth::None
           : auth == "chatgpt" ? ProviderAuth::ChatGPT
                               : ProviderAuth::ApiKey;
  c.base_url = json::Text(in, "baseUrl");
  c.model = json::Text(in, "model");
  c.credential = json::Text(in, "credential");
  c.effort = json::Text(in, "effort");
  c.max_tokens = static_cast<uint32_t>(json::UInt(json::Get(in, "maxTokens")));
  c.context_limit_tokens =
      static_cast<uint32_t>(json::UInt(json::Get(in, "contextLimitTokens")));
  c.web_search = json::Bool(json::Get(in, "webSearch"));
  c.search_allowed_domains =
      DecodeStrings(json::Get(in, "searchAllowedDomains", "[]"));
  c.search_blocked_domains =
      DecodeStrings(json::Get(in, "searchBlockedDomains", "[]"));
  c.fast = json::Bool(json::Get(in, "fast"));
  return c;
}

auto Encode(const S::ProviderSelectionT& selection) -> std::string {
  return Flat<S::ProviderSelection>(selection);
}
auto DecodeSelection(std::string_view raw) -> S::ProviderSelectionT {
  return Unflat<S::ProviderSelection>(raw);
}
auto Encode(const A::HelperTaskT& task) -> std::string {
  return Flat<A::HelperTask>(task);
}
auto DecodeTask(std::string_view raw) -> A::HelperTaskT {
  return Unflat<A::HelperTask>(raw);
}
auto Encode(const A::EventT& event) -> std::string {
  return Flat<A::Event>(event);
}
auto DecodeEvent(std::string_view raw) -> A::EventT {
  return Unflat<A::Event>(raw);
}

auto Encode(const ToolCall& call) -> std::string {
  return json::Encode(json::Members{{"id", Quote(call.id)},
                                    {"name", Quote(call.name)},
                                    {"arguments", Quote(call.arguments)}});
}
auto DecodeCall(std::string_view raw) -> ToolCall {
  const auto in = json::Object(raw);
  return {json::Text(in, "id"), json::Text(in, "name"),
          json::Text(in, "arguments")};
}
auto Encode(const ToolResult& result) -> std::string {
  std::vector<std::string> images;
  for (const auto& image : result.images)
    images.push_back(json::Encode(json::Members{
        {"mediaType", Quote(image.media_type)}, {"data", Quote(image.data)}}));
  return json::Encode(json::Members{{"text", Quote(result.text)},
                                    {"isError", Boolean(result.is_error)},
                                    {"images", json::Encode(images)},
                                    {"resources", Strings(result.resource_ids)}});
}
auto DecodeResult(std::string_view raw) -> ToolResult {
  const auto in = json::Object(raw);
  ToolResult result;
  result.text = json::Text(in, "text");
  result.is_error = json::Bool(json::Get(in, "isError"));
  for (const auto& image : json::Array(json::Get(in, "images", "[]"))) {
    const auto fields = json::Object(image);
    result.images.push_back(
        {json::Text(fields, "mediaType"), json::Text(fields, "data")});
  }
  result.resource_ids = DecodeStrings(json::Get(in, "resources", "[]"));
  return result;
}
auto Encode(const std::optional<ToolResult>& result) -> std::string {
  return result ? Encode(*result) : "null";
}
auto DecodeOptionalResult(std::string_view raw) -> std::optional<ToolResult> {
  if (raw == "null") return std::nullopt;
  return DecodeResult(raw);
}

auto Encode(const ProjectToolCall& call) -> std::string {
  return json::Encode(json::Members{{"conversation", Quote(call.conversation)},
                                    {"project", Quote(call.project)},
                                    {"role", Quote(Role(call.role))},
                                    {"call", Encode(call.call)},
                                    {"args", json::Encode(call.args)},
                                    {"wait", Boolean(call.wait)},
                                    {"scope", Quote(call.scope)}});
}
auto DecodeProjectCall(std::string_view raw) -> ProjectToolCall {
  const auto in = json::Object(raw);
  ProjectToolCall call;
  call.conversation = json::Text(in, "conversation");
  call.project = json::Text(in, "project");
  call.role = ReadRole(json::Text(in, "role"));
  call.call = DecodeCall(json::Get(in, "call", "{}"));
  call.args = json::Object(json::Get(in, "args", "{}"));
  call.wait = json::Bool(json::Get(in, "wait"));
  call.scope = json::Text(in, "scope");
  return call;
}
auto Encode(const ProjectToolOutcome& outcome) -> std::string {
  return json::Encode(json::Members{{"output", Encode(outcome.output)},
                                    {"result", Quote(outcome.result)},
                                    {"receipt", Boolean(outcome.receipt)},
                                    {"cached", Boolean(outcome.cached)}});
}
auto DecodeOutcome(std::string_view raw) -> ProjectToolOutcome {
  const auto in = json::Object(raw);
  return {DecodeResult(json::Get(in, "output", "{}")),
          json::Text(in, "result"), json::Bool(json::Get(in, "receipt")),
          json::Bool(json::Get(in, "cached"))};
}

auto Encode(const StoredReceipt& r) -> std::string {
  return json::Encode(json::Members{{"id", Quote(r.id)},
                                    {"digest", Quote(r.digest)},
                                    {"state", Quote(r.state)},
                                    {"result", Quote(r.result)},
                                    {"error", Boolean(r.error)},
                                    {"project", Quote(r.project)},
                                    {"operation", Quote(r.operation)}});
}
auto DecodeReceipt(std::string_view raw) -> StoredReceipt {
  const auto in = json::Object(raw);
  return {json::Text(in, "id"),      json::Text(in, "digest"),
          json::Text(in, "state"),   json::Text(in, "result"),
          json::Bool(json::Get(in, "error")), json::Text(in, "project"),
          json::Text(in, "operation")};
}

auto Encode(const TurnHost::SkillSources& sources) -> std::string {
  return json::Encode(json::Members{{"path", Quote(sources.path)},
                                    {"folders", Strings(sources.folders)},
                                    {"trusted", Boolean(sources.trusted)}});
}
auto DecodeSkillSources(std::string_view raw) -> TurnHost::SkillSources {
  const auto in = json::Object(raw);
  return {json::Text(in, "path"),
          DecodeStrings(json::Get(in, "folders", "[]")),
          json::Bool(json::Get(in, "trusted"))};
}
auto Encode(const std::vector<ConversationHost::Approval>& approvals)
    -> std::string {
  std::vector<std::string> rows;
  for (const auto& approval : approvals)
    rows.push_back(json::Encode(json::Members{{"call", Quote(approval.call)},
                                              {"preview", Quote(approval.preview)},
                                              {"state", Quote(approval.state)}}));
  return json::Encode(rows);
}
auto DecodeApprovals(std::string_view raw)
    -> std::vector<ConversationHost::Approval> {
  std::vector<ConversationHost::Approval> out;
  for (const auto& row : json::Array(raw)) {
    const auto in = json::Object(row);
    out.push_back({json::Text(in, "call"), json::Text(in, "preview"),
                   json::Text(in, "state")});
  }
  return out;
}

auto Strings(const std::vector<std::string>& values) -> std::string {
  return json::Encode(values | std::views::transform(Quote));
}
auto DecodeStrings(std::string_view raw) -> std::vector<std::string> {
  std::vector<std::string> out;
  for (const auto& value : json::Array(raw)) out.push_back(json::String(value));
  return out;
}
auto OptionalString(const std::optional<std::string>& value) -> std::string {
  return value ? Quote(*value) : "null";
}
auto DecodeOptionalString(std::string_view raw) -> std::optional<std::string> {
  if (raw == "null") return std::nullopt;
  return json::String(raw);
}
}  // namespace tsugumi::agent::link
