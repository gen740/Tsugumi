import AppKit
import SwiftUI
import TsugumiRPC

enum WorkbenchNotice: Equatable {
  case info(String)
  case error(String)

  var message: String {
    switch self { case .info(let text), .error(let text): return text }
  }

  var symbol: String {
    switch self { case .info: return "info.circle"; case .error: return "exclamationmark.triangle.fill" }
  }

  var color: Color {
    switch self { case .info: return .secondary; case .error: return .red }
  }
}

/// The project navigator owns revision details. Only exceptions stay on the canvas.
struct StatusBar: View {
  @Bindable var workspace: Workspace
  let session: ProjectSession
  let tab: WorkflowTab
  var projectInfo = false
  @State private var showSync = false
  @State private var showIssues = false
  @State private var confirmDiscard = false
  @Environment(\.openWindow) private var openWindow

  var body: some View {
    let list = IssueList(workspace: workspace, session: session, tab: tab)
    let issues = projectInfo ? [] : list.issues
    let revisionVisible = projectInfo ? session.syncState == .saved : session.syncState != .saved || showSync
    ZStack {
      if revisionVisible || !issues.isEmpty {
        ViewThatFits(in: .horizontal) {
          bar(compact: false, revisionVisible: revisionVisible, issues: issues)
          bar(compact: true, revisionVisible: revisionVisible, issues: issues)
        }
        .padding(.horizontal, 10).padding(.vertical, 5)
        .background(.regularMaterial, in: Capsule())
      }
    }
    .sheet(item: Binding(get: { projectInfo ? nil : session.reloadApproval }, set: { session.reloadApproval = $0 })) { request in
      PermissionPromptView(prompt: PermissionPrompt(raw: request.permissions),
                           answer: { allow, selected in Task { await session.answerReloadApproval(allow, selected: selected) } }, reload: true)
    }
    .font(.callout)
    .fixedSize(horizontal: false, vertical: true)
    .confirmationDialog("保存できない変更を破棄して、保存済みの内容に戻しますか？", isPresented: $confirmDiscard) {
      Button("変更を破棄", role: .destructive) { session.discardDraft() }
      Button("キャンセル", role: .cancel) {}
    } message: { Text("破棄した変更は取り消せません。") }
  }

  private func bar(compact: Bool, revisionVisible: Bool, issues: [IssueList.Issue]) -> some View {
    HStack(spacing: 6) {
      if !issues.isEmpty { counts(compact: compact, issues: issues) }
      if revisionVisible { revision(compact: compact) }
    }
    .fixedSize(horizontal: true, vertical: false)
  }

  private var syncLabel: String {
    switch session.syncState {
    case .saved: return String(localized: "保存済み")
    case .saving: return String(localized: "保存中…")
    case .failed: return String(localized: "同期できません")
    case .offline: return String(localized: "未接続")
    }
  }

  private func revision(compact: Bool) -> some View {
    Button { showSync.toggle() } label: {
      HStack(spacing: 4) {
        switch session.syncState {
        case .saved:
          Image(systemName: "point.3.connected.trianglepath.dotted").foregroundStyle(.secondary)
        case .saving:
          ProgressView().controlSize(.mini)
        case .failed:
          Image(systemName: "exclamationmark.icloud.fill").foregroundStyle(.red)
        case .offline:
          Image(systemName: "icloud.slash").foregroundStyle(.secondary)
        }
        Text(verbatim: "rev \(session.rev)").monospacedDigit()
        if !compact { Text(syncLabel).foregroundStyle(.secondary) }
      }
    }
    .buttonStyle(StatusButtonStyle())
    .help(syncLabel + " · " + String(localized: "保存・同期の詳細"))
    .accessibilityLabel(String(localized: "確定 revision") + " \(session.rev) · " + syncLabel)
    .guideTarget("save")
    // The versions open from here (the popover's 版の履歴…).
    .guideTarget("versions")
    .popover(isPresented: $showSync, arrowEdge: .top) { syncDetail }
  }

  private func openVersions() {
    openWindow(id: "versions", value: ProjectRef(path: session.identity.url.path))
  }

  private var syncDetail: some View {
    VStack(alignment: .leading, spacing: 10) {
      Text("保存・同期").font(.headline)
      LabeledContent("確定 revision", value: "\(session.rev)")
      LabeledContent("実行 revision", value: "\(session.executionRev)")
      if case .failed(let m) = session.syncState {
        Text(m).foregroundStyle(.red).fixedSize(horizontal: false, vertical: true).textSelection(.enabled)
      }
      Text("変更は操作するたびに保存されます。外部クライアントや別のウインドウでの変更もすぐに反映されます。")
        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
      HStack {
        Button("外部の変更を再読込") { Task { await session.reloadExternal() } }
          .disabled(!session.connected || session.reloadingExternal || session.reloadApproval != nil)
          .help("Tsugumi の外で編集されたファイルを取り込みます")
        Button("版の履歴…") {
          showSync = false
          openVersions()
        }
        .help("実行ごとに残った版（git）を枝・タグ・実行結果と一緒に見ます")
      }
    }
    .padding(14)
    .frame(width: 440)
  }

