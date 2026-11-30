#include "versions.hh"

#include <fcntl.h>
#include <git2.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>
#include <ranges>
#include <set>
#include <sstream>
#include <stdexcept>
#include <system_error>

#include "model.hh"
#include "tsugumi/document/graph.hh"
#include "tsugumi/document/text.hh"
#include "tsugumi/protocol/runtime_state_generated.h"
#include "tsugumi/protocol/version_state_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/log.hh"
#include "tsugumi/util/text.hh"
#include "version_files.hh"
#include "version_git.hh"
#include "version_record.hh"

namespace tsugumi {
namespace stdfs = std::filesystem;

using version_git::Blob;
using version_git::check;
using version_git::Commit;
using version_git::commit_tree;
using version_git::compare_comments;
using version_git::Diff;
using version_git::file_at;
using version_git::GitOut;
using version_git::head_oid;
using version_git::hex;
using version_git::Index;
using version_git::init_once;
using version_git::kNotesRef;
using version_git::kRecordRef;
using version_git::lookup_version;
using version_git::new_branch_name;
using version_git::Object;
using version_git::open;
using version_git::parent_tree;
using version_git::Patch;
using version_git::project_dirty;
using version_git::read_note;
using version_git::Ref;
using version_git::RefIter;
using version_git::Repo;
using version_git::resolve_commit;
using version_git::Sig;
using version_git::signature;
using version_git::stage_project;
using version_git::Tree;
using version_git::VersionFiles;
using version_git::Walk;
using version_git::write_note;

namespace {

constexpr const char* kHistoryFile = ".tsugumi-history";
constexpr const char* kIgnore = ".tsugumi/\n.DS_Store\n";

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

namespace D = Tsugumi::Document;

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

// What a Card is in this version and, for a Merge, how many ports
// it fans over: the same answers graph.cc gives from the same files.
void read_definition(git_repository* r, git_tree* tree,
                     VersionCanvasData::Card& card) {
  const std::string dir = "definitions/" + card.id + "/";
  const auto text = file_at(r, tree, (dir + "_card.json").c_str());
  // A definition this build cannot read has no kind.
  DefinitionDoc def;
  try {
    if (!text) return;
    def.card_buffer = parse_card_json(card.id, *text).buffer;
  } catch (const DocumentError&) {
    return;
  }
  const CardType kind = card_type_of(def);
  card.kind = card_type_name(kind);
  if (kind == CardType::Merge) {
    if (const auto* inputs = def.card().inputs())
      card.fan = static_cast<uint32_t>(inputs->size());
  }
}

std::string iso(int64_t seconds) {
  std::time_t t = static_cast<std::time_t>(seconds);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

}  // namespace

Versions::Versions(stdfs::path root) : root_(std::move(root)) { init_once(); }
Versions::~Versions() = default;

bool Versions::enabled() const {
  std::lock_guard<std::mutex> l(mu_);
  Repo r;
  return open(r, root_);
}

std::string Versions::iso_utc(int64_t ms) { return iso(ms / 1000); }

namespace {

auto encode_runs(const std::vector<VersionRunNote>& entries) -> std::string {
  Tsugumi::Version::RunsT runs;
  for (const auto& entry : entries) {
    auto run = std::make_unique<Tsugumi::Version::RunT>();
    run->run_id = entry.run_id;
    run->state = entry.state;
    run->ended = entry.ended;
    run->seconds = entry.seconds;
    run->facts.assign(entry.facts.begin(), entry.facts.end());
    runs.runs.push_back(std::move(run));
  }
  return flat::encode<Tsugumi::Version::Runs>(runs);
}

auto decode_runs(const std::string& bytes) -> std::vector<VersionRunNote> {
  const auto runs = flat::decode<Tsugumi::Version::Runs>(bytes);
  if (!runs) throw Failed(FailureKind::invalid_document, "invalid Git run note");
  std::vector<VersionRunNote> out;
  for (const auto& run : runs->runs)
    out.push_back({run->run_id, run->state, run->ended, run->seconds,
                   std::string(run->facts.begin(), run->facts.end())});
  return out;
}

}  // namespace

std::optional<std::string> Versions::card_of(const std::string& path) {
  if (path == "tsugumi.json" || path == "tsugumi.lock" ||
      path == "layout.bin" || path.starts_with("notes/"))
    return std::string();
  std::vector<std::string> parts;
  for (const auto& p : stdfs::path(path)) parts.push_back(p.string());
  std::string prefix;
  size_t i = 0;
  while (i + 1 < parts.size() && parts[i] == "externals") {
    prefix += parts[i + 1] + "/";
    i += 2;
    if (i < parts.size() &&
        (parts[i] == "tsugumi.json" || parts[i] == "tsugumi.lock" ||
         parts[i] == "layout.bin"))
      return prefix.substr(0, prefix.size() - 1);  // the Card in Card itself
  }
  if (i + 2 < parts.size() && parts[i] == "definitions")
    return prefix + parts[i + 1];
  return std::nullopt;
}

std::string Versions::init() {
  std::lock_guard<std::mutex> l(mu_);
  Repo r;
  if (open(r, root_)) {
    auto h = head_oid(r.get());
    return h ? hex(&*h) : "";
  }
  check(git_repository_init(GitOut(r), root_.c_str(), false), "init");
  if (!stdfs::exists(root_ / ".gitignore"))
    fs::write_atomic(root_ / ".gitignore", kIgnore, 0644);
  auto history = fs::read_file(root_ / kHistoryFile);
  std::error_code ec;
  stdfs::remove(root_ / kHistoryFile, ec);
  auto tip = stage_project(r.get(), root_);
  if (!history) {
    commit_tree(r.get(), tip, {}, version_record::commit("create"), "HEAD");
    auto h = head_oid(r.get());
    if (!h)
      throw Failed(FailureKind::persistence_failed, "missing version HEAD");
    return hex(&*h);
  }
  // A demo's history: each commit is the files on disk with its differences,
  // built without touching the working tree, which is the head's tip.
  const VersionFiles version_files(root_);
  // A FlatBuffer of Tsugumi.State.History (protocol/runtime_state.fbs).
  const auto hf = flat::decode<Tsugumi::State::History>(*history);
  if (!hf)
    throw Failed(FailureKind::invalid_document,
                 std::string(kHistoryFile) + " is not a version history");
  std::map<std::string, git_oid> ids;
  for (const auto& c : hf->commits) {
    const std::string& cid = c->id;
    const std::string& message = c->message;
    const auto when = static_cast<int64_t>(c->time);
    Index idx;
    check(git_index_new(GitOut(idx)), "index");
    Tree tip_tree;
    check(git_tree_lookup(GitOut(tip_tree), r.get(), &tip), "tree");
    check(git_index_read_tree(idx.get(), tip_tree.get()), "read tree");
    for (const auto& path : c->removed)
      git_index_remove_bypath(idx.get(), path.c_str());
    for (const auto& file : c->files) {
      if (!version_files.includes(file->path)) continue;
      git_index_entry e{};
      e.mode = GIT_FILEMODE_BLOB;
      e.path = file->path.c_str();
      check(git_blob_create_from_buffer(&e.id, r.get(), file->bytes.data(),
                                        file->bytes.size()),
            "blob " + file->path);
      check(git_index_add(idx.get(), &e), "add " + file->path);
    }
    git_oid tree;
    check(git_index_write_tree_to(&tree, idx.get(), r.get()), "tree");
    std::vector<git_oid> parents;
    for (const auto& p : c->parents) {
      auto it = ids.find(p);
      if (it == ids.end())
        throw Failed(FailureKind::invalid_document,
                     std::string(kHistoryFile) + ": unknown parent " + p);
      parents.push_back(it->second);
    }
    auto id = commit_tree(r.get(), tree, parents, message, nullptr, when);
    git_oid oid;
    git_oid_fromstr(&oid, id.c_str());
    ids[cid] = oid;
    if (!c->runs.empty()) {
      std::vector<VersionRunNote> runs;
      for (const auto& run : c->runs)
        runs.push_back({run->run_id, run->state, run->ended, run->seconds, {}});
      write_note(r.get(), kNotesRef, oid, encode_runs(runs), when);
    }
    if (!c->tag.empty()) {
      Object target;
      check(git_object_lookup(GitOut(target), r.get(), &oid, GIT_OBJECT_COMMIT),
            "tag target");
      Sig sig;
      signature(sig, r.get(), when);
      const auto& msg = c->tag_message.empty() ? c->tag : c->tag_message;
      git_oid t;
      check(git_tag_create(&t, r.get(), c->tag.c_str(), target.get(), sig.get(),
                           msg.c_str(), 0),
            "tag");
    }
  }
  for (const auto& branch : hf->branches) {
    const auto& name = branch->name;
    const auto& commit = branch->commit;
    auto it = ids.find(commit);
    if (it == ids.end())
      throw Failed(FailureKind::invalid_document,
                   std::string(kHistoryFile) + ": unknown commit " + commit);
    Commit c;
    check(git_commit_lookup(GitOut(c), r.get(), &it->second), "branch target");
    Ref ref;
    check(git_branch_create(GitOut(ref), r.get(), name.c_str(), c.get(), 1),
          "branch " + name);
  }
  check(git_repository_set_head(r.get(), ("refs/heads/" + hf->head).c_str()),
        "head");
  // The index follows the head (the files on disk already are its tip).
  auto h = head_oid(r.get());
  if (!h) throw Failed(FailureKind::persistence_failed, "missing version HEAD");
  Object head;
  check(git_object_lookup(GitOut(head), r.get(), &*h, GIT_OBJECT_COMMIT),
        "head");
  check(git_reset(r.get(), head.get(), GIT_RESET_MIXED, nullptr), "reset");
  return hex(&*h);
}

namespace {
auto commit_worktree(git_repository* repo, const stdfs::path& root,
                     const std::string& message,
                     const Document* accepted = nullptr) -> std::string {
  auto tree = stage_project(repo, root, true, accepted);
  auto head = head_oid(repo);
  if (head) {
    Commit c;
    check(git_commit_lookup(GitOut(c), repo, &*head), "head");
    if (git_oid_equal(git_commit_tree_id(c.get()), &tree)) return hex(&*head);
    if (git_repository_head_detached(repo) == 1) {
      // Started from an older version: the new commit opens a branch.
      auto name = new_branch_name(repo, hex(&*head));
      Ref ref;
      check(git_branch_create(GitOut(ref), repo, name.c_str(), c.get(), 0),
            "branch");
      check(git_repository_set_head(repo, ("refs/heads/" + name).c_str()),
            "head");
    }
  }
  std::vector<git_oid> parents;
  if (head) parents.push_back(*head);
  return commit_tree(repo, tree, parents, message, "HEAD");
}
}  // namespace

std::string Versions::commit_all(const std::string& message,
                                 const Document* accepted) {
  std::lock_guard<std::mutex> l(mu_);
  Repo r;
  if (!open(r, root_)) return "";
  return commit_worktree(r.get(), root_, message, accepted);
}

auto Versions::note_run(const std::string& commit, const VersionRunNote& run) -> bool {
  std::lock_guard<std::mutex> l(mu_);
  Repo r;
  if (!open(r, root_)) return false;
  git_oid oid;
  if (!resolve_commit(r.get(), commit, oid)) return false;
  std::vector<VersionRunNote> runs;
  if (const auto note = read_note(r.get(), kNotesRef, oid))
    runs = decode_runs(*note);
  const auto existing = std::ranges::find(runs, run.run_id, &VersionRunNote::run_id);
  if (existing == runs.end())
    runs.push_back(run);
  else
    *existing = run;
  write_note(r.get(), kNotesRef, oid, encode_runs(runs));
  return true;
}

std::string Versions::mark(const std::string& name,
                           const std::string& message) {
  {
    std::lock_guard<std::mutex> l(mu_);
    int valid = 0;
    git_reference_name_is_valid(&valid, ("refs/tags/" + name).c_str());
    if (!valid || name.empty())
      throw Failed(
          FailureKind::invalid_request,
          "\"" + name + "\" is not a valid version name (a git tag name)");
  }
  auto id = commit_all(message.empty() ? name : message);
  if (id.empty())
    throw Failed(FailureKind::invalid_request,
                 "the project is not versioned yet");
  std::lock_guard<std::mutex> l(mu_);
  Repo r;
  check(open(r, root_) ? 0 : -1, "open");
  git_oid oid;
  git_oid_fromstr(&oid, id.c_str());
  Object target;
  check(git_object_lookup(GitOut(target), r.get(), &oid, GIT_OBJECT_COMMIT),
        "tag target");
  Sig sig;
  signature(sig, r.get());
  git_oid t;
  int rc = git_tag_create(&t, r.get(), name.c_str(), target.get(), sig.get(),
                          (message.empty() ? name : message).c_str(), 0);
  if (rc == GIT_EEXISTS)
    throw Failed(FailureKind::operation_conflict,
                 "a version named " + name + " exists already");
  check(rc, "tag");
  return id;
}

VersionGraphData Versions::graph(size_t limit, bool include_comments) {
  std::lock_guard<std::mutex> l(mu_);
  VersionGraphData g;
  Repo r;
  if (!open(r, root_)) return g;
  g.enabled = true;
  auto head = head_oid(r.get());
  if (head) g.head = hex(&*head);
  if (git_repository_head_detached(r.get()) != 1) {
    Ref h;
    if (git_repository_head(GitOut(h), r.get()) == 0)
      g.branch = git_reference_shorthand(h.get());
  }
  g.dirty = project_dirty(r.get(), root_, head);
  if (!head) return g;
  // Branch and tag names by the commit they point at.
  std::map<std::string, std::vector<std::string>> branches;
  std::map<std::string, std::vector<std::string>> tags;
  {
    RefIter it;
    check(git_reference_iterator_new(GitOut(it), r.get()), "refs");
    Ref ref;
    while (git_reference_next(GitOut(ref), it.get()) == 0) {
      std::string name = git_reference_name(ref.get());
      Object peeled;
      if (git_reference_peel(GitOut(peeled), ref.get(), GIT_OBJECT_COMMIT) ==
          0) {
        auto id = hex(git_object_id(peeled.get()));
        if (name.starts_with("refs/heads/"))
          branches[id].push_back(name.substr(11));
        else if (name.starts_with("refs/tags/"))
          tags[id].push_back(name.substr(10));
      }
    }
  }
  Walk w;
  check(git_revwalk_new(GitOut(w), r.get()), "walk");
  git_revwalk_sorting(w.get(), GIT_SORT_TOPOLOGICAL | GIT_SORT_TIME);
  git_revwalk_push_glob(w.get(), "refs/heads/*");
  git_revwalk_push_head(w.get());
  git_oid oid;
  while (g.commits.size() < limit && git_revwalk_next(&oid, w.get()) == 0) {
    Commit c;
    if (git_commit_lookup(GitOut(c), r.get(), &oid) != 0) continue;
    VersionCommit vc;
    vc.id = hex(&oid);
    for (unsigned i = 0; i < git_commit_parentcount(c.get()); ++i)
      vc.parents.push_back(hex(git_commit_parent_id(c.get(), i)));
    if (const char* s = git_commit_summary(c.get())) vc.summary = s;
    if (const char* m = git_commit_message(c.get())) vc.message = m;
    if (const auto* a = git_commit_author(c.get()))
      vc.author = a->name ? a->name : "";
    vc.time_ms = static_cast<int64_t>(git_commit_time(c.get())) * 1000;
    vc.branches = branches[vc.id];
    vc.tags = tags[vc.id];
    if (const auto note = read_note(r.get(), kNotesRef, oid))
      vc.runs = decode_runs(*note);
    // What changed from the first parent, by Card.
    Tree mine;
    Tree theirs;
    check(git_commit_tree(GitOut(mine), c.get()), "tree");
    parent_tree(c.get(), theirs);
    if (include_comments)
      vc.comments = compare_comments(r.get(), theirs.get(), mine.get());
    Diff d;
    if (git_diff_tree_to_tree(GitOut(d), r.get(), theirs.get(), mine.get(),
                              nullptr) == 0) {
      std::set<std::string> cards;
      for (size_t i = 0; i < git_diff_num_deltas(d.get()); ++i) {
        const auto* delta = git_diff_get_delta(d.get(), i);
        for (const char* p : {delta->old_file.path, delta->new_file.path})
          if (p)
            if (auto k = card_of(p)) {
              cards.insert(*k);
            }
      }
      vc.changed.assign(cards.begin(), cards.end());
    }
    g.commits.push_back(std::move(vc));
  }
  return g;
}

VersionCanvasData Versions::canvas(const std::string& commit) {
  std::lock_guard<std::mutex> l(mu_);
  VersionCanvasData out;
  Repo r;
  git_oid oid;
  if (!open(r, root_) || !resolve_commit(r.get(), commit, oid))
    throw Failed(FailureKind::not_found, "no version " + commit);
  Commit c;
  Tree tree;
  const int found = git_commit_lookup(GitOut(c), r.get(), &oid);
  if (found != 0 || git_commit_tree(GitOut(tree), c.get()) != 0)
    throw Failed(FailureKind::not_found, "no version " + commit);
  out.layout = file_at(r.get(), tree.get(), "layout.bin").value_or("");
  auto text = file_at(r.get(), tree.get(), "tsugumi.json");
  if (!text) return out;
  std::string buffer;
  try {
    buffer = document_text::parse(document_text::Schema::Project,
                                  "tsugumi.json", *text);
  } catch (const DocumentError&) {
    return out;
  }
  const auto& graph = *document_text::root<D::Project>(buffer).canvas();
  std::map<std::string, size_t> index;
  for (const auto* card : *graph.cards()) {
    const auto id = card->id()->str();
    index[id] = out.cards.size();
    out.cards.push_back({id});
    read_definition(r.get(), tree.get(), out.cards.back());
  }
  for (const auto* w : *graph.connections()) {
    const auto a = w->from()->card()->str(), b = w->to()->card()->str();
    if (index.count(a) && index.count(b)) out.wires.emplace_back(a, b);
  }
  return out;
}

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
          document_text::canonical(document_text::Schema::Card, path, *old_text) !=
              document_text::canonical(document_text::Schema::Card, path, *new_text))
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
    auto patch_text = text::replace_invalid_utf8(
        std::string(buf.value.ptr, buf.value.size));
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
