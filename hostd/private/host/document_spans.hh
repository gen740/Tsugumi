#pragma once

#include "host/failure.hh"
#include "tsugumi/util/json_spans.hh"

namespace tsugumi::host {
using json::Span;
using json::Spans;

inline auto ValidJson(const std::string& value) -> void {
  if (auto error = schema::validate(value))
    throw Failure(FailureCode::validation_failed, error->message);
}
}  // namespace tsugumi::host
