import AppKit
import SwiftUI
import TsugumiAgentClient
import TsugumiRPC

/// The selection is captured when the person opens the preview. The host
/// receives Card paths only, never the clipboard or a model instruction.
struct McpHandoff: Identifiable {
  enum Kind: String { case draft, comments }

  let id = UUID()
  let kind: Kind
  let projectId: String
  let cards: [CardKey]
  let text: String

  @MainActor init?(_ kind: Kind, session: ProjectSession, tab: WorkflowTab) {
    guard session.connected, !session.dirty, let projectId = session.projectId else { return nil }
    let targets = Self.targets(kind, session: session, tab: tab)
    guard !targets.isEmpty, kind != .draft || !session.runActive else { return nil }
    self.kind = kind
    self.projectId = projectId
    cards = targets
    let request = AgentRequests.make(kind == .draft ? "draftRequest" : "commentRequest", scope: tab.scope, cards: targets)
    text = "Use Tsugumi MCP to open \(session.identity.url.path.debugDescription) with tsugumi_open.\n\n" + request
  }

  @MainActor static func targets(_ kind: Kind, session: ProjectSession, tab: WorkflowTab) -> [CardKey] {
    let cards: [CardKey]
    switch kind {
    case .draft:
      cards = session.cards(in: tab.scope).compactMap { $0["id"]?.string }.map { key(tab.scope + [$0]) }
        .filter { session.kind($0) == .draft }
    case .comments:
      cards = session.cardsWithOpenComments(in: tab.scope)
    }
    let chosen = cards.filter { tab.selection.contains($0) }
    return chosen.isEmpty ? cards : chosen
  }

  func register() async throws {
    let reply: Tsugumi_Service_AcknowledgementT = try await CoreHostClient.shared.agentCall(
      "HandoffRequest", ["project_id": projectId, "kind": kind.rawValue, "cards": cards])
    guard reply.accepted else { throw RPCError.unexpectedReply("HandoffRequest") }
  }
}

struct McpHandoffView: View {
  let request: McpHandoff
  let session: ProjectSession
  @Environment(\.dismiss) private var dismiss
  @State private var registering = false
  @State private var problem: String?

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      Text("外部クライアントへの依頼").font(.title2.bold())
      Text("このプロジェクトを監視中の MCP クライアントに通知できます。通知に対応していない場合は、依頼文をコピーして貼り付けてください。")
        .fixedSize(horizontal: false, vertical: true)
      ScrollView {
        Text(verbatim: request.text).font(.callout.monospaced()).textSelection(.enabled)
          .frame(maxWidth: .infinity, alignment: .leading).padding(10)
      }
      .frame(height: 190)
      .background(Color(nsColor: .textBackgroundColor), in: RoundedRectangle(cornerRadius: 8))
      if let problem { Text(problem).foregroundStyle(.red).textSelection(.enabled) }
      HStack {
        Button("依頼文をコピー") { copy() }
        Spacer()
        Button("キャンセル") { dismiss() }.keyboardShortcut(.cancelAction)
        Button("MCP に通知") {
          registering = true
          Task {
            defer { registering = false }
            do {
              try await request.register()
              session.notice = .info(String(localized: "依頼を登録しました"))
              dismiss()
            } catch { problem = error.localizedDescription }
          }
        }
        .keyboardShortcut(.defaultAction)
        .disabled(!session.connected || session.dirty || session.projectId != request.projectId ||
                  (request.kind == .draft && session.runActive))
      }
      .disabled(registering)
    }
    .padding(20)
    .frame(width: 540)
    .interactiveDismissDisabled(registering)
  }

  private func copy() {
    NSPasteboard.general.clearContents()
    NSPasteboard.general.setString(request.text, forType: .string)
    session.notice = .info(String(localized: "依頼文をコピーしました"))
    dismiss()
  }
}
