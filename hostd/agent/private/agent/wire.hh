#pragma once

#include <string>
#include <string_view>

#include "tsugumi/protocol/agent_generated.h"
#include "tsugumi/protocol/host_generated.h"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::agent::wire {

auto Event(Tsugumi::Agent::EventKind kind, std::string text = {})
    -> Tsugumi::Agent::EventT;

template <class T>
auto AgentReply(uint64_t id, T value) -> std::string {
  Tsugumi::Agent::ReplyT reply;
  reply.value.Set(std::move(value));
  Tsugumi::Agent::MessageT message;
  message.request_id = id;
  message.payload.Set(std::move(reply));
  flatbuffers::FlatBufferBuilder b;
  Tsugumi::Agent::FinishMessageBuffer(
      b, Tsugumi::Agent::Message::Pack(b, &message));
  return {reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()};
}

template <class T>
auto HostReply(uint64_t id, T value) -> std::string {
  Tsugumi::Host::ReplyT reply;
  reply.value.Set(std::move(value));
  Tsugumi::Host::MessageT message;
  message.request_id = id;
  message.payload.Set(std::move(reply));
  flatbuffers::FlatBufferBuilder b;
  Tsugumi::Host::FinishMessageBuffer(b,
                                     Tsugumi::Host::Message::Pack(b, &message));
  return {reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()};
}
template <class T>
auto HostEvent(T value) -> std::string {
  Tsugumi::Host::EventT event;
  event.value.Set(std::move(value));
  Tsugumi::Host::MessageT message;
  message.payload.Set(std::move(event));
  flatbuffers::FlatBufferBuilder b;
  Tsugumi::Host::FinishMessageBuffer(b,
                                     Tsugumi::Host::Message::Pack(b, &message));
  return {reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()};
}
}  // namespace tsugumi::agent::wire
