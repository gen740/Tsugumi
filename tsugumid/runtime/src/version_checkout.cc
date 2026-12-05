// Checkout: replacing the project's files with a version's, behind a durable
// journal (.tsugumi/checkout.bin) that startup recovery rolls back.
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <functional>
#include <optional>
#include <ranges>
#include <set>
#include <stdexcept>
#include <system_error>

#include "model.hh"
#include "tsugumi/protocol/version_state_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/log.hh"
#include "version_files.hh"
#include "version_git.hh"
#include "version_record.hh"
#include "versions.hh"

namespace tsugumi {
namespace stdfs = std::filesystem;

using version_git::check;
using version_git::Commit;
using version_git::commit_tree;
using version_git::GitOut;
using version_git::head_oid;
using version_git::hex;
using version_git::Index;
using version_git::init_once;
using version_git::new_branch_name;
using version_git::Object;
using version_git::open;
using version_git::Ref;
using version_git::RefIter;
using version_git::Repo;
using version_git::resolve_commit;
using version_git::stage_project;
using version_git::Tree;

namespace {

constexpr const char* kCheckoutJournal = "checkout.bin";

auto entry_exists(const stdfs::path& path) -> bool {
  return stdfs::exists(stdfs::symlink_status(path));
}

auto durable_rename(const stdfs::path& from, const stdfs::path& to) -> void {
  stdfs::rename(from, to);
  fs::fsync_dir(from.parent_path());
  fs::fsync_dir(to.parent_path());
}

auto sync_checkout_tree(const stdfs::path& path) -> void {
  const auto status = stdfs::symlink_status(path);
  if (stdfs::is_directory(status)) {
    for (const auto& entry : stdfs::directory_iterator(path))
      sync_checkout_tree(entry.path());
    fs::fsync_dir(path);
  } else if (stdfs::is_regular_file(status)) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
      throw std::system_error(errno, std::generic_category(),
                              "open checkout file " + path.string());
    int result;
    do {
      result = ::fsync(fd);
    } while (result != 0 && errno == EINTR);
    const int error = errno;
    ::close(fd);
    if (result != 0)
      throw std::system_error(error, std::generic_category(),
                              "sync checkout file " + path.string());
  }
}

auto sync_checkout_ref(git_repository* repo, const std::string& ref) -> void {
  stdfs::path common = git_repository_commondir(repo);
  if (!common.has_filename()) common = common.parent_path();
  for (auto dir = (common / ref).parent_path(); dir != common;
       dir = dir.parent_path()) {
    if (stdfs::is_directory(dir)) fs::fsync_dir(dir);
  }
  fs::fsync_dir(common);
}

auto clean_checkout_previews(const stdfs::path& parent) -> void {
  if (!stdfs::is_directory(stdfs::symlink_status(parent))) return;
  for (const auto& entry : stdfs::directory_iterator(parent)) {
    const auto& path = entry.path();
    if (!Versions::checkout_scratch_name(path.filename().string()) ||
        !stdfs::is_directory(entry.symlink_status()))
      continue;
    const auto original = path / "original";
    std::error_code error;
    const auto status = stdfs::symlink_status(original, error);
    // An absent journal may follow a failed fsync when retiring it. Retain
    // any originals in that case for recovery or inspection.
    if (error && error != std::errc::no_such_file_or_directory) continue;
    if (stdfs::exists(status) &&
        (!stdfs::is_directory(status) || !stdfs::is_empty(original, error)))
      continue;
    if (!error || error == std::errc::no_such_file_or_directory)
      stdfs::remove_all(path, error);
    if (error) log::warn("remove checkout preview: " + error.message());
  }
}

auto restore_checkout(
    const stdfs::path& root, git_repository* repo, const stdfs::path& journal,
    const std::function<bool(const std::string&)>& committed = {})
    -> stdfs::path {
  const auto data = flat::decode<Tsugumi::Version::CheckoutJournal>(
      fs::read_file_or_throw(journal));
  if (!data) throw std::runtime_error("invalid checkout journal");
  const auto name = data->scratch;
  if (!Versions::checkout_scratch_name(name))
    throw std::runtime_error("invalid checkout journal directory");
  const auto scratch = journal.parent_path() / name;
  const auto op_id = data->op_id;
  if (!crypto::is_operation_id(op_id))
    throw std::runtime_error("invalid checkout operation id");
  if (committed && committed(op_id)) {
    fs::remove_file_durable(journal);
    return scratch;
  }
  const auto backup = scratch / "original";
  const auto preview = scratch / "target";
  for (const auto& dir : {scratch, backup, preview})
    if (!stdfs::is_directory(stdfs::symlink_status(dir)))
      throw std::runtime_error("missing checkout recovery directory");
  std::optional<std::string> index_before;
  if (data->had_index) {
    if (!stdfs::is_regular_file(stdfs::symlink_status(scratch / "index")))
      throw std::runtime_error("missing checkout index backup");
    index_before = fs::read_file_or_throw(scratch / "index");
  } else if (entry_exists(scratch / "index")) {
    throw std::runtime_error("invalid checkout index backup");
  }
  for (const auto& move : data->moves | std::views::reverse) {
    const auto& path = move->path;
    if (stdfs::path(path).has_parent_path() ||
        !Document::valid_version_path(path) || path.find(char{0}) != path.npos)
      throw std::runtime_error("invalid checkout journal path");
    const auto original = backup / path;
    const auto target = preview / path;
    const auto working = root / path;
    // A crash can leave any prefix of the moves on disk. The original and
    // preview entries make rollback repeatable if recovery stops.
    if (entry_exists(original)) {
      if (!entry_exists(target) && entry_exists(working))
        durable_rename(working, target);
      durable_rename(original, working);
    } else if (!move->original && move->target && !entry_exists(target) &&
               entry_exists(working)) {
      durable_rename(working, target);
    }
  }

  const auto branch = data->branch;
  if (!branch.empty()) {
    int valid = 0;
    check(git_reference_name_is_valid(&valid, branch.c_str()), "branch name");
    if (!valid || !branch.starts_with("refs/heads/") ||
        branch.find(char{0}) != branch.npos)
      throw std::runtime_error("invalid checkout journal branch");
    git_oid published;
    check(git_oid_fromstr(&published, data->saved.c_str()),
          "checkout saved version");
    Ref current;
    const int found =
        git_reference_lookup(GitOut(current), repo, branch.c_str());
    if (found != GIT_ENOTFOUND) check(found, "read checkout branch");
    if (current && git_reference_target(current.get()) &&
        git_oid_equal(git_reference_target(current.get()), &published)) {
      const auto previous = data->branch_before;
      if (previous.empty()) {
        check(git_reference_delete(current.get()), "remove checkout branch");
      } else {
        git_oid old;
        check(git_oid_fromstr(&old, previous.c_str()), "original branch");
        Ref restored;
        check(git_reference_set_target(GitOut(restored), current.get(), &old,
                                       "recover interrupted checkout"),
              "restore checkout branch");
      }
      sync_checkout_ref(repo, branch);
    }
  }
  Index index;
  check(git_repository_index(GitOut(index), repo), "checkout recovery index");
  const auto restore_file = [&](const stdfs::path& path,
                                const std::optional<std::string>& before) {
    if (fs::read_file(path) == before) return;
    if (before)
      fs::write_atomic(path, *before);
    else
      fs::remove_file_durable(path);
  };
  restore_file(git_index_path(index.get()), index_before);
  restore_file(stdfs::path(git_repository_path(repo)) / "HEAD",
               fs::read_file_or_throw(scratch / "HEAD"));
  fs::remove_file_durable(journal);
  return scratch;
}

}  // namespace

