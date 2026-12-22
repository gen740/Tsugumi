#include "host/version_text.hh"

#include <ranges>
#include <string_view>

namespace tsugumi::host {
namespace {
auto Names(const std::vector<std::string>& names, bool en) -> std::string {
  auto text = names | std::views::take(6) |
              std::views::join_with(std::string_view(en ? ", " : "、")) |
              std::ranges::to<std::string>();
  if (names.size() > 6)
    text += en ? " and " + std::to_string(names.size() - 6) + " more"
               : " ほか " + std::to_string(names.size() - 6);
  return text;
}
}  // namespace

auto CommitText(const Tsugumi::RPC::VersionCommitFactsT& record, bool en)
    -> std::string {
  using Kind = Tsugumi::RPC::VersionCommitKind;
  switch (record.kind) {
    case Kind::create:
      return en ? "Create the project" : "プロジェクトを作成";
    case Kind::checkout:
      return en ? "Changes in progress" : "作業中の変更";
    case Kind::run:
      return std::string(en ? "Run: " : "実行: ") +
             (record.card.empty() ? "Workflow" : record.card);
    default:
      return Tsugumi::RPC::EnumNameVersionCommitKind(record.kind);
  }
}
auto RunText(const Tsugumi::RPC::VersionRunFactsT& record, bool en)
    -> std::string {
  std::vector<std::string> ran, failed;
  for (const auto& count : record.ran)
    ran.push_back(count->card + (count->count > 1
                                     ? " ×" + std::to_string(count->count)
                                     : ""));
  for (const auto& failure : record.failures)
    failed.push_back(failure->card + (en ? " (" : "（") +
                     Tsugumi::Data::EnumNameFailureKind(failure->kind) +
                     (en ? ")" : "）"));
  std::string out =
      en ? (record.whole ? "whole"
                         : (record.propagate ? "from " : "only ") + record.card)
         : (record.whole
                ? "全体"
                : record.card + (record.propagate ? " から" : " だけ"));
  if (record.input_invocation) {
    const auto source = "Run " + record.input_run + " #" +
                        std::to_string(*record.input_invocation);
    out += en ? " (inputs from " + source + ")" : "（" + source + " の入力を使用）";
  } else if (record.saved_inputs) {
    out += en ? " (reused outputs)" : "（出力を再利用）";
  }
  if (!ran.empty()) out += ": " + Names(ran, en);
  if (!failed.empty())
    out += (en ? " / failed: " : " / 失敗: ") + Names(failed, en);
  if (!record.never.empty())
    out += (en ? " / not run: " : " / 未実行: ") + Names(record.never, en);
  return out;
}
auto ChangeText(const Tsugumi::RPC::VersionChangesT& record, bool en)
    -> std::string {
  std::vector<std::string> entries;
  for (const auto& id : record.added)
    entries.push_back(std::string(en ? "Added " : "追加: ") + id);
  for (const auto& id : record.removed)
    entries.push_back(std::string(en ? "Removed " : "削除: ") + id);
  for (const auto& change : record.changed) {
    std::string entry = std::string(en ? "Changed " : "変更: ") +
                        (change->card.empty() ? "Workflow" : change->card) +
                        " (";
    for (const auto kind : change->kinds) {
      using Kind = Tsugumi::RPC::VersionChangeKind;
      std::string label = Tsugumi::RPC::EnumNameVersionChangeKind(kind);
      if (!en) {
        if (kind == Kind::definition)
          label = "定義";
        else if (kind == Kind::parameters)
          label = "パラメータ";
        else if (kind == Kind::source)
          label = "ソース";
        else if (kind == Kind::wiring)
          label = "接続";
      }
      entry += (entry.back() == '(' ? "" : ", ") + label;
    }
    entries.push_back(entry + ")");
  }
  if (record.workflow)
    entries.push_back(en ? "Changed Workflow settings"
                         : "Workflow の設定を変更");
  auto out = entries | std::views::take(6) |
             std::views::join_with(std::string_view("; ")) |
             std::ranges::to<std::string>();
  if (entries.size() > 6)
    out += en ? "; and " + std::to_string(entries.size() - 6) + " more"
              : " ほか " + std::to_string(entries.size() - 6) + " 件";
  if (out.empty())
    out = en ? "No Card definition, source, parameter or wiring changes"
             : "Card の定義・ソース・パラメータ・接続の変更なし";
  return out;
}
auto PresentGraph(Tsugumi::RPC::VersionGraphT& graph, bool en) -> void {
  for (auto& commit : graph.commits) {
    if (commit->facts)
      commit->message = commit->summary = CommitText(*commit->facts, en);
    for (auto& run : commit->runs)
      run->summary = run->facts ? RunText(*run->facts, en) : "";
  }
}

}  // namespace tsugumi::host
