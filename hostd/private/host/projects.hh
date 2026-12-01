#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "tsugumi/protocol/demo_index_generated.h"
#include "tsugumi/protocol/host_generated.h"
#include "tsugumi/protocol/service_common_generated.h"
#include "tsugumi/util/sqlite.hh"

namespace tsugumi::host {

// Exact bytes, with the same exclusions and bounds as project
// duplication/import.
auto ReadProjectFiles(
    const std::string& path,
    const std::function<void(const std::string&)>& authorize = {})
    -> std::map<std::string, std::string>;

// Presentation metadata only; a missing/unreadable manifest falls back to the
// folder name.
auto ProjectDisplayName(const std::filesystem::path& folder) -> std::string;

using FailureCode = Tsugumi::Service::FailureCode;
struct ProjectFailure : std::runtime_error {
  ProjectFailure(FailureCode c, std::string message)
      : std::runtime_error(std::move(message)), code(c) {}
  FailureCode code;
};

// Writes the run settings the project's tsugumi.json `rel` (the project's or
// an external project's) leaves out, at a new project's values, and returns
// their names. The caller makes sure no daemon has the project open. Throws
// ProjectFailure when the file is invalid otherwise; then nothing is written.
auto AddProjectRunSettings(const std::filesystem::path& project,
                           const std::string& rel) -> std::vector<std::string>;

// Called under the host's request mutex. The daemon is the only registry
// writer; its lifetime state-directory lock also excludes other daemons.
class Projects {
 public:
  Projects(std::filesystem::path state, std::filesystem::path demos,
           sql::Db* db = nullptr)
      : db_(db),
        registry_(std::move(state) / "recent-projects.bin"),
        demos_(std::move(demos)) {}
  static auto Handles(Tsugumi::Host::RequestPayload type) -> bool;
  auto Create(const std::string& parent, const std::string& name)
      -> Tsugumi::Host::ProjectLocationT;
  auto Remember(const std::string& folder) -> Tsugumi::Host::RecentProjectT;
  auto Handle(const Tsugumi::Host::Request& request, uint64_t id)
      -> std::string;

 private:
  auto Catalog(const std::string& language) const
      -> std::vector<std::unique_ptr<Tsugumi::DemoIndex::DemoT>>;
  auto Recents() const
      -> std::vector<std::unique_ptr<Tsugumi::Host::RecentProjectT>>;
  auto Store(
      std::vector<std::unique_ptr<Tsugumi::Host::RecentProjectT>> entries)
      -> void;
  sql::Db* db_;
  std::filesystem::path registry_;
  std::filesystem::path demos_;
};

}  // namespace tsugumi::host
