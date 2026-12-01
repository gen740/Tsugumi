#pragma once

#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "host/process_lock.hh"
#include "tsugumi/protocol/card_enums_generated.h"
#include "tsugumi/protocol/service_common_generated.h"

namespace tsugumi::host {
using FailureCode = Tsugumi::Service::FailureCode;

// The code's name, the text people and external agents read.
inline auto FailureName(FailureCode code) -> std::string {
  return Tsugumi::Service::EnumNameFailureCode(code);
}

// A failure the core names as text (a Tsugumi.Data.FailureKind name, a
// DocumentError code or a tool result's "kind"); unknown names are
// internal_error.
inline auto FailureCodeNamed(std::string_view name) -> FailureCode {
  for (const auto code : Tsugumi::Service::EnumValuesFailureCode())
    if (code != FailureCode::unspecified &&
        name == Tsugumi::Service::EnumNameFailureCode(code))
      return code;
  return FailureCode::internal_error;
}

inline auto FailureCodeOf(Tsugumi::Data::FailureKind kind) -> FailureCode {
  return FailureCodeNamed(Tsugumi::Data::EnumNameFailureKind(kind));
}

struct Failure : std::runtime_error {
  Failure(FailureCode c, std::string message, std::string request = {})
      : std::runtime_error(std::move(message)),
        code(c),
        request_id(std::move(request)) {}
  FailureCode code;
  std::string request_id;
};

struct ConversationLockFailure : Failure {
  explicit ConversationLockFailure(std::optional<LockHolder> owner)
      : Failure(FailureCode::busy,
                owner ? owner->Description() +
                            " has this project's conversations open. "
                            "Quit it to free them, then reload."
                      : "Another Agent host has this project's "
                        "conversations open. Quit the host to free "
                        "them, then reload."),
        holder(std::move(owner)) {}
  std::optional<LockHolder> holder;
};
}  // namespace tsugumi::host

namespace tsugumi::agent {
using host::FailureCode;
}  // namespace tsugumi::agent
