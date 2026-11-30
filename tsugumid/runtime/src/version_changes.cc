// What changed in a version: its neutral change record (a version note), its
// bounded text diff and its comment changes.
#include <algorithm>
#include <map>
#include <set>

#include "model.hh"
#include "tsugumi/document/text.hh"
#include "tsugumi/protocol/tsugumi_generated.h"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/text.hh"
#include "version_git.hh"
#include "versions.hh"

namespace tsugumi {
namespace stdfs = std::filesystem;

using version_git::Blob;
using version_git::check;
using version_git::Commit;
using version_git::compare_comments;
using version_git::Diff;
using version_git::file_at;
using version_git::GitOut;
using version_git::hex;
using version_git::kRecordRef;
using version_git::lookup_version;
using version_git::open;
using version_git::parent_tree;
using version_git::Patch;
using version_git::read_note;
using version_git::Repo;
using version_git::Tree;
using version_git::write_note;

namespace {

namespace D = Tsugumi::Document;

auto diff_reads(const std::string& path) -> bool {
  if (path == "tsugumi.json" || Document::is_lock_file(path))
    return true;  // layout.bin is where things sit, not what they do
  std::vector<std::string> parts;
  for (const auto& p : stdfs::path(path)) parts.push_back(p.string());
  if (parts.empty()) return false;
  size_t i = 0;
  while (i + 1 < parts.size() && parts[i] == "externals") i += 2;
  if (i == parts.size() - 1) return parts[i] == "tsugumi.json";
  if (i + 2 >= parts.size() || parts[i] != "definitions") return false;
  // Card data directories and CSV data are outside the model-visible diff.
  return std::find(parts.begin() + i + 2, parts.end() - 1, "data") ==
             parts.end() - 1 &&
         stdfs::path(path).extension() != ".csv";
}

auto diff_text_blob(git_repository* repo, const git_diff_file& file) -> bool {
  if (file.mode == 0) return true;  // Added and deleted files have one side.
  if (file.mode != GIT_FILEMODE_BLOB &&
      file.mode != GIT_FILEMODE_BLOB_EXECUTABLE)
    return false;
  Blob blob;
  check(git_blob_lookup(GitOut(blob), repo, &file.id), "diff blob");
  constexpr size_t kMaxFileSize = 1024 * 1024;
  constexpr size_t kBinaryProbeSize = 8192;
  const auto size = git_blob_rawsize(blob.get());
  if (size == 0) return true;
  if (size > kMaxFileSize) return false;
  const std::string_view prefix(
      static_cast<const char*>(git_blob_rawcontent(blob.get())),
      std::min<size_t>(size, kBinaryProbeSize));
  return !prefix.contains('\0');
}

// Every file supplied through a Card's src/ counts as a source input in
// version notes. Only its path is read.
auto source_input(const std::string& path) -> bool {
  std::vector<std::string> parts;
  for (const auto& part : stdfs::path(path)) parts.push_back(part.string());
  size_t i = 0;
  while (i + 1 < parts.size() && parts[i] == "externals") i += 2;
  return i + 3 < parts.size() && parts[i] == "definitions" &&
         parts[i + 2] == "src";
}

// A version's tsugumi.json; an absent one is an empty project.
auto project_document(const std::optional<std::string>& text,
                      const std::string& path) -> D::ProjectT {
  D::ProjectT out;
  if (!text) return out;
  try {
    document_text::root<D::Project>(
        document_text::parse(document_text::Schema::Project, path, *text))
        .UnPackTo(&out);
  } catch (const DocumentError& error) {
    throw Failed(FailureKind::invalid_document, error.what());
  }
  return out;
}

}  // namespace

// Read full trees, independently of the cut-down text sent to a model. Never
// include parameter values, source contents, data files or inferred intent.
auto Versions::note(const std::string& commit) -> VersionNoteData {
  std::lock_guard<std::mutex> l(mu_);
  Repo r;
  if (!open(r, root_))
    throw Failed(FailureKind::not_found, "Project has no version repository");
  Commit c;
  lookup_version(r.get(), commit, c);
  const auto oid = *git_commit_id(c.get());
  Tree mine, theirs;
  check(git_commit_tree(GitOut(mine), c.get()), "tree");
  parent_tree(c.get(), theirs);
  VersionNoteData out;
  out.commit = hex(&oid);
  if (auto record = read_note(r.get(), kRecordRef, oid)) {
    out.facts = std::move(*record);
    return out;
  }
  Diff d;
  check(git_diff_tree_to_tree(GitOut(d), r.get(), theirs.get(), mine.get(),
                              nullptr),
        "diff");
  std::set<std::string> added, removed;
  std::map<std::string, std::set<std::string>> changed;
  bool workflow = false;
  const auto project_at = [&](git_tree* tree, const std::string& path) {
    return project_document(file_at(r.get(), tree, path.c_str()), path);
  };
  const auto ids = [](const D::ProjectT& p) {
    std::set<std::string> result;
    if (p.canvas)
      for (const auto& card : p.canvas->cards) result.insert(card->id);
    return result;
  };
  const auto wires = [](const D::ProjectT& p) {
    std::map<std::string, std::set<std::string>> result;
    if (p.canvas)
      for (const auto& wire : p.canvas->connections) {
        const auto endpoint_text = [](const D::EndpointT* endpoint) {
          if (!endpoint) return std::string();
          return endpoint->card + std::string(1, '\x1f') + endpoint->port;
        };
        const auto encoded = endpoint_text(wire->from.get()) +
                             std::string(1, '\x1e') +
                             endpoint_text(wire->to.get());
        for (const auto* endpoint : {wire->from.get(), wire->to.get()})
          if (endpoint) result[endpoint->card].insert(encoded);
      }
    return result;
  };
  // The project's settings without its canvas.
  const auto settings = [](D::ProjectT p) {
    p.canvas = std::make_unique<D::GraphT>();
    return document_text::print(document_text::Schema::Project,
                                document_text::pack<D::Project>(p));
  };
  for (size_t i = 0; i < git_diff_num_deltas(d.get()); ++i) {
    const auto* delta = git_diff_get_delta(d.get(), i);
    const std::string path =
        delta->new_file.path ? delta->new_file.path : delta->old_file.path;
    const bool source = source_input(path) || Document::is_lock_file(path);
    // Other files are opaque to the run definition (including README.md).
    const auto filename = stdfs::path(path).filename().string();
    if (!source && filename != "tsugumi.json" && filename != "_card.json" &&
        filename != "_outputs.fbs" && filename != "default.nix" &&
        filename != "params.nix")
      continue;
    auto card = card_of(path);
    if (!card) continue;
    if (!source && filename == "tsugumi.json") {
      const auto before = project_at(theirs.get(), path),
                 after = project_at(mine.get(), path);
      const auto old_ids = ids(before), new_ids = ids(after);
      // card_of(tsugumi.json) is the containing Workflow; its children use it
      // as a prefix.
      const std::string prefix = card->empty() ? "" : *card + "/";
      for (const auto& id : new_ids)
        if (!old_ids.count(id)) added.insert(prefix + id);
      for (const auto& id : old_ids)
        if (!new_ids.count(id)) removed.insert(prefix + id);
      auto old_wires = wires(before), new_wires = wires(after);
      auto all = old_ids;
      all.insert(new_ids.begin(), new_ids.end());
      for (const auto& id : all)
        if (old_wires[id] != new_wires[id])
          changed[prefix + id].insert("wiring");
      if (settings(std::move(before)) != settings(std::move(after))) {
        if (card->empty())
          workflow = true;
        else
          changed[*card].insert("definition");
      }
    } else if (!source && filename == "_card.json") {
      const auto old_text = file_at(r.get(), theirs.get(), path.c_str());
      const auto new_text = file_at(r.get(), mine.get(), path.c_str());
      if (!old_text || !new_text ||
          document_text::canonical(document_text::Schema::Card, path,
                                   *old_text) !=
              document_text::canonical(document_text::Schema::Card, path,
                                       *new_text))
        changed[*card].insert("definition");
    } else if (!source && filename == "params.nix") {
      changed[*card].insert("parameters");
    } else {
      changed[*card].insert(source ? "source" : "definition");
    }
  }
  for (const auto& id : added) changed.erase(id);
  for (const auto& id : removed) changed.erase(id);
  Tsugumi::RPC::VersionChangesT facts;
  facts.added.assign(added.begin(), added.end());
  facts.removed.assign(removed.begin(), removed.end());
  facts.workflow = workflow;
  for (const auto& [id, kinds] : changed) {
    auto change = std::make_unique<Tsugumi::RPC::VersionCardChangeT>();
    change->card = id;
    change->kinds.assign(kinds.begin(), kinds.end());
    facts.changed.push_back(std::move(change));
  }
  out.facts = flat::encode<Tsugumi::RPC::VersionChanges>(facts);
  write_note(r.get(), kRecordRef, oid, out.facts);
  return out;
}

auto Versions::diff(const std::string& commit, const std::string& from)
    -> VersionDiffData {
  std::lock_guard lock(mu_);
  Repo repo;
  if (!open(repo, root_))
    throw Failed(FailureKind::not_found, "Project has no version repository");
  Commit target;
  lookup_version(repo.get(), commit, target);
  Tree mine, theirs;
  check(git_commit_tree(GitOut(mine), target.get()), "tree");
  if (from.empty()) {
    parent_tree(target.get(), theirs);
  } else {
    Commit base;
    lookup_version(repo.get(), from, base);
    check(git_commit_tree(GitOut(theirs), base.get()), "base tree");
  }
  git_diff_options options;
  check(git_diff_options_init(&options, GIT_DIFF_OPTIONS_VERSION),
        "diff options");
  options.context_lines = 2;
  Diff changes;
  check(git_diff_tree_to_tree(GitOut(changes), repo.get(), theirs.get(),
                              mine.get(), &options),
        "diff");
  // Bound model input and keep one file from using the full patch budget.
  constexpr size_t kDiffLimit = 12000;
  constexpr size_t kDiffFileLimit = 4000;
  VersionDiffData out;
  for (size_t i = 0; i < git_diff_num_deltas(changes.get()); ++i) {
    const auto* delta = git_diff_get_delta(changes.get(), i);
    const char* path =
        delta->new_file.path ? delta->new_file.path : delta->old_file.path;
    if (!path || !diff_reads(path) ||
        !diff_text_blob(repo.get(), delta->old_file) ||
        !diff_text_blob(repo.get(), delta->new_file))
      continue;
    Patch patch;
    check(git_patch_from_diff(GitOut(patch), changes.get(), i), "file patch");
    if (!patch) continue;
    struct Buffer {
      git_buf value = GIT_BUF_INIT;
      ~Buffer() { git_buf_dispose(&value); }
    } buf;
    check(git_patch_to_buf(&buf.value, patch.get()), "patch text");
    if (!buf.value.size) continue;
    auto patch_text =
        text::replace_invalid_utf8(std::string(buf.value.ptr, buf.value.size));
    if (patch_text.size() > kDiffFileLimit) {
      auto end = kDiffFileLimit;
      while (text::is_utf8_continuation(patch_text[end])) --end;
      patch_text.resize(end);
      out.truncated = true;
    }
    if (patch_text.back() != '\n') patch_text += '\n';
    if (out.text.size() + patch_text.size() > kDiffLimit) {
      out.truncated = true;
      break;
    }
    out.text += patch_text;
  }
  return out;
}

auto Versions::comment_changes(const std::string& commit)
    -> std::vector<comments::Change> {
  std::lock_guard lock(mu_);
  Repo repo;
  if (!open(repo, root_))
    throw Failed(FailureKind::not_found, "Project has no version repository");
  Commit target;
  lookup_version(repo.get(), commit, target);
  Tree mine, theirs;
  check(git_commit_tree(GitOut(mine), target.get()), "tree");
  parent_tree(target.get(), theirs);
  return compare_comments(repo.get(), theirs.get(), mine.get());
}

}  // namespace tsugumi
