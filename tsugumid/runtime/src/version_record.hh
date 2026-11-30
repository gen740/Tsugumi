// Git commit messages. Card references are permanent ids.
#pragma once

#include <string>

#include "tsugumi/protocol/tsugumi_generated.h"

namespace tsugumi::version_record {
using Kind = Tsugumi::RPC::VersionCommitKind;
inline auto commit(Kind kind, const std::string& card = "") -> std::string {
  if (kind == Kind::create) return "Initialize Tsugumi project";
  if (kind == Kind::checkout) return "Restore Tsugumi version";
  return "Run Tsugumi card " + card;
}
}  // namespace tsugumi::version_record
