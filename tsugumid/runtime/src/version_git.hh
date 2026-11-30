// libgit2 for a project's version records: owned handles, commits, refs,
// notes and reads of a commit's tree.
#pragma once

#include <git2.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tsugumi/document/comments.hh"
#include "tsugumi/util/c_handle.hh"

namespace tsugumi::version_git {

// Run facts are notes in refs/notes/tsugumi; change facts are cached in
// refs/notes/tsugumi-record.
inline constexpr const char* kNotesRef = "refs/notes/tsugumi";
inline constexpr const char* kRecordRef = "refs/notes/tsugumi-record";

// libgit2 initializes handles through T** out parameters. Transfer the
// result into its owner when the C call returns.
template <class Owner>
class GitOut {
 public:
  explicit GitOut(Owner& owner) : owner_(owner) {}
  GitOut(const GitOut&) = delete;
  auto operator=(const GitOut&) -> GitOut& = delete;
  ~GitOut() { owner_.reset(value_); }
  using Pointer = typename Owner::pointer;
  operator Pointer*() { return &value_; }

 private:
  Owner& owner_;
  Pointer value_ = nullptr;
};

using Repo = CHandle<git_repository, git_repository_free>;
using Index = CHandle<git_index, git_index_free>;
using Tree = CHandle<git_tree, git_tree_free>;
using Commit = CHandle<git_commit, git_commit_free>;
using Sig = CHandle<git_signature, git_signature_free>;
using Ref = CHandle<git_reference, git_reference_free>;
using Note = CHandle<git_note, git_note_free>;
using Walk = CHandle<git_revwalk, git_revwalk_free>;
using Diff = CHandle<git_diff, git_diff_free>;
using Object = CHandle<git_object, git_object_free>;
using RefIter = CHandle<git_reference_iterator, git_reference_iterator_free>;
using Patch = CHandle<git_patch, git_patch_free>;
using TreeEntry = CHandle<git_tree_entry, git_tree_entry_free>;
using Blob = CHandle<git_blob, git_blob_free>;

// Throws Failed (internal_error) with libgit2's message when rc < 0.
auto check(int rc, const std::string& what) -> void;
// libgit2's process initialization, with durable repository writes.
auto init_once() -> void;
auto hex(const git_oid* id) -> std::string;
// Whether `name` is a revspec naming a commit; its id in `oid`.
auto resolve_commit(git_repository* repo, const std::string& name, git_oid& oid)
    -> bool;
// Opens the repository at `root` itself, never a parent's; throws Failed
// when there is none.
auto open(Repo& r, const std::filesystem::path& root) -> void;
auto head_oid(git_repository* r) -> std::optional<git_oid>;

auto commit_tree(git_repository* r, const git_oid& tree_id,
                 const std::vector<git_oid>& parents,
                 const std::string& message, const char* update,
                 std::optional<int64_t> when = std::nullopt) -> std::string;
// A branch name for a detached HEAD about to get a commit.
auto new_branch_name(git_repository* r, const std::string& from) -> std::string;
// An annotated tag `name` on `commit`; libgit2's result (GIT_EEXISTS when the
// name is taken).
auto create_tag(git_repository* r, const git_oid& commit,
                const std::string& name, const std::string& message,
                std::optional<int64_t> when = std::nullopt) -> int;

// A file of a commit's tree as text.
auto file_at(git_repository* r, git_tree* tree, const char* path)
    -> std::optional<std::string>;
// Version presentation accepts object IDs rather than revspecs.
auto lookup_version(git_repository* repo, const std::string& name, Commit& out)
    -> void;
// The first parent's tree; none for a root commit.
auto parent_tree(git_commit* commit, Tree& tree) -> void;
auto compare_comments(git_repository* repo, git_tree* before, git_tree* after)
    -> std::vector<comments::Change>;

auto read_note(git_repository* repo, const char* ref, const git_oid& target)
    -> std::optional<std::string>;
auto write_note(git_repository* repo, const char* ref, const git_oid& target,
                std::string_view bytes, std::optional<int64_t> when = {})
    -> void;

}  // namespace tsugumi::version_git
