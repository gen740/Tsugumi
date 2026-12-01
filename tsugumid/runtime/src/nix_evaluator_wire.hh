// The private framing between the core and its Nix evaluator process
// (protocol/nix_evaluator.fbs): one verified FlatBuffer per Nix string.
#pragma once

#include <cstddef>
#include <memory>
#include <nix/util/serialise.hh>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "nix_eval.hh"
#include "tsugumi/protocol/nix_evaluator_generated.h"

namespace tsugumi::nix_eval {

namespace E = Tsugumi::NixEvaluator;

// The evaluator process's descriptors: its connection to the core, and a pipe
// whose end tells it the core is gone.
constexpr int kEvaluatorSocket = 3;
constexpr int kCoreLifetime = 4;

// The bytes of an expression's JSON value, and of its built files' paths and
// contents.
inline constexpr size_t kExpressionBytes = 8u << 20;

template <class Table>
auto receive(nix::Source& source) -> typename Table::NativeTableType {
  const auto bytes = nix::readString(source);
  flatbuffers::Verifier verifier(reinterpret_cast<const uint8_t*>(bytes.data()),
                                 bytes.size());
  if (!verifier.VerifyBuffer<Table>(nullptr))
    throw std::runtime_error("invalid Nix evaluator message");
  typename Table::NativeTableType result;
  flatbuffers::GetRoot<Table>(bytes.data())->UnPackTo(&result);
  return result;
}

template <class Table, class Message>
auto send(nix::FdSink& sink, Message&& message, std::string system = {})
    -> void {
  typename Table::NativeTableType envelope;
  if constexpr (std::is_same_v<Table, E::Request>)
    envelope.system = std::move(system);
  envelope.body.Set(std::forward<Message>(message));
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(Table::Pack(builder, &envelope));
  sink << std::string_view(
      reinterpret_cast<const char*>(builder.GetBufferPointer()),
      builder.GetSize());
  sink.flush();
}

auto pack_source(const std::string& name, const NixSource& source)
    -> Tsugumi::Document::LockEntryT;
auto unpack_source(const Tsugumi::Document::LockEntryT& source) -> NixSource;
auto pack_scope(const NixCall& call) -> std::unique_ptr<E::ScopeT>;
auto unpack_scope(const E::ScopeT& data, NixCall& call) -> void;

}  // namespace tsugumi::nix_eval
