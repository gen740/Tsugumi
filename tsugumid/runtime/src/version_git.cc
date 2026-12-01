#include "version_git.hh"

#include "model.hh"

namespace tsugumi::version_git {
namespace stdfs = std::filesystem;

namespace {

auto comment_files(git_repository* repo, git_tree* tree) -> comments::Files {
  comments::Files files;
  if (!tree) return files;
  struct WalkData {
    git_repository* repo;
    comments::Files& files;
  } data{repo, files};
  check(git_tree_walk(
            tree, GIT_TREEWALK_PRE,
            [](const char* prefix, const git_tree_entry* entry, void* payload) {
              auto& walk = *static_cast<WalkData*>(payload);
              if (git_tree_entry_type(entry) != GIT_OBJECT_BLOB) return 0;
              const std::string path =
                  std::string(prefix) + git_tree_entry_name(entry);
              if (!comments::is_comments(path) &&
                  !(path.ends_with("/_card.json") && comments::card_of(path)))
                return 0;
              Blob blob;
              const auto status = git_blob_lookup(GitOut(blob), walk.repo,
                                                  git_tree_entry_id(entry));
              if (status != 0) return status;
              walk.files[path] = std::string(
                  static_cast<const char*>(git_blob_rawcontent(blob.get())),
                  git_blob_rawsize(blob.get()));
              return 0;
            },
            &data),
        "comment trees");
  return files;
}

// The user's git identity when there is one (git config), else Tsugumi's.
auto signature(Sig& s, git_repository* r, std::optional<int64_t> when) -> void {
  if (!when && git_signature_default(GitOut(s), r) == 0) return;
  if (when)
    check(
        git_signature_new(GitOut(s), "Tsugumi", "tsugumi@localhost", *when, 0),
        "signature");
  else
    check(git_signature_now(GitOut(s), "Tsugumi", "tsugumi@localhost"),
          "signature");
}

}  // namespace

auto check(int rc, const std::string& what) -> void {
  if (rc >= 0) return;
  const git_error* e = git_error_last();
  throw Failed(
      FailureKind::internal_error,
      "git: " + what + ": " +
          (e && e->message ? e->message : "error " + std::to_string(rc)));
}

auto init_once() -> void {
  static const auto initialized = [] {
    check(git_libgit2_init(), "initialize");
    check(git_libgit2_opts(GIT_OPT_ENABLE_FSYNC_GITDIR, 1),
          "enable durable repository writes");
    // The core opens only the project folder its host gave it, never a
    // repository found by searching, and libgit2 runs no hooks or programs
    // named in a repository's config: the owner check guards against
    // neither here. It does refuse the project in the shared VM, where
    // virtiofs reports an inode's owner as the uid that last looked it up
    // (the guest caches it): just after tsugumi-vmd (root) mounts the slot,
    // the project folder reads as owned by root to the project's user, and
    // a repository made by an earlier opening did not open.
    check(git_libgit2_opts(GIT_OPT_SET_OWNER_VALIDATION, 0),
          "turn off the repository owner check");
    return true;
  }();
  (void)initialized;
}

auto hex(const git_oid* id) -> std::string {
  char buf[GIT_OID_MAX_HEXSIZE + 1];
  git_oid_tostr(buf, sizeof buf, id);
  return buf;
}

auto resolve_commit(git_repository* repo, const std::string& name, git_oid& oid)
    -> bool {
  Object object;
  if (git_revparse_single(GitOut(object), repo, name.c_str()) != 0)
    return false;
  const bool commit = git_object_type(object.get()) == GIT_OBJECT_COMMIT;
  if (commit) oid = *git_object_id(object.get());
  return commit;
}

auto open(Repo& r, const stdfs::path& root) -> void {
  // The core made the folder a repository when the project opened.
  if (git_repository_open_ext(GitOut(r), root.c_str(),
                              GIT_REPOSITORY_OPEN_NO_SEARCH, nullptr) != 0) {
    const git_error* e = git_error_last();
    throw Failed(FailureKind::persistence_failed,
                 "the project folder is no longer a git repository: " +
                     std::string(e && e->message ? e->message
                                                 : "unknown error"));
  }
}

auto head_oid(git_repository* r) -> std::optional<git_oid> {
  git_oid id;
  if (git_reference_name_to_id(&id, r, "HEAD") != 0)
    return std::nullopt;  // unborn
  return id;
}

auto commit_tree(git_repository* r, const git_oid& tree_id,
                 const std::vector<git_oid>& parents,
                 const std::string& message, const char* update,
                 std::optional<int64_t> when) -> std::string {
  Tree tree;
  check(git_tree_lookup(GitOut(tree), r, &tree_id), "tree");
  std::vector<Commit> owned(parents.size());
  std::vector<const git_commit*> ps;
  for (size_t i = 0; i < parents.size(); ++i) {
    check(git_commit_lookup(GitOut(owned[i]), r, &parents[i]), "parent");
    ps.push_back(owned[i].get());
  }
  Sig sig;
  signature(sig, r, when);
  git_oid id;
  check(git_commit_create(&id, r, update, sig.get(), sig.get(), "UTF-8",
                          message.c_str(), tree.get(), ps.size(), ps.data()),
        "commit");
  return hex(&id);
}

auto new_branch_name(git_repository* r, const std::string& from)
    -> std::string {
  std::string base = "try-" + from.substr(0, 7);
  for (int n = 1;; ++n) {
    std::string name = n == 1 ? base : base + "-" + std::to_string(n);
    Ref ref;
    if (git_branch_lookup(GitOut(ref), r, name.c_str(), GIT_BRANCH_LOCAL) != 0)
      return name;
  }
}

auto create_tag(git_repository* r, const git_oid& commit,
                const std::string& name, const std::string& message,
                std::optional<int64_t> when) -> int {
  Object target;
  check(git_object_lookup(GitOut(target), r, &commit, GIT_OBJECT_COMMIT),
        "tag target");
  Sig sig;
  signature(sig, r, when);
  git_oid tag;
  return git_tag_create(&tag, r, name.c_str(), target.get(), sig.get(),
                        message.c_str(), 0);
}

auto file_at(git_repository* r, git_tree* tree, const char* path)
    -> std::optional<std::string> {
  TreeEntry e;
  if (!tree || git_tree_entry_bypath(GitOut(e), tree, path) != 0)
    return std::nullopt;
  Blob b;
  if (git_blob_lookup(GitOut(b), r, git_tree_entry_id(e.get())) != 0)
    return std::nullopt;
  return std::string(static_cast<const char*>(git_blob_rawcontent(b.get())),
                     git_blob_rawsize(b.get()));
}

auto lookup_version(git_repository* repo, const std::string& name) -> Commit {
  if (name.size() < 7 || name.size() > GIT_OID_HEXSZ ||
      name.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
    throw Failed(FailureKind::invalid_request,
                 "Use a Git version object ID or unambiguous abbreviation");
  git_oid oid;
  check(git_oid_fromstrn(&oid, name.c_str(), name.size()), "version id");
  Commit out;
  const auto status =
      git_commit_lookup_prefix(GitOut(out), repo, &oid, name.size());
  if (status == GIT_ENOTFOUND || status == GIT_EAMBIGUOUS)
    throw Failed(FailureKind::not_found, "no unambiguous version " + name);
  check(status, "version lookup");
  return out;
}

auto parent_tree(git_commit* commit, Tree& tree) -> void {
  if (git_commit_parentcount(commit) == 0) return;
  Commit parent;
  check(git_commit_parent(GitOut(parent), commit, 0), "parent");
  check(git_commit_tree(GitOut(tree), parent.get()), "parent tree");
}

auto compare_comments(git_repository* repo, git_tree* before, git_tree* after)
    -> std::vector<comments::Change> {
  return comments::changes(comments::of(comment_files(repo, before)),
                           comments::of(comment_files(repo, after)));
}

auto read_note(git_repository* repo, const char* ref, const git_oid& target)
    -> std::optional<std::string> {
  Note note;
  const auto code = git_note_read(GitOut(note), repo, ref, &target);
  if (code == GIT_ENOTFOUND) return std::nullopt;
  check(code, "read note");
  Blob blob;
  check(git_blob_lookup(GitOut(blob), repo, git_note_id(note.get())),
        "note blob");
  return std::string(static_cast<const char*>(git_blob_rawcontent(blob.get())),
                     git_blob_rawsize(blob.get()));
}

auto write_note(git_repository* repo, const char* ref, const git_oid& target,
                std::string_view bytes, std::optional<int64_t> when) -> void {
  // git_note_create takes a NUL-terminated message. Store the FlatBuffer as a
  // blob in the same notes tree so Git can still find it by commit id.
  Index index;
  check(git_index_new(GitOut(index)), "notes index");
  std::vector<git_oid> parents;
  git_oid tip;
  if (resolve_commit(repo, ref, tip)) {
    Commit parent;
    check(git_commit_lookup(GitOut(parent), repo, &tip), "notes commit");
    Tree tree;
    check(git_commit_tree(GitOut(tree), parent.get()), "notes tree");
    check(git_index_read_tree(index.get(), tree.get()), "notes index tree");
    parents.push_back(tip);
  }
  const auto path = hex(&target);
  git_index_entry entry{};
  entry.path = path.c_str();
  entry.mode = GIT_FILEMODE_BLOB;
  check(
      git_blob_create_from_buffer(&entry.id, repo, bytes.data(), bytes.size()),
      "write note blob");
  check(git_index_add(index.get(), &entry), "write note entry");
  git_oid tree_id;
  check(git_index_write_tree_to(&tree_id, index.get(), repo),
        "write notes tree");
  commit_tree(repo, tree_id, parents, "Record Tsugumi version", ref, when);
}

}  // namespace tsugumi::version_git
