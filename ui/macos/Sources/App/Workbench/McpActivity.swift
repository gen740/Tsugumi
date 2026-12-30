import Foundation
import Observation
import SwiftUI
import TsugumiAgentClient
import TsugumiRPC

/// The project has one MCP event stream, even when several windows show it.
/// Approvals come from the host's pending list, never from replaying events.
@MainActor @Observable
final class McpActivity {
  struct Call: Identifiable, Equatable {
    let id: String
    let name: String
    var ok: Bool?
  }

  private(set) var calls: [Call] = []
  private(set) var permissionPrompt: PermissionPrompt?
  private(set) var problem: String?
  private(set) var answering = false
  private(set) var answerError: String?
  @ObservationIgnored private var task: Task<Void, Never>?
  @ObservationIgnored private var wake: AsyncStream<Void>.Continuation?
  @ObservationIgnored private var replay = true
  @ObservationIgnored private var sequence: UInt64 = 0
  @ObservationIgnored private var project: String?
  @ObservationIgnored private weak var session: ProjectSession?

  func observe(project: String, session: ProjectSession) {
    guard project != self.project else { refresh(); return }
    stop()
    replay = true
    self.project = project
    self.session = session
    let stream = AsyncStream<Void>.makeStream(bufferingPolicy: .bufferingNewest(1))
    wake = stream.continuation
    let conversation = "external-" + project
    task = Task { [weak self] in
      let client = CoreHostClient.shared
      let observer = await client.observeHost { [weak self] event in
        switch event["type"] as? String {
        case "ConversationChanged":
          // A scoped MCP client may also have a pending approval for this project.
          guard let id = event["conversation"] as? String, id == conversation || id.hasPrefix(conversation + "-helper-") else { return }
          stream.continuation.yield(())
        case "Connected":
          Task { @MainActor [weak self] in
            guard let self, self.project == project else { return }
            self.replay = true
            self.refresh()
          }
        default: break
        }
      }
      stream.continuation.yield(())
      for await _ in stream.stream {
        guard let self, !Task.isCancelled else { break }
        do {
          try await readPending(project: project)
          // Sequence numbers are local to the resident host process.
          let live = !replay
          if replay { resetHistory() }
          replay = false
          try await readEvents(conversation: conversation, live: live)
          try Task.checkCancellation()
          problem = nil
        } catch {
          if Task.isCancelled { break }
          problem = error.localizedDescription
        }
      }
      await client.removeHostObserver(observer)
    }
  }

  func refresh() { wake?.yield(()) }

  func stop() {
    task?.cancel()
    task = nil
    wake?.finish()
    wake = nil
    project = nil
    permissionPrompt = nil
    resetHistory()
    session = nil
    problem = nil
    answerError = nil
  }

  private func resetHistory() {
    sequence = 0
    calls = []
    if session?.presence.working == true { session?.presence.turnEnded(.stopped) }
  }

  /// Answer only the request on screen when the person pressed the button.
  /// A conflict means another UI answered it first. Ask the host what is left.
  func answer(id: String, allow: Bool) async {
    guard permissionPrompt?.id == id, !answering else { return }
    answering = true
    defer { answering = false }
    do {
      let _: Tsugumi_Service_AcknowledgementT = try await CoreHostClient.shared.agentCall(
        "DecisionResolveRequest", ["request_id": id, "allow": allow])
    } catch let error as CoreHostFailure where error.code == .conflict {
    } catch {
      if permissionPrompt?.id == id { answerError = error.localizedDescription }
      refresh()
      return
    }
    if permissionPrompt?.id == id { permissionPrompt = nil }
    refresh()
  }

  private func readPending(project: String) async throws {
    var cursor: Int64 = 0
    repeat {
      let reply: Tsugumi_Agent_DecisionListT = try await CoreHostClient.shared.agentCall(
        "DecisionListRequest", ["project_id": project, "pending_only": true, "cursor": cursor])
      try Task.checkCancellation()
      if let prompt = Self.pending(reply, project: project) {
        if permissionPrompt?.id != prompt.id { answerError = nil; permissionPrompt = prompt }
        return
      }
      cursor = reply.nextCursor
    } while cursor != 0
    permissionPrompt = nil
  }

