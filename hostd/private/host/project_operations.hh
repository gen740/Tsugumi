#pragma once

#include <filesystem>
#include <functional>
#include <string>

#include "host/comments.hh"
#include "host/layout_saving.hh"
#include "host/project_edit.hh"
#include "host/templates.hh"

namespace tsugumi::host {
struct OperationReply {
  std::string json;
  std::string wire;
};
using OperationCall = std::function<OperationReply(
    const std::string&, const ::tsugumi::json::Members&)>;
using SaveCall = std::function<OperationReply(const SavePlan&)>;
struct SavePreparation {
  bool stamp_agent = false;
  comments::ReserveComment reserve_comment;
  std::function<void(SavePlan&)> finish;
};
struct SubmittedSave {
  OperationReply reply;
  std::vector<comments::Change> comments;
};
auto SubmitProjectSave(SavePlan plan, const SaveBase& base,
                       const SourcePatches& patches, const OperationCall& call,
                       const SaveCall& save, const SavePreparation& preparation)
    -> SubmittedSave;

struct OperationContext {
  std::string origin;
  std::function<void(const std::string&, const SaveBase&)> authorize_file;
  std::function<void(SavePlan&, const SaveBase&)> authorize;
  std::function<std::filesystem::path(const std::string&)> demo = {};
  std::filesystem::path host_templates = {};
  std::function<DocumentTemplate(const Tsugumi::Host::TemplateAddT&)>
      read_template_source = {};
  std::function<std::string(const std::string&,
                            const std::function<std::string()>&)>
      reserve_template_id = {};
};
class ProjectOperations {
  using BaseReader = SaveBase(const OperationReply&);
  static auto ReadSaveBase(const OperationReply& reply) -> SaveBase;

 public:
  auto Execute(const Tsugumi::Host::ProjectOperateRequestT& operation,
               const OperationContext& context, const OperationCall& call,
               const SaveCall& save, BaseReader* read_base = ReadSaveBase)
      -> OperationReply;
};
}  // namespace tsugumi::host