auto Versions::checkout_scratch_name(std::string_view name) -> bool {
  return name.size() == sizeof("checkout-XXXXXX") - 1 &&
         name.starts_with("checkout-") &&
         name.find_first_not_of(
             "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
             "-") == name.npos;
}

auto Versions::checkout_pending(const stdfs::path& root) -> bool {
  const auto state = root / ".tsugumi";
  return stdfs::is_directory(stdfs::symlink_status(state)) &&
         entry_exists(state / kCheckoutJournal);
}

auto Versions::recover_checkout(
    const stdfs::path& root,
    const std::function<bool(const std::string&)>& committed) -> void {
  const auto journal = root / ".tsugumi" / kCheckoutJournal;
  if (!checkout_pending(root)) {
    clean_checkout_previews(journal.parent_path());
    return;
  }
  if (!stdfs::is_regular_file(stdfs::symlink_status(journal)))
    throw std::runtime_error("invalid checkout journal");
  init_once();
  Repo repo;
  open(repo, root);
  const auto scratch = restore_checkout(root, repo.get(), journal, committed);
  std::error_code error;
  stdfs::remove_all(scratch, error);
  if (error) log::warn("remove checkout directory: " + error.message());
}

auto Versions::export_commit(const std::string& commit,
                             const stdfs::path& dest) -> void {
  std::lock_guard<std::mutex> l(mu_);
  Repo r;
  git_oid oid;
  open(r, root_);
  if (!resolve_commit(r.get(), commit, oid))
    throw Failed(FailureKind::not_found, "no version " + commit);
  Object treeish;
  check(git_object_lookup(GitOut(treeish), r.get(), &oid, GIT_OBJECT_COMMIT),
        "export object");
  git_checkout_options opts{};
  check(git_checkout_options_init(&opts, GIT_CHECKOUT_OPTIONS_VERSION),
        "checkout options");
  opts.checkout_strategy = GIT_CHECKOUT_FORCE | GIT_CHECKOUT_DONT_UPDATE_INDEX |
                           GIT_CHECKOUT_NO_REFRESH;
  opts.target_directory = dest.c_str();
  check(git_checkout_tree(r.get(), treeish.get(), &opts), "export version");
}

