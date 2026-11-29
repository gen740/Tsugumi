#include "agent/wire.hh"

#include "tsugumi/util/json_object.hh"

namespace tsugumi::agent::wire {
namespace A = Tsugumi::Agent;


auto Messages(std::string_view stored)
    -> std::vector<std::unique_ptr<A::ModelMessageT>> {
  std::vector<std::unique_ptr<A::ModelMessageT>> out;
  for (const auto& raw : json::Array(stored)) {
    const auto o = json::Object(raw);
    auto m = std::make_unique<A::ModelMessageT>();
    m->role = json::Text(o, "role");
    m->content_json = json::Get(o, "content", "[]");
    m->display = json::Text(o, "display");
    m->note = json::Text(o, "note");
    m->context_summary = json::Bool(json::Get(o, "contextSummary"));
    if (o.contains("providerContent"))
      m->provider_content_json = json::Get(o, "providerContent");
    m->provider_api = json::Text(o, "providerApi");
    out.push_back(std::move(m));
  }
  return out;
}

auto Usage(std::string_view stored) -> Tsugumi::Service::UsageT {
  const auto o = json::Object(stored);
  Tsugumi::Service::UsageT out;
  out.input_tokens = json::UInt(json::Get(o, "inputTokens"));
  out.output_tokens = json::UInt(json::Get(o, "outputTokens"));
  out.cache_read_tokens = json::UInt(json::Get(o, "cacheReadTokens"));
  out.cache_write_tokens = json::UInt(json::Get(o, "cacheWriteTokens"));
  return out;
}
auto AppendStreaming(std::vector<std::unique_ptr<A::ModelMessageT>>& messages,
                     const std::string& text) -> void {
  if (text.empty()) return;
  auto streamed = std::make_unique<A::ModelMessageT>();
  streamed->role = "assistant";
  streamed->content_json = json::Encode(std::vector<std::string>{json::Encode(
      json::Members{{"type", json::Quote("text")}, {"text", json::Quote(text)}})});
  messages.push_back(std::move(streamed));
}

auto Event(std::string_view stored) -> A::EventT {
  const auto o = json::Object(stored);
  A::EventT out;
  out.kind = json::Text(o, "kind");
  out.code = json::Text(o, "code");
  out.call_id = json::Text(o, "call_id");
  out.text = json::Text(o, "text");
  out.message = json::Text(o, "message");
  out.input_json = json::Text(o, "input");
  out.id = json::Text(o, "id");
  out.name = json::Text(o, "name");
  out.ok = json::Bool(json::Get(o, "ok", "true"));
  out.index = json::UInt(json::Get(o, "index"));
  for (const auto& raw : json::Array(json::Get(o, "asked", "[]")))
    out.asked.push_back(json::String(raw));
  if (o.contains("event"))
    out.event = std::make_unique<A::EventT>(Event(json::Get(o, "event")));
  return out;
}
}  // namespace tsugumi::agent::wire
