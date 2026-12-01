// Where the run history database opens, and the project's copy of it.
//
// In the shared macOS VM the project folder is a virtiofs share, where each
// SQLite commit costs several small writes through the host. There the core
// opens the database on the VM's own disk (a folder only this project's core
// reaches) and keeps a copy in the project's .tsugumi/runs.sqlite: when a run
// ends, about every 30 s while the database changes, and when the
// environment stops (History). The files the database names (logs, values,
// pictures, artifacts) stay in the project. Elsewhere the database is the
// project's own .tsugumi/runs.sqlite and there is no copy.
//
// Each copy holds a mark (history_copies) that its database holds too: a
// database that holds a copy's newest mark is that copy or newer. A copy
// whose newest mark the database does not hold came from elsewhere (another
// Mac, a native start, a restored folder), and the project's copy wins.
#pragma once

#include <filesystem>

#include "history.hh"

namespace tsugumi::history_copy {

// Before the project's stores are checked: when the database on the VM's
// disk is newer than the project's copy (the core stopped without copying),
// it becomes the project's copy, so the check and any move aside see it.
auto settle(const std::filesystem::path& state,
            const std::filesystem::path& folder) -> void;
// Where the history opens. Without `folder`, the project's
// .tsugumi/runs.sqlite. With it, <folder>/runs.sqlite: restored from the
// project's copy unless it is that copy or newer, new when the project has
// no copy.
auto place(const std::filesystem::path& state,
           const std::filesystem::path& folder) -> HistoryPlace;
// A consistent snapshot of `database` (VACUUM INTO) durably replaces
// `target`.
auto write(const std::filesystem::path& database,
           const std::filesystem::path& target) -> void;
// After the last copy when the environment stops: the next start opens the
// database as it is.
auto mark_copied(const HistoryPlace& place) -> void;

}  // namespace tsugumi::history_copy
