#include "agent/wire.hh"

#include "tsugumi/util/json_object.hh"
#include "agent/tool_types.hh"
#include "host/enum_names.hh"

namespace tsugumi::agent::wire {
namespace A = Tsugumi::Agent;


auto Event(A::EventKind kind, std::string text) -> A::EventT {
  A::EventT event;
  event.kind = kind;
  event.text = std::move(text);
  return event;
}

}  // namespace tsugumi::agent::wire
