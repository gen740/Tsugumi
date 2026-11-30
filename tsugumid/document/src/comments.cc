#include "tsugumi/document/comments.hh"

#include <algorithm>

#include "tsugumi/document/text.hh"

namespace tsugumi::comments {

// By id, the Card's own first: a copied Card in Card has comments with the same
// ids.
auto find(const std::vector<Comment>& list, const std::string& card,
          const std::string& id) -> const Comment* {
  const Comment* other = nullptr;
  for (const auto& c : list) {
    if (c.id != id) continue;
    if (c.card == card) return &c;
    if (!other) other = &c;
  }
  return other;
}

std::vector<Comment> parse(const std::string& card,
                           const std::string& comments_json) {
  std::vector<Comment> out;
  std::string buffer;
  try {
    buffer = document_text::parse(document_text::Schema::Comments,
                                  "_comments.json", comments_json);
  } catch (const std::exception&) {
    return {};
  }
  const auto& root =
      document_text::root<Tsugumi::Document::Comments>(buffer);
  for (const auto* c : *root.comments()) {
    Comment o;
    o.card = card;
    o.id = flatbuffers::GetString(c->id());
    o.text = c->text()->str();
    o.resolved = c->resolved().value_or(false);
    o.resolution = flatbuffers::GetString(c->resolution());
    o.author = c->author();
    o.edited_by = c->edited_by();
    o.state_by = c->state_by();
    if (const auto* cards = c->cards())
      for (const auto* k : *cards) o.cards.push_back(k->str());
    out.push_back(std::move(o));
  }
  return out;
}

auto of(const Files& files) -> std::vector<Comment> {
  std::vector<Comment> out;
  for (const auto& [path, text] : files) {
    if (!is_comments(path)) continue;
    if (auto card = card_of(path)) {
      auto list = parse(*card, text);
      out.insert(out.end(), list.begin(), list.end());
    }
  }
  return out;
}

std::vector<Change> changes(const std::vector<Comment>& before,
                            const std::vector<Comment>& after) {
  std::vector<Change> out;
  for (const auto& c : after) {
    const Comment* was = find(before, c.card, c.id);
    if (!was) {
      if (c.resolved)
        out.push_back({c.card, c.text, ChangeKind::resolved, c.state_by,
                       c.resolution, c.cards});
      else
        out.push_back({c.card, c.text, ChangeKind::added, c.author, "", {}});
    } else if (was->resolved != c.resolved) {
      if (c.resolved)
        out.push_back({c.card, c.text, ChangeKind::resolved, c.state_by,
                       c.resolution, c.cards});
      else
        out.push_back(
            {c.card, c.text, ChangeKind::reopened, c.state_by, "", {}});
    } else if (was->text != c.text) {
      out.push_back({c.card,
                     c.text,
                     ChangeKind::edited,
                     c.edited_by,
                     c.resolved ? c.resolution : "",
                     {}});
    }
  }
  for (const auto& c : before)
    if (!find(after, c.card, c.id))
      out.push_back(
          {c.card, c.text, ChangeKind::removed, Actor::none, "", {}});
  std::stable_sort(
      out.begin(), out.end(),
      [](const Change& a, const Change& b) { return a.card < b.card; });
  return out;
}

auto is_comments(const std::string& path) -> bool {
  auto rel = path;
  while (rel.starts_with("externals/")) {
    const auto slash = rel.find('/', 10);
    if (slash == std::string::npos) return false;
    rel.erase(0, slash + 1);
  }
  if (!rel.starts_with("definitions/")) return false;
  const auto slash = rel.find('/', 12);
  return slash != std::string::npos &&
         rel.substr(slash + 1) == "_comments.json";
}

auto card_of(const std::string& path) -> std::optional<std::string> {
  std::string rest = path, prefix;
  while (rest.starts_with("externals/")) {
    auto slash = rest.find('/', 10);
    if (slash == std::string::npos) return std::nullopt;
    prefix += rest.substr(10, slash - 10) + "/";
    rest.erase(0, slash + 1);
  }
  if (!rest.starts_with("definitions/")) return std::nullopt;
  const auto slash = rest.find('/', 12);
  if (slash == std::string::npos) return std::nullopt;
  return prefix + rest.substr(12, slash - 12);
}

}  // namespace tsugumi::comments
