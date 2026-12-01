#pragma once

#include "tsugumi/protocol/save_plan_generated.h"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::host {
using SavePlan = Tsugumi::HostSave::SavePlanT;
auto NewSavePlan(uint64_t revision) -> SavePlan;
auto AuthoredText(std::string text)
    -> std::unique_ptr<Tsugumi::HostSave::AuthoredTextT>;
template <class T>
auto AddChange(SavePlan& plan, T value) -> void {
  auto change = std::make_unique<Tsugumi::HostSave::SaveChangeT>();
  change->value.Set(std::move(value));
  plan.changes.push_back(std::move(change));
}
auto EditSource(SavePlan& plan, const std::string& path, std::string hash,
                const std::optional<std::string>& content) -> void;
auto ReadSavePlan(const json::Members& arguments) -> SavePlan;
auto SaveMessage(const SavePlan& plan, uint64_t id) -> std::string;
auto ValidateMessage(const SavePlan& plan,
                     const Tsugumi::RPC::ProjectValidateRequest& options,
                     uint64_t id) -> std::string;
}  // namespace tsugumi::host