auto Versions::checkout(const std::string& commit, const std::string& op_id,
                        const std::function<void(const stdfs::path&)>& validate,
                        const std::function<void()>& commit_document,
                        std::string_view fault,
                        const std::vector<std::string>& protected_paths) -> void {
  std::lock_guard<std::mutex> l(mu_);
  Repo r;
  open(r, root_);
  git_oid oid;
  if (!resolve_commit(r.get(), commit, oid))
    throw Failed(FailureKind::invalid_request, "not a commit id: " + commit);
  Commit target;
  check(git_commit_lookup(GitOut(target), r.get(), &oid), "checkout target");
  Tree target_tree;
  check(git_commit_tree(GitOut(target_tree), target.get()), "checkout tree");

  // Stage the working project in memory, preserving the user's original index.
  Index index;
  check(git_repository_index(GitOut(index), r.get()), "checkout index");
  const stdfs::path index_path = git_index_path(index.get());
  const auto index_before =
      entry_exists(index_path)
          ? std::optional(fs::read_file_or_throw(index_path))
          : std::nullopt;
  const stdfs::path head_path =
      stdfs::path(git_repository_path(r.get())) / "HEAD";
  const auto head_before = fs::read_file_or_throw(head_path);
  const auto baseline_oid = stage_project(r.get(), root_, false);
  Tree baseline;
  check(git_tree_lookup(GitOut(baseline), r.get(), &baseline_oid),
        "checkout baseline");

  // The baseline includes the current uncommitted versioned files. Check
  // before exporting a target or changing the index, worktree or branch.
  if (!protected_paths.empty()) {
    version_git::Diff changes;
    check(git_diff_tree_to_tree(GitOut(changes), r.get(), baseline.get(),
                                target_tree.get(), nullptr), "checkout paths");
    for (size_t i = 0; i < git_diff_num_deltas(changes.get()); ++i) {
      const auto* delta = git_diff_get_delta(changes.get(), i);
      const auto overlaps = [&](std::string_view changed) {
        return std::ranges::any_of(protected_paths, [&](const auto& path) {
          return changed == path || changed.starts_with(path + "/") ||
                 (path.starts_with(changed) && path.size() > changed.size() &&
                  path[changed.size()] == '/');
        });
      };
      if (overlaps(delta->old_file.path) || overlaps(delta->new_file.path))
        throw Failed(FailureKind::permission_denied,
                     "This version would change a protected project path");
    }
  }

  // Untracked and ignored paths survive an ordinary checkout. Give Git the
  // same input here and install this exact tree after validation.
  std::set<std::string> roots{"tsugumi.json", "tsugumi.lock", "layout.bin",
                              "notes",        "definitions",  "externals",
                              "skills",       "templates",    "sounds"};
  for (auto* tree : {baseline.get(), target_tree.get()})
    for (size_t i = 0; i < git_tree_entrycount(tree); ++i) {
      const std::string name =
          git_tree_entry_name(git_tree_entry_byindex(tree, i));
      if (!Document::valid_version_path(name))
        throw Failed(FailureKind::invalid_path,
                     "invalid checkout path: " + name);
      roots.insert(name);
    }
  auto scratch_path = (root_ / ".tsugumi" / "checkout-XXXXXX").string();
  if (!::mkdtemp(scratch_path.data()))
    throw Failed(FailureKind::persistence_failed,
                 "could not create a checkout directory");
  struct CheckoutScratch {
    stdfs::path path;
    bool keep = false;
    ~CheckoutScratch() {
      if (keep) return;
      std::error_code error;
      stdfs::remove_all(path, error);
      if (error) log::error("remove checkout directory: " + error.message());
    }
  } scratch{scratch_path};
  const auto preview = scratch.path / "target";
  const auto backup = scratch.path / "original";
  stdfs::create_directory(preview);
  stdfs::create_directory(backup);
  for (const auto& name : roots) {
    const auto from = root_ / name;
    if (stdfs::exists(stdfs::symlink_status(from)))
      stdfs::copy(
          from, preview / name,
          stdfs::copy_options::recursive | stdfs::copy_options::copy_symlinks);
  }
  git_checkout_options opts{};
  check(git_checkout_options_init(&opts, GIT_CHECKOUT_OPTIONS_VERSION),
        "checkout options");
  opts.checkout_strategy = GIT_CHECKOUT_FORCE | GIT_CHECKOUT_DONT_UPDATE_INDEX |
                           GIT_CHECKOUT_NO_REFRESH;
  opts.baseline = baseline.get();
  opts.target_directory = preview.c_str();
  Object treeish;
  check(git_object_lookup(GitOut(treeish), r.get(), &oid, GIT_OBJECT_COMMIT),
        "checkout object");
  check(git_checkout_tree(r.get(), treeish.get(), &opts), "prepare checkout");
  validate(preview);
  sync_checkout_tree(preview);

  // Build the outgoing version without changing the branch or HEAD. Advance
  // that branch only after the worktree, index and new HEAD are installed.
  const auto before = head_oid(r.get());
  Ref head;
  check(git_reference_lookup(GitOut(head), r.get(), "HEAD"), "checkout HEAD");
  std::string source_branch;
  std::optional<git_oid> saved;
  Commit current;
  if (before)
    check(git_commit_lookup(GitOut(current), r.get(), &*before),
          "checkout current version");
  if (!before ||
      !git_oid_equal(git_commit_tree_id(current.get()), &baseline_oid)) {
    if (const auto* name = git_reference_symbolic_target(head.get()))
      source_branch = name;
    else
      source_branch = "refs/heads/" + new_branch_name(r.get(), hex(&*before));
    const auto id = commit_tree(
        r.get(), baseline_oid,
        before ? std::vector<git_oid>{*before} : std::vector<git_oid>{},
        version_record::commit(version_record::Kind::checkout), nullptr);
    git_oid saved_oid;
    check(git_oid_fromstr(&saved_oid, id.c_str()), "checkout saved version");
    saved = saved_oid;
    fs::fsync_dir(stdfs::path(git_repository_commondir(r.get())) / "objects");
  }

  // A branch at the target stays attached, unless it is about to advance.
  RefIter it;
  check(git_reference_iterator_glob_new(GitOut(it), r.get(), "refs/heads/*"),
        "branches");
  std::string branch;
  for (;;) {
    Ref ref;
    const int status = git_reference_next(GitOut(ref), it.get());
    if (status == GIT_ITEROVER) break;
    check(status, "iterate checkout branches");
    const auto* target_id = git_reference_target(ref.get());
    const std::string name = git_reference_name(ref.get());
    if (target_id && name != source_branch && git_oid_equal(target_id, &oid)) {
      branch = name;
      break;
    }
  }

  Tsugumi::Version::CheckoutJournalT intent;
  intent.had_index = index_before.has_value();
  intent.op_id = op_id;
  intent.scratch = scratch.path.filename().string();
  intent.from = before ? hex(&*before) : "";
  intent.to = hex(&oid);
  intent.branch = source_branch;
  if (before && git_reference_symbolic_target(head.get()) && saved)
    intent.branch_before = hex(&*before);
  if (saved) intent.saved = hex(&*saved);
  for (const auto& name : roots) {
    auto move = std::make_unique<Tsugumi::Version::CheckoutMoveT>();
    move->path = name;
    move->original = entry_exists(root_ / name);
    move->target = entry_exists(preview / name);
    intent.moves.push_back(std::move(move));
  }
  const auto journal = root_ / ".tsugumi" / kCheckoutJournal;
  if (entry_exists(journal))
    throw Failed(FailureKind::persistence_failed,
                 "reopen the project to recover its interrupted checkout");
  if (index_before) fs::write_atomic(scratch.path / "index", *index_before);
  fs::write_atomic(scratch.path / "HEAD", head_before);
  fs::fsync_dir(backup);
  size_t step = 0;
  const auto checkpoint = [&] {
    ++step;
    if (fault.starts_with("checkout:") &&
        fault.substr(sizeof("checkout:") - 1) == std::to_string(step))
      ::_exit(97);
  };
  try {
    fs::write_atomic(
        journal, flat::encode<Tsugumi::Version::CheckoutJournal>(intent), 0600);
    for (const auto& move : intent.moves) {
      if (move->original) {
        durable_rename(root_ / move->path, backup / move->path);
        checkpoint();
      }
      if (move->target) {
        durable_rename(preview / move->path, root_ / move->path);
        checkpoint();
      }
    }
    check(git_index_read_tree(index.get(), target_tree.get()),
          "set checkout index");
    check(git_index_write(index.get()), "write checkout index");
    checkpoint();
    check(branch.empty() ? git_repository_set_head_detached(r.get(), &oid)
                         : git_repository_set_head(r.get(), branch.c_str()),
          "set checkout HEAD");
    fs::fsync_dir(index_path.parent_path());
    if (head_path.parent_path() != index_path.parent_path())
      fs::fsync_dir(head_path.parent_path());
    checkpoint();
    if (saved) {
      Ref ref;
      const auto* expected = git_reference_symbolic_target(head.get()) && before
                                 ? &*before
                                 : nullptr;
      check(git_reference_create_matching(
                GitOut(ref), r.get(), source_branch.c_str(), &*saved,
                expected != nullptr, expected, "save project before checkout"),
            "save checkout branch");
      sync_checkout_ref(r.get(), source_branch);
      checkpoint();
    }
  } catch (const std::exception& error) {
    try {
      if (entry_exists(journal)) {
        restore_checkout(root_, r.get(), journal);
        scratch.keep = false;
      }
    } catch (const std::exception& failure) {
      scratch.keep = true;
      throw Failed(FailureKind::persistence_failed,
                   std::string(error.what()) +
                       "; checkout rollback failed: " + failure.what());
    }
    throw Failed(FailureKind::persistence_failed, error.what());
  }
  // The document transaction can already be durable when its caller sees an
  // error. Leave both versions available for receipt-based startup recovery.
  scratch.keep = true;
  if (fault == "checkout_before_document") ::_exit(97);
  commit_document();
  if (fault == "checkout_after_document") ::_exit(97);
  fs::remove_file_durable(journal);
  scratch.keep = false;
}

}  // namespace tsugumi