  private func counts(compact: Bool, issues: [IssueList.Issue]) -> some View {
    let list = IssueList(workspace: workspace, session: session, tab: tab)
    let errors = issues.filter(\.error).count
    let warnings = issues.count - errors
    return Button { showIssues.toggle() } label: {
      HStack(spacing: 4) {
        if compact {
          Image(systemName: "exclamationmark.triangle.fill")
            .foregroundStyle(errors > 0 ? .red : warnings > 0 ? .orange : .secondary)
          Text("\(issues.count)").monospacedDigit()
        } else {
          Label("\(errors)", systemImage: "xmark.octagon")
            .foregroundStyle(errors > 0 ? .red : .secondary)
          Label("\(warnings)", systemImage: "exclamationmark.triangle")
            .foregroundStyle(warnings > 0 ? .orange : .secondary)
        }
      }
    }
    .buttonStyle(StatusButtonStyle())
    .help(String(localized: "問題 \(issues.count) 件（一覧から対象の Card やログへ移動できます）"))
    .accessibilityLabel("問題一覧")
    .popover(isPresented: $showIssues, arrowEdge: .top) { list.frame(width: 460, height: 320) }
  }
}

/// Diagnostics and Card failures; a row jumps to its Card or its log.
struct IssueList: View {
  let workspace: Workspace
  let session: ProjectSession
  let tab: WorkflowTab

  struct Issue: Identifiable {
    let id = UUID()
    let error: Bool
    let title: String
    let detail: String
    let card: [String]?
    let isRunFailure: Bool
  }

  var issues: [Issue] {
    var out: [Issue] = []
    let affected = session.cardStates.filter { $0.value.state == .failed || $0.value.state == .blocked }
    for (k, s) in affected.sorted(by: {
      $0.value.state == $1.value.state ? $0.key < $1.key : $0.value.state == .failed
    }) {
      out.append(Issue(error: s.state == .failed, title: "\(session.displayName(k)): \(s.state.label)",
                       detail: s.failure ?? "", card: path(k), isRunFailure: true))
    }
    if let status = session.runStatus, status.state == .failed, let failure = status.failure {
      let detail = failure.plainText ?? String(describing: failure.kind)
      if !out.contains(where: { $0.detail == detail }) {
        out.insert(Issue(error: true, title: status.state.label, detail: detail, card: nil, isRunFailure: true), at: 0)
      }
    }
    for d in session.diagnostics {
      out.append(Issue(error: d.error, title: d.code == .unreachableCard ? String(localized: "Trigger からこの Card に到達する経路がありません。") : d.message,
                       detail: [d.card.map { session.displayPath($0) }, d.path, d.codeName].compactMap { $0 }.joined(separator: " · "),
                       card: d.card, isRunFailure: false))
    }
    return out
  }

  var body: some View {
    let list = issues
    if list.isEmpty {
      ContentUnavailableView("問題はありません", systemImage: "checkmark.seal")
    } else {
      List(list) { i in
        HStack(alignment: .top) {
          Image(systemName: i.error ? "xmark.circle.fill" : "exclamationmark.triangle.fill")
            .foregroundStyle(i.error ? .red : .yellow)
          VStack(alignment: .leading) {
            Text(i.title).fixedSize(horizontal: false, vertical: true)
            if !i.detail.isEmpty {
              Text(i.detail).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
          }
          Spacer()
          if let c = i.card {
            Button("表示") { reveal(c) }.buttonStyle(.borderless)
          }
          if i.isRunFailure {
            Button("ログ") { workspace.showLog(for: i.card.map { key($0) }, runId: session.currentRunId) }
              .buttonStyle(.borderless)
          }
        }
        .textSelection(.enabled)
      }
    }
  }

  private func reveal(_ card: [String]) {
    let scope = Array(card.dropLast())
    tab.enter(scope)
    tab.selection = [key(card)]
  }
}

/// A status bar control that looks pressable: a light background, stronger
/// on hover and when pressed (plain status texts have none).
struct StatusButtonStyle: ButtonStyle {
  var selected = false
  @State private var hovering = false

  func makeBody(configuration: Configuration) -> some View {
    configuration.label
      .padding(.horizontal, 6).padding(.vertical, 2)
      .background(RoundedRectangle(cornerRadius: 5).fill(
        selected ? Color.accentColor :
          Color.primary.opacity(configuration.isPressed ? 0.18 : hovering ? 0.12 : 0.06)))
      .overlay(RoundedRectangle(cornerRadius: 5).strokeBorder(Color.primary.opacity(selected ? 0 : 0.1)))
      .contentShape(Rectangle())
      .onHover { hovering = $0 }
  }
}
