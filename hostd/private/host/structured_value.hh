#pragma once

#include <set>

#include "host/document_spans.hh"
#include "tsugumi/protocol/host_generated.h"

namespace tsugumi::host {
inline auto ReadStructuredValue(const std::string& text, const Span& span)
    -> std::unique_ptr<Tsugumi::Host::StructuredValueT> {
  auto node = std::make_unique<Tsugumi::Host::StructuredValueT>();
  node->key = span.key;
  switch (span.kind) {
    case '{':
      node->kind = Tsugumi::Host::ValueKind::Object;
      break;
    case '[':
      node->kind = Tsugumi::Host::ValueKind::Array;
      break;
    case 'n':
      node->kind = Tsugumi::Host::ValueKind::Null;
      break;
    case 't':
      node->kind = Tsugumi::Host::ValueKind::BooleanTrue;
      break;
    case 'f':
      node->kind = Tsugumi::Host::ValueKind::BooleanFalse;
      break;
    case '"':
      node->kind = Tsugumi::Host::ValueKind::String;
      node->text = json::String(text.substr(span.start, span.end - span.start));
      break;
    default:
      node->kind = Tsugumi::Host::ValueKind::Number;
      node->text = text.substr(span.start, span.end - span.start);
  }
  for (const auto& child : span.children)
    node->children.push_back(ReadStructuredValue(text, child));
  return node;
}

inline auto StructuredText(const Tsugumi::Host::StructuredValueT& node)
    -> std::string;
inline auto StructuredMembers(const Tsugumi::Host::StructuredValueT& node)
    -> json::Members {
  if (node.kind != Tsugumi::Host::ValueKind::Object)
    throw Failure(FailureCode::invalid_request,
                  "selector match must be an object");
  json::Members members;
  for (const auto& child : node.children)
    if (!members.emplace(child->key, StructuredText(*child)).second)
      throw Failure(FailureCode::invalid_request,
                    "duplicate selector match member");
  return members;
}
inline auto StructuredText(const Tsugumi::Host::StructuredValueT& node)
    -> std::string {
  switch (node.kind) {
    case Tsugumi::Host::ValueKind::Object: {
      std::set<std::string_view> keys;
      std::string text = "{";
      for (const auto& child : node.children) {
        if (!keys.insert(child->key).second)
          throw Failure(FailureCode::invalid_request,
                        "duplicate object member");
        if (text.size() > 1) text += ',';
        text += json::Quote(child->key) + ':' + StructuredText(*child);
      }
      return text + '}';
    }
    case Tsugumi::Host::ValueKind::Array: {
      std::vector<std::string> values;
      for (const auto& child : node.children)
        values.push_back(StructuredText(*child));
      return json::Encode(values);
    }
    case Tsugumi::Host::ValueKind::Null:
      return "null";
    case Tsugumi::Host::ValueKind::BooleanTrue:
      return "true";
    case Tsugumi::Host::ValueKind::BooleanFalse:
      return "false";
    case Tsugumi::Host::ValueKind::String:
      return json::Quote(node.text);
    case Tsugumi::Host::ValueKind::Number:
      if (node.text.find_first_of("-0123456789") != 0)
        throw Failure(FailureCode::invalid_request, "invalid selector number");
      ValidJson(node.text);
      return node.text;
  }
  throw Failure(FailureCode::invalid_request, "unknown selector match kind");
}
inline auto ParseStructuredValue(const std::string& text)
    -> std::unique_ptr<Tsugumi::Host::StructuredValueT> {
  ValidJson(text);
  return ReadStructuredValue(text, Spans(text).Value());
}

}  // namespace tsugumi::host
