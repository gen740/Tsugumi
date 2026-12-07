// A project's Git versions: runs commit saved inputs when they change and
// append neutral JSON facts to refs/notes/tsugumi. Mechanical change facts
// live in refs/notes/tsugumi-record. The host presents them in either language
// and owns model summaries. Named versions remain annotated tags; .tsugumi/
// is never committed.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tsugumi/document/comments.hh"
#include "tsugumi/protocol/tsugumi_generated.h"

struct git_repository;

namespace tsugumi {

struct Document;

struct VersionRunNote {
  std::string run_id;
  Tsugumi::Data::RunState state = Tsugumi::Data::RunState::unspecified;
  std::string ended;  // ISO 8601 (UTC)
  double seconds = 0;
  // Neutral FlatBuffers facts about what ran (RPC.VersionRunFacts).
  // Empty for a run a demo's history file lists.
  std::string facts;
};

struct VersionCommit {
  std::string id;
  std::vector<std::string> parents;
  std::string summary;
  std::string message;
  std::string author;
  int64_t time_ms = 0;
  std::vector<std::string> branches;
  std::vector<std::string> tags;
  std::vector<VersionRunNote> runs;
  // Card keys ("a", "outer/b") whose files changed from the first parent;
  // "" for the project's own documents (tsugumi.json, layout.bin, notes/).
  std::vector<std::string> changed;
  std::vector<comments::Change> comments;
};

// A version's own Cards and how they connect, for a minimap.
struct VersionCanvasData {
  struct Card {
    std::string id;
    // unspecified: the definition cannot be read in this version.
    Tsugumi::Document::CardType kind = Tsugumi::Document::CardType::unspecified;
    uint32_t fan = 0;  // a Merge's inputs
  };
  std::vector<Card> cards;
  std::vector<std::pair<std::string, std::string>> wires;  // from, to
  std::string layout;  // layout.bin; empty when there is none
};

struct VersionNoteData {
  std::string commit;
  std::string facts;
};

struct VersionDiffData {
  std::string text;
  bool truncated = false;
};

struct VersionGraphData {
  std::string head;
  std::string branch;                  // empty on a detached HEAD
  bool dirty = false;                  // saved changes not committed yet
  std::vector<VersionCommit> commits;  // newest first, parents after children
};

class Versions {
 public:
  explicit Versions(std::filesystem::path root);
  ~Versions();

  // Opening a project: a folder that is not a repository becomes one with a
  // first commit of its definitions and trackedPaths opt-ins, always
  // excluding .tsugumi/. A demo's history file (.tsugumi-history) becomes its
  // commits, branches, tags and notes instead, ending in what is on disk. A
  // repository already at the folder is used as it is. When making the
  // repository fails, the folder is left as it was (history file included).
  auto init() -> void;
  // Commits saved definitions and trackedPaths opt-ins when they differ from
  // HEAD (on a detached HEAD a branch is made first, so nothing is left
  // unreachable). Returns HEAD.
  // A run supplies the accepted document to verify the bytes before staging.
  auto commit_all(const std::string& message,
                  const Document* accepted = nullptr) -> std::string;
  auto note_run(const std::string& commit, const VersionRunNote& run) -> bool;
  // commit_all(message), then an annotated tag `name` on it.
  auto mark(const std::string& name, const std::string& message) -> std::string;
  // The folder becomes `commit` (what is saved now is committed first). On a
  // branch's tip HEAD follows that branch, else it is detached and the next
  // commit starts a branch.
  static auto checkout_scratch_name(std::string_view name) -> bool;
  static auto checkout_pending(const std::filesystem::path& root) -> bool;
  static auto recover_checkout(
      const std::filesystem::path& root,
      const std::function<bool(const std::string&)>& committed) -> void;
  auto checkout(
      const std::string& commit, const std::string& op_id,
      const std::function<void(const std::filesystem::path&)>& validate,
      const std::function<void()>& commit_document, std::string_view fault,
      const std::vector<std::string>& protected_paths = {})
      -> void;
  auto graph(size_t limit, bool include_comments = false) -> VersionGraphData;
  // Writes the files of `commit` into the empty directory `dest`.
  auto export_commit(const std::string& commit,
                     const std::filesystem::path& dest) -> void;
  struct Source {
    bool directory = false;
    std::vector<std::string> paths;
    std::string hash;
    std::string bytes;
    uint64_t size = 0;
  };
  auto source(const std::string& commit, const std::string& path,
              uint64_t offset, uint64_t limit) -> Source;
  // Raw layout and definition data of `commit`, without presentation logic.
  auto canvas(const std::string& commit) -> VersionCanvasData;
  // Neutral factual changes, cached in refs/notes/tsugumi-record.
  auto note(const std::string& commit) -> VersionNoteData;

  auto diff(const std::string& commit, const std::string& from = "")
      -> VersionDiffData;
  auto comment_changes(const std::string& commit)
      -> std::vector<comments::Change>;

  static auto iso_utc(int64_t ms) -> std::string;
  // "definitions/a/x" -> "a", "externals/p/definitions/b/y" -> "p/b",
  // "tsugumi.json" -> "", anything else -> nullopt.
  static auto card_of(const std::string& path) -> std::optional<std::string>;

 private:
  auto make_versions(git_repository* repo) -> void;

  std::filesystem::path root_;
  mutable std::mutex mu_;
};

}  // namespace tsugumi
