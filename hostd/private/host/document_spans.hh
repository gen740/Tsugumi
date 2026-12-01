#pragma once

#include <cctype>

#include "host/failure.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::host {
struct Span {
  size_t start = 0, end = 0, member_start = 0;
  std::string key;
  char kind = 0;
  std::vector<Span> children;
};
// Grammar and UTF-8 have already been validated by schema::decode. The scanner
// only locates spans; it never converts a JSON number to a machine number.
class Spans {
 public:
  explicit Spans(const std::string& text) : text_(text) {}
  auto Value() -> Span {
    Space();
    Span node;
    node.start = pos_;
    node.member_start = pos_;
    node.kind = text_.at(pos_);
    if (node.kind == '{' || node.kind == '[') {
      const auto end = node.kind == '{' ? '}' : ']';
      ++pos_;
      Space();
      while (text_.at(pos_) != end) {
        const auto start = pos_;
        std::string key;
        if (node.kind == '{') {
          const auto key_start = pos_;
          String();
          key = json::String(text_.substr(key_start, pos_ - key_start));
          Space();
          ++pos_;
        }
        auto child = Value();
        child.key = std::move(key);
        child.member_start = start;
        node.children.push_back(std::move(child));
        Space();
        if (text_.at(pos_) == end) break;
        ++pos_;
        Space();
      }
      ++pos_;
    } else if (node.kind == '"') {
      String();
    } else {
      while (pos_ < text_.size() &&
             !std::isspace(static_cast<unsigned char>(text_[pos_])) &&
             text_[pos_] != ',' && text_[pos_] != ']' && text_[pos_] != '}')
        ++pos_;
    }
    node.end = pos_;
    return node;
  }

 private:
  auto Space() -> void {
    while (pos_ < text_.size() &&
           std::isspace(static_cast<unsigned char>(text_[pos_])))
      ++pos_;
  }
  auto String() -> void {
    ++pos_;
    while (text_.at(pos_) != '"') {
      if (text_[pos_] == '\\') ++pos_;
      ++pos_;
    }
    ++pos_;
  }
  const std::string& text_;
  size_t pos_ = 0;
};
inline auto ValidJson(const std::string& value) -> void {
  schema::Json parsed;
  if (auto error = schema::decode(value, parsed))
    throw Failure(FailureCode::validation_failed, error->message);
}
}  // namespace tsugumi::host
