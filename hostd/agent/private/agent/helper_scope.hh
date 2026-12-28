#pragma once
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>

#include "host/save_plan.hh"
#include "tsugumi/protocol/agent_generated.h"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::agent {

auto ReadHelperTask(const json::Members& args) -> Tsugumi::Agent::HelperTaskT;
// An exact set of permanent Card paths. A container never grants its children.
// Cards wired upstream of any assigned Card are readable too (never writable
// or runnable), so a helper can follow what goes into its Cards.
// The reader is private to hostd: resolving a nested path must not disclose
// the enclosing project's document to the helper.
class HelperScope {
 public:
  // Missing files return an empty string; transport/revision errors throw.
  using Reader = std::function<std::string(const std::string&)>;
  // direct: the person started this helper with a scoped Skill.
  explicit HelperScope(const Tsugumi::Agent::HelperTaskT& task,
                       bool direct = false, std::string scratch_identity = {});
  auto direct() const -> bool { return direct_; }
  // This scope with reads widened by the Cards wired upstream of the assigned
  // Cards at the reader's revision. Methods taking a Reader apply it already.
  auto Reading(const Reader& read) const -> HelperScope;
  auto Require(const std::string& card, bool writing) const -> void;
  auto RequireRun(const std::string& card) const -> void;
  auto Ran(const std::string& run_id, const std::string& card) -> void;
  static auto Validate(const Tsugumi::Agent::HelperTaskT& task,
                       bool allow_unscoped) -> void;
  auto Check(const std::string& tool, const json::Members& args,
             const Reader& read) const -> void;
  auto CheckFile(const std::string& path, bool writing, const Reader& read) const
      -> void;
  // Check an executor's full current-state plan without rewriting its bytes.
  // Layout entries here have already been computed exclusively by the host;
  // model-authored layout reads/edits must be authorized separately.
  auto CheckCurrentSave(const host::SavePlan& plan, const Reader& read) const
      -> void;
  // Authorize the entire plan, restoring hidden graph entries in the result.
  auto ExpandSave(host::SavePlan plan, const Reader& read) const
      -> host::SavePlan;
  auto ProjectPrefix(const std::string& path, const Reader& read,
                     bool writing = false) const -> std::string;
  auto FailureResult(const std::string& result, const Reader& read) const
      -> std::string;
  auto CheckBindings(const Reader& before, const Reader& now) const -> void;
  auto Graph(const std::string& text, const std::string& prefix) const
      -> std::string;
  auto SaveResult(const std::string& result, const Reader& read) const
      -> std::string;
  auto Inspect(const std::string& result, const Reader& read) const
      -> std::string;
  auto Completed(const std::string& tool, const json::Members& args,
                 const std::string& result, const Reader& read) -> void;
  auto Restore(const std::string& receipt, const Reader& read) -> void;
  auto CheckResult(const std::string& result, const Reader& read) const -> void;
  auto Created(const std::string& id, const std::string& project_path,
               const Reader& read) -> void;
  auto CheckPlan(const std::string& result, bool executing) const -> void;
  auto scoped() const -> bool { return scoped_; }
  auto depth() const -> uint64_t { return depth_; }
  auto count() const -> uint64_t { return count_; }
  auto CheckChild(const Tsugumi::Agent::HelperTaskT& task) const -> void;
  std::string identity;
  auto scratch_identity() const -> const std::string& {
    return scratch_identity_;
  }

 private:
  auto ProjectPath(const std::string& card, const Reader& read) const
      -> std::string;
  auto Root(const std::string& card, const Reader& read) const -> std::string;
  auto VisibleGraph(const json::Members& project, const std::string& prefix,
                    bool editing) const -> json::Members;
  auto ExpandGraph(const std::string& path, const std::string& prefix,
                   json::Members after, const Reader& read) const
      -> std::string;
  auto CheckSourceChange(const Tsugumi::HostSave::SaveValueUnion& value,
                         const Reader& read) const -> void;
  uint64_t depth_, count_;
  bool scoped_, widened_ = false;
  std::set<std::string> reads_, writes_, runs_;
  bool direct_ = false;
  std::string scratch_identity_;
  std::map<std::string, std::string> runs_started_;
  std::map<std::string, std::string> created_;
};
}  // namespace tsugumi::agent
