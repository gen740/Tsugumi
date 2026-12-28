#pragma once

#include <cctype>

#include "tsugumi/util/json_object.hh"

namespace tsugumi::json {
struct Span {
  size_t start = 0, end = 0, member_start = 0;
  std::string key;
  char kind = 0;
  std::vector<Span> children;
};
// Grammar and UTF-8 have already been validated by schema::validate. The
// scanner only locates spans; it never converts a JSON number to a machine
// number.
class Spans {
 public:
  explicit Spans(std::string_view text) : text_(text) {}
  auto Value(size_t depth = std::string_view::npos) -> Span {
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
          if (depth)
            key = json::String(text_.substr(key_start, pos_ - key_start));
          Space();
          ++pos_;
        }
        auto child = Value(depth ? depth - 1 : 0);
        child.key = std::move(key);
        child.member_start = start;
        if (depth) node.children.push_back(std::move(child));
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
  std::string_view text_;
  size_t pos_ = 0;
};
}  // namespace tsugumi::json