  static func pending(_ page: Tsugumi_Agent_DecisionListT, project: String) -> PermissionPrompt? {
    for case let item? in page.decisions where item.state == .pending && item.projectId == project {
      guard let id = item.id, !id.isEmpty else { continue }
      return PermissionPrompt(id: id, raw: item.asked.compactMap { $0 }, callId: item.callId)
    }
    return nil
  }

  private func readEvents(conversation: String, live: Bool) async throws {
    let limit = 200
    while true {
      let reply: Tsugumi_Agent_EventsPageT
      do {
        reply = try await CoreHostClient.shared.agentCall(
          "EventsRequest", ["conversation_id": conversation, "after_seq": sequence, "limit": limit])
      } catch let error as CoreHostFailure where error.code == .notFound {
        return  // No MCP client has opened this project yet.
      }
      try Task.checkCancellation()
      guard reply.nextSeq > sequence else { return }
      for case let entry? in reply.events { record(entry.event, live: live) }
      sequence = reply.nextSeq
      if reply.events.count < limit { return }
    }
  }

  func record(_ event: Tsugumi_Agent_EventT, live: Bool) {
    guard let id = event.id, !id.isEmpty else { return }
    switch event.kind {
    case .toolStarted:
      let name = event.name ?? ""
      calls.removeAll { $0.id == id }
      calls.insert(Call(id: id, name: name), at: 0)
      if calls.count > 100 { calls.removeLast() }
      if live, let session {
        let presence = session.presence
        if !presence.working { presence.turnStarted() }
        presence.doing(PresenceEvents.activity(tool: name))
        switch PresenceEvents.look(tool: name, arguments: event.inputJson ?? "") {
        case .visit(let path)?: presence.enqueue(.visit(key(path)))
        case .run(let path)?: presence.enqueue(.run(key(path)))
        case nil: break
        }
      }
    case .toolFinished:
      if let i = calls.firstIndex(where: { $0.id == id }) {
        calls[i].ok = event.ok
      } else if let name = event.name {
        // The corresponding start may already have left the host's bounded log.
        calls.insert(Call(id: id, name: name, ok: event.ok), at: 0)
        if calls.count > 100 { calls.removeLast() }
      }
      if live, session?.presence.working == true, !calls.contains(where: { $0.ok == nil }) {
        session?.presence.turnEnded(event.ok ? .done : .failed)
      }
    default: break
    }
  }
}

struct McpActivityView: View {
  let activity: McpActivity

  var body: some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack {
        Text("MCP の操作履歴").font(.headline)
        Spacer()
        Button("再読込") { activity.refresh() }.controlSize(.small)
      }
      if let problem = activity.problem {
        Text(problem).foregroundStyle(.red).textSelection(.enabled)
      } else if activity.calls.isEmpty {
        Text("このプロジェクトでの MCP の操作はありません。").foregroundStyle(.secondary)
      }
      if !activity.calls.isEmpty {
        ScrollView {
          LazyVStack(alignment: .leading, spacing: 8) {
            ForEach(activity.calls) { call in
              HStack(alignment: .firstTextBaseline) {
                let state: Tsugumi_Data_RunState = call.ok.map { $0 ? .succeeded : .failed } ?? .running
                Image(systemName: state.symbol).foregroundStyle(state.color).accessibilityLabel(state.label)
                VStack(alignment: .leading, spacing: 2) {
                  Text(verbatim: call.name).font(.callout.monospaced())
                  Text(verbatim: call.id).font(.caption).foregroundStyle(.secondary)
                }.textSelection(.enabled)
              }
            }
          }
        }.frame(height: 300)
      }
    }
    .padding(16).frame(width: 340)
    .onAppear { activity.refresh() }
  }
}
