// The files a version holds, and staging them into the repository's index.
#pragma once

#include <git2.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "tsugumi/document/document.hh"

namespace tsugumi::version_git {

// Use the same document/source areas as Store and ProjectFileList. Other
// files enter a version only through the project's literal opt-in paths.
struct VersionFiles {
  std::vector<std::string> extra;

  // The opt-ins of `accepted`, else of the project's tsugumi.json on disk.
  explicit VersionFiles(const std::filesystem::path& root,
                        const Document* accepted = nullptr);

  auto includes(const std::string& path) const -> bool;
  auto descends(const std::string& path) const -> bool;
};

// Whether the version files on disk differ from `head` (none: unborn).
auto project_dirty(git_repository* repo, const std::filesystem::path& root,
                   const std::optional<git_oid>& head) -> bool;

// Rebuild the index, including deletions, without touching working files or
// inheriting unrelated files someone staged with Git. Ignore rules do not
// override definitions or an explicit opt-in. Never follow symlinks.
// With `accepted`, a document, source or lock file whose bytes differ from
// the accepted document fails as an external change. Returns the tree.
auto stage_project(git_repository* r, const std::filesystem::path& root,
                   bool write_index = true, const Document* accepted = nullptr)
    -> git_oid;

}  // namespace tsugumi::version_git
