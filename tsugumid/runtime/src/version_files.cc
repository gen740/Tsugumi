#include "version_files.hh"

#include <algorithm>
#include <map>

#include "model.hh"
#include "tsugumi/document/text.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"
#include "version_git.hh"

namespace tsugumi::version_git {
namespace stdfs = std::filesystem;

VersionFiles::VersionFiles(const stdfs::path& root, const Document* accepted) {
  std::string buffer;
  if (accepted) {
    buffer = accepted->project_buffer;
  } else if (auto text = fs::read_file(root / "tsugumi.json")) {
    try {
      buffer = document_text::parse(document_text::Schema::Project,
                                    "tsugumi.json", *text);
    } catch (const DocumentError& error) {
      throw Failed(FailureKind::invalid_document, error.what());
    }
  }
  if (buffer.empty()) return;
  if (const auto* paths =
          document_text::root<Tsugumi::Document::Project>(buffer)
              .trackedPaths())
    for (const auto* path : *paths) extra.push_back(path->str());
}

auto VersionFiles::includes(const std::string& path) const -> bool {
  if (!Document::valid_version_path(path)) return false;
  if (Document::is_document_file(path) || Document::is_source_area(path) ||
      Document::is_lock_file(path))
    return true;
  return std::any_of(extra.begin(), extra.end(), [&](const auto& p) {
    return Document::valid_version_path(p) &&
           (path == p || path.starts_with(p + "/"));
  });
}

auto VersionFiles::descends(const std::string& path) const -> bool {
  if (!Document::valid_version_path(path)) return false;
  if (path == "definitions" || path == "skills" || path == "externals" ||
      path == "templates" || path == "sounds" || path == "notes" ||
      Document::is_document_file(path + "/_card.json") || includes(path))
    return true;
  return std::any_of(extra.begin(), extra.end(), [&](const auto& p) {
    return Document::valid_version_path(p) && p.starts_with(path + "/");
  });
}

namespace {

template <class Visitor>
auto visit_version_files(const stdfs::path& root, const VersionFiles& files,
                         Visitor visit) -> bool {
  for (auto it = stdfs::recursive_directory_iterator(root);
       it != stdfs::recursive_directory_iterator(); ++it) {
    const auto path = it->path().lexically_relative(root).generic_string();
    const auto status = it->symlink_status();
    if (stdfs::is_symlink(status)) continue;
    if (stdfs::is_directory(status)) {
      if (!files.descends(path)) it.disable_recursion_pending();
    } else if (stdfs::is_regular_file(status) && files.includes(path)) {
      const auto mode = (status.permissions() & stdfs::perms::owner_exec) !=
                                stdfs::perms::none
                            ? GIT_FILEMODE_BLOB_EXECUTABLE
                            : GIT_FILEMODE_BLOB;
      if (!visit(path, mode)) return false;
    }
  }
  return true;
}

}  // namespace

auto project_dirty(git_repository* repo, const stdfs::path& root,
                   const std::optional<git_oid>& head) -> bool {
  Index committed;
  check(git_index_new(GitOut(committed)), "create in-memory index");
  if (head) {
    Commit commit;
    Tree tree;
    check(git_commit_lookup(GitOut(commit), repo, &*head), "head");
    check(git_commit_tree(GitOut(tree), commit.get()), "head tree");
    check(git_index_read_tree(committed.get(), tree.get()), "read head tree");
  }

  size_t matched = 0;
  const bool unchanged = visit_version_files(
      root, VersionFiles(root, nullptr),
      [&](const std::string& path, git_filemode_t mode) {
        const auto* entry =
            git_index_get_bypath(committed.get(), path.c_str(), 0);
        if (!entry || entry->mode != mode) return false;
        const auto bytes = fs::read_beneath(root, path);
        git_oid oid;
        check(git_odb_hash(&oid, bytes.data(), bytes.size(), GIT_OBJECT_BLOB),
              "hash " + path);
        if (!git_oid_equal(&entry->id, &oid)) return false;
        ++matched;
        return true;
      });
  return !unchanged || matched != git_index_entrycount(committed.get());
}

auto stage_project(git_repository* r, const stdfs::path& root, bool write_index,
                   const Document* accepted) -> git_oid {
  const VersionFiles files(root, accepted);
  std::map<std::string, std::string> expected;
  if (accepted) {
    expected = accepted->disk_hashes;
    for (const auto& [path, source] : accepted->sources)
      if (source.document || files.includes(path))
        expected.emplace(path, source.hash);
  }
  const auto changed = [](const std::string& path) {
    throw Failed(FailureKind::external_change,
                 path + " changed outside Tsugumi; Reload before running",
                 {{"path", path}});
  };
  Index idx;
  check(git_repository_index(GitOut(idx), r), "index");
  check(git_index_clear(idx.get()), "clear index");
  visit_version_files(
      root, files, [&](const std::string& path, git_filemode_t mode) {
        const auto bytes = fs::read_beneath(root, path);
        if (accepted &&
            (Document::is_document_file(path) ||
             Document::is_source_area(path) || Document::is_lock_file(path))) {
          auto hash = expected.find(path);
          if (hash == expected.end() ||
              hash->second != crypto::sha256_hex(bytes))
            changed(path);
          expected.erase(hash);
        }
        git_index_entry entry{};
        entry.path = path.c_str();
        entry.mode = mode;
        check(git_blob_create_from_buffer(&entry.id, r, bytes.data(),
                                          bytes.size()),
              "blob " + path);
        check(git_index_add(idx.get(), &entry), "add " + path);
        return true;
      });
  if (!expected.empty()) changed(expected.begin()->first);
  if (write_index) check(git_index_write(idx.get()), "write index");
  git_oid tree;
  check(git_index_write_tree(&tree, idx.get()), "write tree");
  return tree;
}

}  // namespace tsugumi::version_git
