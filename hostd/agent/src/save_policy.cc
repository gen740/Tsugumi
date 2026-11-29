#include "agent/save_policy.hh"

#include <set>

#include "host/failure.hh"
#include "host/templates.hh"
#include "tsugumi/document/readme.hh"
#include "tsugumi/util/crypto.hh"

namespace tsugumi::agent {
namespace {
auto Blank(const std::string& text) -> bool {
  return text.find_first_not_of(" \t\r\n") == std::string::npos;
}
auto Object(const std::string& text) -> json::Members {
  try {
    return json::Object(text);
  } catch (const std::exception&) {
    return {};
  }
}
// A README's description and body; empty when it cannot be read.
auto Readme(const std::map<std::string, std::string>& files,
            const std::string& path) -> readme::Readme {
  if (!files.contains(path)) return {};
  return readme::parse(files.at(path)).value_or(readme::Readme{});
}
auto Bytes(const std::string& raw) -> std::string {
  if (raw.starts_with('"')) return json::String(raw);
  if (raw.starts_with('{')) {
    std::string out;
    if (!crypto::base64_decode(json::Text(json::Object(raw), "base64"), out))
      throw std::runtime_error("Invalid base64");
    return out;
  }
  std::string out;
  for (const auto& value : json::Array(raw))
    out += static_cast<char>(json::UInt(value));
  return out;
}
}  // namespace

auto PrepareAgentSave(host::SavePlan plan, const host::SaveBase& base,
                      const host::SaveRead& read,
                      const comments::ReserveComment& reserve,
                      const host::SourcePatches& patches) -> AgentSave {
  const auto rev = json::Get(base.snapshot, "rev");
  auto before = base.files;
  std::map<std::string, std::string> hashes;
  for (const auto& raw :
       json::Array(json::Get(base.snapshot, "sources", "[]"))) {
    const auto source = json::Object(raw);
    hashes[json::Text(source, "path")] = json::Text(source, "hash");
  }
  auto after = before;
  std::set<std::string> changed;
  for (auto& change : plan.changes) {
    auto& value = change->value;
    if (auto def = value.AsPutDefinition()) {
      const auto dir = "definitions/" + def->id + "/";
      after[dir + "_card.json"] = def->card_json;
      if (def->readme && !def->readme->text.empty())
        after[dir + "README.md"] = def->readme->text;
      else if (!def->readme && !def->keep_readme && !def->fill_description)
        after.erase(dir + "README.md");
      if (def->comments && !def->comments->text.empty())
        after[dir + "_comments.json"] = def->comments->text;
      else if (!def->comments && !def->keep_comments)
        after.erase(dir + "_comments.json");
      if (auto fill = std::move(def->fill_description);
          fill && !fill->text.empty()) {
        const auto path = dir + "README.md";
        if (!after.contains(path)) after[path] = host::CardReadme(def->id);
        auto text = Readme(after, path);
        if (Blank(text.fields["description"])) {
          text.fields["description"] = fill->text;
          after[path] = readme::print(text);
          def->readme = host::AuthoredText(after.at(path));
          def->keep_readme = false;
        }
      }
    } else if (auto remove = value.AsRemoveDefinition()) {
      const auto dir = "definitions/" + remove->id + "/";
      std::erase_if(
          after, [&](const auto& item) { return item.first.starts_with(dir); });
      changed.insert(remove->id);
    } else {
      std::string path;
      if (auto put = value.AsPutSource()) {
        path = put->path;
        after[path].assign(put->bytes.begin(), put->bytes.end());
      } else if (auto patch = value.AsPatchSource()) {
        path = patch->path;
        if (!before.contains(path))
          before[path] = Bytes(
              json::Get(read("project_file_read",
                             {{"path", json::Quote(path)}, {"at_rev", rev}}),
                        "bytes"));
        after[path] = patches.Project(before.at(path), *patch);
      } else if (auto remove = value.AsRemoveSource()) {
        path = remove->path;
        after.erase(path);
      } else
        continue;
      if (!comments::is_comments(path))
        if (auto card = comments::card_of(path);
            card && (value.AsRemoveSource() || !hashes.contains(path) ||
                     hashes.at(path) != crypto::sha256_hex(after.at(path))))
          changed.insert(*card);
    }
  }
  // A Draft's intent is Agent policy, checked before core permission approvals.
  for (const auto& [path, text] : before) {
    if (!path.ends_with("/_card.json") ||
        json::Text(Object(text), "type") != "draft")
      continue;
    const bool implemented =
        after.contains(path) &&
        json::Text(Object(after.at(path)), "type") != "draft";
    if (!implemented) continue;
    const auto readme_path = path.substr(0, path.size() - 10) + "README.md";
    auto old_readme = Readme(before, readme_path);
    auto new_readme = Readme(after, readme_path);
    auto fail = [&](const std::string& why) {
      throw host::Failure(
          "validation_failed",
          comments::card_of(path).value_or(path) + ": " + why);
    };
    if (!Blank(old_readme.fields["description"]) &&
        old_readme.fields["description"] != new_readme.fields["description"])
      fail(
          "README.md description changed; send what the Draft had, word for "
          "word");
    if (!Blank(old_readme.body) && old_readme.body != new_readme.body)
      fail("README.md body changed; send what the Draft had, word for word");
    if (Blank(new_readme.fields["description"]))
      fail(
          "README.md description is empty; write a one-line summary of what "
          "the Card does");
  }
  for (const auto& [path, text] : after)
    if (!comments::is_comments(path) &&
        (!before.contains(path) || before.at(path) != text))
      if (auto card = comments::card_of(path)) changed.insert(*card);
  const auto was = comments::of(before);
  const std::vector<std::string> cards(changed.begin(), changed.end());
  // Stamp only metadata written by this save. A keep-only save preserves it.
  for (auto& change : plan.changes) {
    auto& value = change->value;
    auto* def = value.AsPutDefinition();
    auto* put = value.AsPutSource();
    auto* patch = value.AsPatchSource();
    if (!def && !put && !patch) continue;
    const auto path = def   ? "definitions/" + def->id + "/_comments.json"
                      : put ? put->path
                            : patch->path;
    if (!comments::is_comments(path) || !after.contains(path)) continue;
    const auto original = after.at(path);
    auto& text = after.at(path);
    text = comments::stamped(original, comments::card_of(path).value_or(path),
                             was, cards, reserve);
    if (def) {
      if (text != original || def->comments) {
        def->comments = host::AuthoredText(text);
        def->keep_comments = false;
      }
    } else if (text != original) {
      Tsugumi::RPC::PutSourceT stamped;
      stamped.path = path;
      stamped.base_hash = put ? put->base_hash : patch->base_hash;
      stamped.bytes.assign(text.begin(), text.end());
      value.Set(std::move(stamped));
    }
  }
  return {std::move(plan), comments::changes(was, comments::of(after))};
}
}  // namespace tsugumi::agent
