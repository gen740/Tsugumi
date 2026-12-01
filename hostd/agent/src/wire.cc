#include "agent/wire.hh"

#include "tsugumi/util/json_object.hh"
#include "agent/runtime.hh"
#include "host/enum_names.hh"

namespace tsugumi::agent::wire {
namespace A = Tsugumi::Agent;


auto Messages(std::string_view stored)
    -> std::vector<std::unique_ptr<A::ModelMessageT>> {
  std::vector<std::unique_ptr<A::ModelMessageT>> out;
  for (const auto& raw : json::Array(stored)) {
    const auto o = json::Object(raw);
    auto m = std::make_unique<A::ModelMessageT>();
    m->role = host::EnumNamed(A::EnumValuesRole(), A::EnumNameRole,
                              json::Text(o, "role"));
    m->content_json = json::Get(o, "content", "[]");
    m->display = json::Text(o, "display");
    m->note = json::Text(o, "note");
    m->context_summary = json::Bool(json::Get(o, "contextSummary"));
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
auto Context(std::string_view stored) -> Tsugumi::Agent::ContextSizeT {
  const auto o = json::Object(stored);
  Tsugumi::Agent::ContextSizeT out;
  out.tokens = json::UInt(json::Get(o, "tokens"));
  out.window_tokens = json::UInt(json::Get(o, "windowTokens"));
  return out;
}
auto AppendStreaming(std::vector<std::unique_ptr<A::ModelMessageT>>& messages,
                     const std::string& text) -> void {
  if (text.empty()) return;
  auto streamed = std::make_unique<A::ModelMessageT>();
  streamed->role = A::Role::assistant;
  streamed->content_json = json::Encode(std::vector<std::string>{json::Encode(
      json::Members{{"type", json::Quote("text")}, {"text", json::Quote(text)}})});
  messages.push_back(std::move(streamed));
}

auto Event(A::EventKind kind, std::string text) -> A::EventT {
  A::EventT event;
  event.kind = kind;
  event.text = std::move(text);
  return event;
}

auto Event(const RuntimeEvent& source) -> A::EventT {
  auto event = Event(source.kind, source.text);
  event.message = source.text;
  event.input_json = source.text;
  event.code = source.error.code;
  event.provider_code = source.error.provider_code;
  event.id = source.id;
  event.name = source.name;
  event.ok = source.ok;
  event.index = source.index;
  return event;
}
}  // namespace tsugumi::agent::wire
