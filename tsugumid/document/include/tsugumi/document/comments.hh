#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "tsugumi/protocol/tsugumi_generated.h"

namespace tsugumi::comments {

using Actor = Tsugumi::Document::CommentActor;
using ChangeKind = Tsugumi::RPC::CommentChange;

struct Comment {
  std::string card;
  std::string id;
  std::string text;
  bool resolved = false;
  std::string resolution;
  Actor author = Actor::none;  // none: not recorded (written by hand)
  Actor edited_by = Actor::none;   // who last changed the text
  Actor state_by = Actor::none;    // who last resolved or reopened it
  std::vector<std::string> cards;  // what the save that resolved it changed
};

// What one state of a project did to a comment, from an earlier one.
struct Change {
  std::string card;
  std::string text;
  ChangeKind change = ChangeKind::unspecified;
  Actor by = Actor::none;  // not recorded: always for removed
  std::string resolution;
  std::vector<std::string> cards;
};

// The comments of a _comments.json (none when it is not valid).
std::vector<Comment> parse(const std::string& card,
                           const std::string& comments_json);

auto find(const std::vector<Comment>& list, const std::string& card,
          const std::string& id) -> const Comment*;

// Told apart by id, so a comment follows a Card that was renamed or split. A
// comment written and resolved within the two states is resolved.
std::vector<Change> changes(const std::vector<Comment>& before,
                            const std::vector<Comment>& after);

using Files = std::map<std::string, std::string>;
// Definition paths use ids, including nested external project directories.
auto is_comments(const std::string& path) -> bool;
auto card_of(const std::string& path) -> std::optional<std::string>;
auto of(const Files& files) -> std::vector<Comment>;
}  // namespace tsugumi::comments
