#pragma once

#include <flatbuffers/flatbuffers.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace tsugumi::host::state_file {

// A table of protocol/host_state.fbs as the bytes hostd stores.
template <class T>
auto Pack(const typename T::NativeTableType& object) -> std::string {
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(T::Pack(builder, &object));
  return {reinterpret_cast<const char*>(builder.GetBufferPointer()),
          builder.GetSize()};
}

// The stored table, or the empty one when nothing is stored or the bytes do
// not verify: hostd is their only writer, so such bytes are not a document
// anyone could repair.
template <class T>
auto Unpack(std::optional<std::string_view> bytes) ->
    typename T::NativeTableType {
  if (!bytes || bytes->empty()) return {};
  flatbuffers::Verifier verifier(
      reinterpret_cast<const uint8_t*>(bytes->data()), bytes->size());
  if (!verifier.VerifyBuffer<T>(nullptr)) return {};
  typename T::NativeTableType out;
  flatbuffers::GetRoot<T>(bytes->data())->UnPackTo(&out);
  return out;
}

}  // namespace tsugumi::host::state_file
