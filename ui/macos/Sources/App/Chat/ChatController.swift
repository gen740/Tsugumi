import FlatBuffers
import Foundation
import Observation
import SwiftUI
import TsugumiAgentClient
import TsugumiLauncher
import TsugumiRPC

/// Supplies the selected project identity to the Agent service.
struct RPCToolTransport: ToolTransport {
  let session: ProjectSession
  @MainActor func project() async throws -> AgentProject? {
    let endpoint: Endpoint
    if let override = session.endpointOverride { endpoint = override }
    else { endpoint = try await session.environments.start(session.identity) }
    return AgentProject(id: endpoint.projectId)
  }
}

/// A skill: instructions attached to a message with `$name`.
struct Skill: Identifiable, Hashable {
  var id: String { path }
  let name: String
  let description: String
  let path: String
  let source: String
  let sourceFolder: String
  let attachmentFolder: String
  var always = false
  var scoped = false
  var scope: [String] = []
}

/// Adapts core-owned metadata for the folder list and completion menu.
@MainActor
func availableSkills(project: URL? = nil, folders: [String], conversationID: String? = nil) async throws -> (skills: [Skill], missing: [String]) {
  var fields: [String: Any] = ["folders": folders]
  if let conversationID { fields["conversation_id"] = conversationID }
  if let project { fields["project_path"] = project.standardizedFileURL.path }
  let value = try await CoreHostClient.shared.call("SkillsListRequest", fields)
  let skills = (value["skills"] as? [[String: Any]] ?? []).filter { ($0["status"] as? String) == "ready" && (project != nil || ($0["path"] as? String) != "builtin:demo") }.map { s in
    let path = s["path"] as? String ?? ""
    if path == "builtin:demo" { return ChatController.demoSkill }
    let folder = s["source_folder"] as? String ?? ""
    let source = path.hasPrefix("builtin:") ? "Tsugumi" : folder == project?.appendingPathComponent("skills").path ? String(localized: "プロジェクト") : URL(fileURLWithPath: folder).lastPathComponent
    return Skill(name: s["name"] as? String ?? "", description: ChatController.builtinSkillDescription(path) ?? s["description"] as? String ?? "", path: path, source: source, sourceFolder: folder, attachmentFolder: s["attachment_folder"] as? String ?? "", always: s["always"] as? Bool ?? false, scoped: s["scoped"] as? Bool ?? false, scope: s["scope"] as? [String] ?? [])
  }
  let missing = (value["folders"] as? [[String: String]] ?? []).filter { $0["status"] != "ready" }.compactMap { $0["path"] }
  return (skills, missing)
}

/// The chat of one project: several conversations (sessions), each an Agent
/// with its own persisted transcript.
@MainActor
@Observable
final class ChatController {
  struct Item: Identifiable {
    var id = UUID().uuidString
    var role: String
    var text: String
    var tool: (name: String, ok: Bool?)?
    var archived = false
    /// A helper's row (role "helper"): its name, its current or last tool
    /// call (text: the arguments) and how its work ended (nil: working).
    var helper: String?
    var ended: String?
    var presentation: ChatRow?
  }

  struct SessionInfo: Identifiable, Hashable {
    let id: String
    var title: String
    var updatedAt: Date
    var messages: Int
  }

  enum Reference: Hashable, Identifiable {
    case card(CardKey)
    case display(CardKey)
    var id: String { label }
    @MainActor func displayLabel(_ session: ProjectSession) -> String {
      switch self {
      case .card(let k): return "Card " + session.displayPath(path(k))
      case .display(let k): return String(localized: "可視化 \(session.displayPath(path(k)))")
      }
    }
    var label: String {
      switch self {
      case .card(let k): return "Card \(k)"
      case .display(let k): return String(localized: "可視化 \(k)")
      }
    }
  }

  let session: ProjectSession
  /// "Draw thoughts": the Agent's thinking in one line for the canvas.
  let thoughts: ThoughtSummarizer
  private(set) var items: [Item] = []
  /// A stopped turn can be continued explicitly.
  private(set) var canContinue = false
  /// A run the Agent started in this conversation brings it back when it ends.
  private(set) var runWake = true

  /// Shows a sample exchange without calling a model (UI script `chatsample`).
  func showSample(question: String, answer: String) {
    items.append(Item(role: "user", text: question))
    items.append(Item(role: "assistant", text: answer))
  }

  /// A step with a failed tool call, as the host presents one (UI scripts).
  func showFailureSample() {
    let result = #"{"reply":"Failure","value":{"kind":"build_failed","args":[{"key":"card","value":"compare"}],"diagnostic":"compare.cc:12:5: error: use of undeclared identifier 'sequnce'\n   12 |     sequnce.push_back(n);\n      |     ^~~~~~~\n1 error generated.\nninja: build stopped: subcommand failed."}}"#
    func row(_ v: [String: Any]) -> ChatRow? {
      var all: [String: Any] = ["id": UUID().uuidString, "kind": "", "role": "", "text": "", "name": "", "arguments": "", "result": "",
                                "state": "", "archived": false, "summaryJa": "", "summaryEn": "", "scopeJa": "", "scopeEn": "",
                                "instruction": "", "failed": 0, "recovered": 0, "links": [], "children": []]
      all.merge(v) { $1 }
      return (try? JSONSerialization.data(withJSONObject: all)).flatMap { try? JSONDecoder().decode(ChatRow.self, from: $0) }
    }
    guard let tool = row(["kind": "tool", "name": "run", "state": "failed", "arguments": #"{"card":"compare"}"#, "result": result,
                          "summaryJa": "run · compare · 失敗（build failed）: compare.cc:12:5: error: use of undeclared identifier 'sequnce'…",
                          "summaryEn": "run · compare · failed (build failed): compare.cc:12:5: error: use of undeclared identifier 'sequnce'…"]),
          let toolDict = try? JSONSerialization.jsonObject(with: JSONEncoder().encode(tool)),
          let step = row(["kind": "step", "state": "failed", "failed": 1, "summaryJa": "1 件の操作・1 件失敗", "summaryEn": "1 operation; 1 failed",
                          "children": [toolDict]])
    else { return }
    items.append(Item(role: "step", text: "", presentation: step))
  }
  private var displayedId = ""
  var ready: Bool { !loading && !currentId.isEmpty && displayedId == currentId }
  private(set) var loading = false
  private(set) var busy = false
  private(set) var status: WorkbenchNotice?
  private(set) var failed = false
  /// The last turn stopped at the ChatGPT plan's usage limit ("Manage usage").
  private(set) var usageLimited = false
  /// The last turn could not make the conversation fit the model's context.
  private(set) var contextFull = false
  private(set) var sessions: [SessionInfo] = []
  private(set) var currentId: String = ""
  private(set) var usage = Usage()
  private(set) var skills: [Skill] = []
  var references: [Reference] = []
  /// Folders of the Mac attached to this chat: shared read-only with the
  /// project's environment, read by the Agent (attached_folder_read) only.
  private(set) var folders: [String] = []
  private var folderResources: [String: String] = [:]
  private(set) var attaching = false

  /// Share a batch with one restart, then register each folder independently.
  /// Only registered folders are offered to the Agent; a failed attempt is retryable.
  @discardableResult
  func attach(folders urls: [URL]) async -> Bool {
    guard !attaching else { return false }
    var paths: [String] = []
    for url in urls {
      let path = url.standardizedFileURL.path
      if folderResources[path] == nil && !paths.contains(path) { paths.append(path) }
    }
    guard !paths.isEmpty else { return true }
    attaching = true
    defer { attaching = false }
    do {
      let attached = try await session.attachFolders(paths)
      for item in attached {
        folderResources[item.folder] = item.resource
        if !folders.contains(item.folder) { folders.append(item.folder) }
      }
      status = nil
      return true
    } catch { status = .error(String(format: String(localized: "フォルダを添付できませんでした: %@"), error.localizedDescription)); return false }
  }

  /// No longer offered to the Agent, which refuses it from now on (the share
  /// itself goes when the environment next starts).
  func detach(folder path: String) {
    guard !attaching else { return }
    folders.removeAll { $0 == path }
    folderResources.removeValue(forKey: path)
    Task {
      do { try await session.environments.removeFolders(session.identity, [path]) }
      catch { status = .error(error.localizedDescription) }
    }
  }
  private(set) var interrupted = false
  private(set) var interruptedOperation: Tsugumi_Agent_InterruptedOperationT?
  private(set) var available = true
  @ObservationIgnored private var agent: Agent?
  /// Reads a snapshot and attaches to work that is already running.
  @ObservationIgnored private(set) var opening: Task<Void, Never>?
  @ObservationIgnored private var hostObservation: Task<UUID, Never>?
  @ObservationIgnored private var stopping: Task<Void, Never>?
  /// The last load of the conversation list or of a conversation failed; a
  /// new host connection (a restarted or recovered host) loads it again.
  @ObservationIgnored private var loadFailed = false
  @ObservationIgnored private let dir: URL

  @ObservationIgnored private let connection: @MainActor () -> ProviderConfig
  @ObservationIgnored private let makeAgent: (String, ProjectSession, ProviderConfig) -> Agent
  var provider: ProviderConfig { connection() }
  private(set) var modelBinding: Tsugumi_Agent_ModelBindingT?
  /// Idle controls describe the next turn; running controls describe the accepted turn.
  var displayedProvider: ProviderConfig {
    guard busy, let b = modelBinding else { return provider }
    var c = b.providerId == "chatgpt" ? ProviderConfig.chatGPT : b.providerId == "openai" ? .openAI : b.providerId == "fixture" ? .fixture : .anthropic
    c.model = b.model ?? c.model
    c.effort = b.effort.flatMap { $0.isEmpty ? nil : $0 }
    c.fast = b.fast
    return c
  }
  func refreshModelBinding() async {
    guard let agent else { return }
    let number = answer
    try? await agent.refresh()
    let binding = await agent.modelBinding
    guard self.agent === agent, number == answer else { return }
    modelBinding = binding
  }
  /// Appearance, menu opening and window activation read the host once.
  func refreshModelSettings() async {
    await CorePreferences.shared.reload()
    await refreshModelBinding()
  }

  /// `directory` and `connection`: where its conversations are and what it
  /// answers with, instead of the app's (tests).
  init(session: ProjectSession, directory: URL? = nil, restoring previous: ChatController? = nil,
       connection: @escaping @MainActor () -> ProviderConfig = AgentSettings.chat,
       loadOnInit: Bool = true,
       makeAgent: @escaping (String, ProjectSession, ProviderConfig) -> Agent = {
         Agent(id: $0, transport: RPCToolTransport(session: $1), provider: $2)
       }) {
    self.session = session
    self.connection = connection
    self.makeAgent = makeAgent
    thoughts = ThoughtSummarizer(presence: session.presence)
    dir = directory ?? AppChannel.current.supportDirectory.appendingPathComponent("agent/\(session.identity.id)", isDirectory: true)
    if let previous {
      items = previous.items
      sessions = previous.sessions
      currentId = previous.currentId
      displayedId = previous.displayedId
      if !currentId.isEmpty { select(currentId) }
    }
    if loadOnInit {
      refreshSessions()
      reloadSkills()
      // A turn the host starts (a run the Agent started has ended) is observed
      // like one this window started.
      hostObservation = Task { [weak self] in
        await CoreHostClient.shared.observeHost { [weak self] event in
          if event["type"] as? String == "Connected" {
            Task { @MainActor [weak self] in
              if self?.hostObservation != nil { self?.hostConnected() }
            }
            return
          }
          guard event["type"] as? String == "ConversationChanged", let id = event["conversation"] as? String else { return }
          Task { @MainActor [weak self] in
            guard let self, hostObservation != nil else { return }
            if id.hasPrefix("external-") { showExternalDecisions() } else { observeHostTurn(id) }
          }
        }
      }
    }
  }

  /// A failed load's error belongs to the host it came from: once a host is
  /// connected again (for example after its state was moved aside), the
  /// error is cleared and the conversation is loaded from the new host.
  func hostConnected() {
    guard loadFailed, !loading, !busy else { return }
    status = nil
    retryLoad()
  }

  private func observeHostTurn(_ id: String) {
    guard id == currentId, !busy, !loading, let agent else { return }
    let selection = answer
    Task {
      guard (try? await agent.refresh()) != nil, self.agent === agent, selection == answer, !busy,
            await agent.hasUnfinishedWork else { return }
      let events = begin()
      await agent.observe(events: events)
    }
  }

  // MARK: - Sessions


  /// Conversations are listed from core and are independent of UI sessions.
  func refreshSessions() {
    Task {
      do {
        guard let project = try await RPCToolTransport(session: session).project() else { return }
        showExternalDecisions(project.id)
        let value = try await CoreHostClient.shared.call("ConversationListRequest", ["project_id": project.id])
        sessions = (value["value"] as? [[String: Any]] ?? []).compactMap { item in
          guard let id = item["id"] as? String else { return nil }
          return SessionInfo(id: id, title: item["title"] as? String ?? String(localized: "新しい会話"),
            updatedAt: Date(timeIntervalSince1970: (item["updatedAt"] as? Double ?? 0) / 1000), messages: item["messages"] as? Int ?? 0)
        }
        if currentId.isEmpty {
          status = nil
          if let id = sessions.first?.id { select(id) }
          else { newSession() }
        }
      } catch let failure as CoreHostFailure where failure.code == "busy" {
        displayedId = ""
        loadFailed = true
        status = .error(failure.localizedDescription)
      } catch { loadFailed = true; status = .error(error.localizedDescription) }
    }
  }

  func retryLoad() {
    loadFailed = false
    if currentId.isEmpty { refreshSessions() }
    else { select(currentId) }
  }

  func select(_ id: String) {
    // Observation moves to this conversation; the previous one stays in core.
    let previous = agent
    if let previous { Task { await previous.detach() } }
    opening?.cancel()
    opening = nil
    answer += 1
    let selection = answer
    busy = false
    failed = false
    usageLimited = false
    status = nil
    loadFailed = false
    interrupted = false
    interruptedOperation = nil
    canContinue = false
    demoMode = false
    loading = true
    currentId = id
    thoughts.conversationID = id
    let agent = makeAgent(id, session, provider)
    self.agent = agent
    modelBinding = nil
    // (the approver holds the controller weakly: the Agent outlives no window)
    let approver: Agent.Approver = { [weak self] asked, callId in await self?.approve(asked, callId: callId) ?? [] }
    opening = Task {
      await previous?.detach()
      await agent.setApprover(approver)
      do { try await agent.open() } catch {
        guard !Task.isCancelled, self.agent === agent, selection == answer else { return }
        loading = false
        displayedId = ""
        loadFailed = true
        self.status = .error(error.localizedDescription)
        return
      }
      let conv = await agent.conversation
      guard !Task.isCancelled, self.agent === agent, selection == answer else { return }
      usage = conv.usage
      modelBinding = await agent.modelBinding
      await adoptInterruption(agent)
      guard !Task.isCancelled, self.agent === agent, selection == answer else { return }
      loading = false
      displayedId = id
      load(conv)
      if await agent.hasUnfinishedWork {
        guard !Task.isCancelled, self.agent === agent, selection == answer else { return }
        let events = begin()
        await agent.observe(events: events)
      }
    }
  }

  private func adoptInterruption(_ agent: Agent) async {
    let interrupted = await agent.resumable
    let operation = await agent.interruptedOperation
    let continuable = await agent.canContinue
    let wakes = await agent.runWake
    guard self.agent === agent else { return }
    let wasInterrupted = self.interrupted
    self.interrupted = interrupted
    interruptedOperation = operation
    canContinue = !interrupted && continuable
    runWake = wakes
    if interrupted {
      failed = false
      usageLimited = false
      contextFull = false
      let doing: String
      switch operation?.kind {
      case "tool": doing = "\(operation?.name ?? "") (\(operation?.id ?? "")) \(operation?.argumentsJson ?? "")"
      case "compact": doing = String(localized: "会話の圧縮")
      case "preparing": doing = String(localized: "メッセージの準備")
      default: doing = String(localized: "モデルの応答")
      }
      status = .info(String(format: String(localized: "会話は中断しています。中断時の処理: %@。再開するか、新しいメッセージを送れます。"), doing))
    } else if wasInterrupted { status = nil }
  }

  /// Only the Resume control calls this method.
  func resume() {
    guard ready, interrupted, !busy, let agent else { return }
    let events = begin()
    Task {
      await CorePreferences.shared.reload()
      await agent.setProvider(provider)
      await agent.resume(events: events)
    }
  }

  private func load(_ conv: Conversation) { items = Self.restoredItems(conv) }

  static func restoredItems(_ conv: Conversation) -> [Item] {
    conv.rows.map(Self.presentedItem)
  }

  static func presentedItem(_ row: ChatRow) -> Item {
    Item(id: row.id, role: row.kind == "text" ? row.role : row.kind,
      text: row.kind == "tool" ? row.arguments + (row.result.isEmpty ? "" : "\n→ " + row.result)
        : row.kind == "note" ? (AppPreferences.Language.running == .en ? row.summaryEn : row.summaryJa) : row.text,
      tool: row.kind == "tool" ? (row.name, row.state == "running" ? nil : row.state == "completed") : nil,
      archived: row.archived, helper: row.kind == "helper" ? row.name : nil,
      ended: row.kind == "helper" && row.state != "running" ? row.state : nil, presentation: row)
  }

  func newSession() {
    Task {
      do {
        guard let project = try await RPCToolTransport(session: session).project() else { return }
        select(try await CoreHostClient.shared.createConversation(projectID: project.id))
        refreshSessions()
      } catch { status = .error(error.localizedDescription) }
    }
  }

  func delete(_ id: String) {
    Task {
      do {
        _ = try await CoreHostClient.shared.call("ConversationDeleteRequest", ["conversation_id": id])
        if id == currentId { currentId = "" }
        refreshSessions()
      } catch { status = .error(error.localizedDescription) }
    }
  }

  // MARK: - Skills and references

  /// The built-in $demo: Tsugumi of this chat shows the screen around (it flies only then).
  static let demoSkill = Skill(name: "demo", description: String(localized: "ツグミが画面を飛び回って、デモや画面の使い方を案内します"),
                               path: "builtin:demo", source: "Tsugumi", sourceFolder: "", attachmentFolder: "")

  /// The UI's own one-line description of a built-in Skill (hostd's is in English).
  static func builtinSkillDescription(_ path: String) -> String? {
    switch path {
    case "builtin:helpers": return String(localized: "依頼されたときの手分けの進め方")
    case "builtin:review": return String(localized: "選択した Card と前提を読む")
    case "builtin:rerun-compare": return String(localized: "選択した Card を再実行して出力の内容を比較する")
    default: return nil
    }
  }

  func reloadSkills() {
    Task {
      do { skills = try await loadSkillMetadata() }
      catch { status = .error(error.localizedDescription) }
    }
  }

  private func loadSkillMetadata(conversationID: String? = nil) async throws -> [Skill] {
    try await availableSkills(project: session.identity.url,
      folders: AppPreferences.shared.skillFolders.filter(\.enabled).map(\.path), conversationID: conversationID).skills
  }

  private func attachSkillFolders(_ selected: [Skill]) async -> Bool {
    let folders = Set(selected.map(\.attachmentFolder)).filter { !$0.isEmpty && folderResources[$0] == nil }
    return await attach(folders: folders.sorted().map { URL(fileURLWithPath: $0) })
  }

  func addReference(_ r: Reference) {
    if !references.contains(r) { references.append(r) }
  }

  /// `$name` tokens that match a skill.
  func skills(in text: String) -> [Skill] {
    let names = Set(text.split(whereSeparator: { $0.isWhitespace }).filter { $0.hasPrefix("$") }.map { String($0.dropFirst()) })
    return skills.filter { names.contains($0.name) }
  }

  // MARK: - Conversation

  func send(_ text: String, selection: [CardKey] = [], scopedSkill: String? = nil) {
    guard !loading, !attaching, !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else { return }
    // No model connection: Tsugumi answers from its script (a connection of this chat's own, as in tests, is used).
    if GuideController.shared.scripted, provider.auth != .none, !busy {
      GuideController.shared.answerScripted(text, chat: self)
      return
    }
    guard ready, let agent else { return }
    let used = skills(in: text)
    if used.contains(where: { $0.name == "demo" }) { demoMode = true }
    let refs = references + selection.filter { k in !references.contains(.card(k)) }.map { Reference.card($0) }
    let shown = text + (refs.isEmpty ? "" : "\n📎 " + refs.map { $0.displayLabel(session) }.joined(separator: ", "))
    items.append(Item(role: "user", text: shown))
    references = []
    let events = begin()
    let stopping = self.stopping
    Task {
      await stopping?.value
      do {
        skills = try await loadSkillMetadata(conversationID: agent.id)
        guard await attachSkillFolders(skills.filter { $0.always || Set(used.map(\.name)).contains($0.name) }) else {
          events(.error(status?.message ?? RPCError.disconnected.localizedDescription))
          return
        }
        await CorePreferences.shared.reload()
        await agent.setProvider(provider)
        // Only resource identifiers leave the UI; core reads after authorization.
        await agent.send(prompt: text, title: text, display: shown,
                       selectedCards: refs.compactMap { if case .card(let key) = $0 { return key }; return nil },
                       selectedDisplays: refs.compactMap { if case .display(let key) = $0 { return key }; return nil },
                       skillNames: Array(Set(used.map(\.name))), scopedSkill: scopedSkill,
                       attachedResources: folders.compactMap { folderResources[$0] }, events: events)
      } catch { events(.error(String(describing: error))) }
    }
  }

  /// Demo mode ($demo, or a demo tour): the bird leads the user about the
  /// screen for this chat; it ends with the tour's farewell. Otherwise the chat
  /// is a chat, whose bird flies only to show where a feature asked about is.
  private(set) var demoMode = false

  /// Replies to tap and buttons Tsugumi offered with its last answer (guide_show).
  private(set) var choices: [String] = []
  private(set) var offered: [GuideAction] = []
  /// Without a model connection: Tsugumi's fixed reply from hostd to what
  /// was asked or what the app noted, with its choices and buttons.
  func showScripted(asked: String?, reply: String, shown: GuideShow) {
    if let asked { items.append(Item(role: "user", text: asked)) }
    items.append(Item(role: "assistant", text: reply))
    choices = shown.choices
    offered = shown.actions
  }

  /// Notes of the app (a demo tour's runs) that came while it answered.
  @ObservationIgnored private var notes: [(prompt: String, display: String)] = []

  /// Something the app tells Tsugumi (a tour step, a run that ended); one that
  /// comes while it answers waits for the answer to end.
  func tell(prompt: String, display: String) {
    // A tour is demo mode: the skill comes with its first note.
    demoMode = true
    if busy {
      notes.append((display, display))
      return
    }
    sendRequest(display: display, prompt: display)
  }

  private func flushNotes() {
    guard !notes.isEmpty else { return }
    let n = notes
    notes = []
    sendRequest(display: n.last!.display, prompt: n.map(\.prompt).joined(separator: "\n"))
  }

  private var lastReply: String { items.last { $0.role == "assistant" }?.text ?? "" }

  /// Sends a request the app wrote for the model; the chat shows `display`.
  private func sendRequest(display: String, prompt: String) {
    guard let agent else { return }
    items.append(Item(role: "user", text: display))
    let events = begin()
    let stopping = self.stopping
    Task {
      await stopping?.value
      await CorePreferences.shared.reload()
      await agent.setProvider(provider)
      await agent.send(prompt: prompt, title: display.components(separatedBy: "\n")[0], display: display, skillNames: demoMode ? ["demo"] : [], events: events)
    }
  }

  /// Asks the Agent to implement the Draft Cards of a scope (after they were wired and saved).
  func generateDrafts(scope: [String], cards: [CardKey]) {
    sendRequest(display: String(localized: "Draft \(cards.count) 枚から Card を生成します"),
      prompt: AgentRequests.make("draftRequest", scope: scope, cards: cards))
  }

  func generateFromComments(scope: [String], cards: [CardKey]) {
    sendRequest(display: String(localized: "選択した Card のコメントに従って生成します"),
      prompt: AgentRequests.make("commentRequest", scope: scope, cards: cards))
  }

  // MARK: - Card permissions

  /// A decision waiting for the user: what an Agent's call would do or give Cards.
  struct PermissionPrompt: Identifiable {
    let id = UUID()
    let raw: [String]
    var callId: String?
    var requests: [CardPermission.Request] { raw.compactMap(CardPermission.Request.init) }
    var operation: OperationApproval? { OperationApproval(raw) }
    @MainActor var defaultSelection: Set<String> {
      Set(raw.filter { value in
        if let request = CardPermission.Request(value) { return request.kind.known }
        return true
      })
    }
    let answer: (Set<String>) -> Void
  }
  struct PermissionQueue {
    private var pending: [PermissionPrompt] = []
    var first: PermissionPrompt? { pending.first }
    mutating func append(_ prompt: PermissionPrompt) { pending.append(prompt) }
    @MainActor @discardableResult mutating func answer(_ id: UUID, allow: Bool, selected: Set<String>? = nil) -> PermissionPrompt? {
      guard first?.id == id else { return nil }
      let prompt = pending.removeFirst()
      prompt.answer(allow ? (selected ?? prompt.defaultSelection).intersection(prompt.raw) : [])
      return prompt
    }
    @MainActor mutating func release() { while let id = first?.id { answer(id, allow: false) } }
  }
  private var permissionQueue = PermissionQueue()
  var permissionPrompt: PermissionPrompt? { permissionQueue.first }

  /// The widenings the user approves: those of the kinds allowed without
  /// asking at once, the others when asked (nothing when declined).
  func approve(_ asked: [String], callId: String? = nil) async -> Set<String> {
    return await withCheckedContinuation { continuation in
      permissionQueue.append(PermissionPrompt(raw: asked, callId: callId) { continuation.resume(returning: $0) })
    }
  }

  /// Decisions an external agent (MCP) waits for on this project, including
  /// ones asked while no window was open, are shown here like this chat's.
  /// Closing the window releases the prompt without answering it.
  @ObservationIgnored private var externalDecisions: [String: Task<Void, Never>] = [:]
  func showExternalDecisions(_ projectId: String? = nil) {
    guard let project = projectId ?? session.projectId else { return }
    Task { [weak self] in
      guard let listed = try? await CoreHostClient.shared.call("DecisionListRequest", ["project_id": project, "pending_only": true]) else { return }
      for entry in listed["decisions"] as? [[String: Any]] ?? [] {
        guard let self, let id = entry["id"] as? String, entry["state"] as? String == "pending",
              (entry["conversation_id"] as? String)?.hasPrefix("external-") == true,
              self.externalDecisions[id] == nil else { continue }
        self.externalDecisions[id] = Task { @MainActor [weak self] in
          guard let self else { return }
          let answer = await self.approve(entry["asked"] as? [String] ?? [], callId: entry["call_id"] as? String)
          if !Task.isCancelled {
            _ = try? await CoreHostClient.shared.call("DecisionResolveRequest", ["request_id": id, "allow": !answer.isEmpty])
          }
          self.externalDecisions[id] = nil
        }
      }
    }
  }

  func answerPermissions(id: UUID, allow: Bool, selected: Set<String>? = nil) {
    guard let p = permissionPrompt, p.id == id else { return }
    permissionQueue.answer(id, allow: allow, selected: selected)
  }

  /// A window releases its UI subscriptions without cancelling core work.
  @discardableResult func detach() -> Task<Void, Never> {
    opening?.cancel()
    opening = nil
    answer += 1
    let remote = agent
    agent = nil
    let observer = hostObservation
    hostObservation = nil
    return Task {
      if let observer { await CoreHostClient.shared.removeHostObserver(observer.value) }
      await GuideController.shared.detach(from: session)
      await remote?.detach()
      // Both observers are cancelled before releasing a pending UI answer.
      // Their cancellation check prevents this from denying the core request.
      releasePermissions()
    }
  }

  private func releasePermissions() {
    // An external agent's decision stays open for the next window.
    for task in externalDecisions.values { task.cancel() }
    externalDecisions.removeAll()
    permissionQueue.release()
  }

  func cancel() {
    releasePermissions()
    opening?.cancel()
    opening = nil
    answer += 1
    let remote = agent
    stopping = Task {
      await remote?.cancel()
      await CorePreferences.shared.reload()
    }
    busy = false
    canContinue = true
    session.presence.turnEnded(.stopped)
    status = .info(String(localized: "回答を停止しました。受理済みの実行は止まりません（実行の停止は Canvas の「停止」）。"))
  }

  /// Continues work only when the person asks.
  func continueWork() {
    guard ready, let agent else { return }
    items.append(Item(role: "user", text: String(localized: "（止まったところから続けます）")))
    let events = begin()
    let stopping = self.stopping
    Task {
      await stopping?.value
      await CorePreferences.shared.reload()
      await agent.setProvider(provider)
      await agent.continueWork(events: events)
    }
  }

  func retry() {
    guard ready, let agent else { return }
    let events = begin()
    let stopping = self.stopping
    Task {
      await stopping?.value
      await CorePreferences.shared.reload()
      await agent.setProvider(provider)
      await agent.retry(events: events)
    }
  }

  func setRunWake(_ on: Bool) {
    guard let agent else { return }
    runWake = on
    Task {
      do { try await agent.setRunWake(on) } catch {
        runWake = await agent.runWake
        status = .error(error.localizedDescription)
      }
    }
  }

  func compact() {
    guard ready, let agent else { return }
    let events = begin()
    status = .info(String(localized: "会話を圧縮しています…"))
    let stopping = self.stopping
    Task {
      await stopping?.value
      await CorePreferences.shared.reload()
      await agent.setProvider(provider)
      await agent.compact(events: events)
    }
  }

  /// An answer begins; what it reports goes to the returned closure.
  private func begin() -> @Sendable (AgentEvent) -> Void {
    answer += 1
    turnAccepted = false
    modelBinding = nil
    choices = []
    offered = []
    GuideController.shared.chatTurnBegan(self)
    interrupted = false
    interruptedOperation = nil
    busy = true
    failed = false
    usageLimited = false
    contextFull = false
    canContinue = false
    status = nil
    session.presence.name = { [weak session] k in session?.nodeData(k).title ?? k }
    session.presence.turnStarted()
    thoughts.turnStarted()
    let number = answer
    return { [weak self] e in Task { @MainActor in self?.handle(e, of: number) } }
  }

  /// The tsugumi on the canvas follows what the Agent looks at and runs.
  private func showOnCanvas(tool: String, arguments: String, bird: AgentPresence? = nil) {
    let bird = bird ?? session.presence
    // What was written is not on the screen once it runs.
    if tool == "run" {
      let now = Date()
      for p in session.presences { p.running(now: now) }
    }
    switch PresenceEvents.look(tool: tool, arguments: arguments) {
    case .visit(let p)?: if session.instance(key(p)) != nil { bird.enqueue(.visit(key(p))) }
    case .run(let p)?: if session.instance(key(p)) != nil { bird.enqueue(.run(key(p))) }
    case nil: break
    }
  }

  /// A delegate call: its helpers' birds come out, each with a row here.
  private func startHelpers(_ arguments: String) {
    guard let v = try? JSONValue.parse(arguments), let tasks = v["tasks"]?.array else { return }
    let list = tasks.compactMap { t -> (name: String, cards: [String])? in
      guard let n = t["name"]?.string else { return nil }
      return (n, t["cards"]?.array?.compactMap(\.string) ?? [])
    }
    session.startHelpers(list)

  }

  /// What a helper does: its bird and its row.
  private func handleHelper(_ name: String, _ e: AgentEvent) {
    let bird = session.helperPresence(name)

    switch e {
    case .toolInput(let index, let tool, let delta):
      bird.toolInput(index: index, tool: tool, delta: delta)
    case .text:
      bird.doing(String(localized: "考えています"))
    case .toolStarted(_, let tool, let args):
      bird.doing(PresenceEvents.activity(tool: tool))
      showOnCanvas(tool: tool, arguments: args, bird: bird)
    case .toolFinished(_, let tool, let ok, _):
      if PresenceEvents.writesSources(tool: tool) { bird.toolInputEnded(ok: ok) }
    case .finished:
      bird.turnEnded(.done)
    case .cancelled:
      bird.turnEnded(.stopped)
    case .error:
      bird.turnEnded(.failed)
    default:
      break
    }
  }

  /// The answer the chat shows. One stopped or left behind may still be ending:
  /// its text and its end are no longer this chat's (it goes on with the newer
  /// one, which would be shown as stopped). What its tools did still counts.
  @ObservationIgnored private(set) var answer = 0
  @ObservationIgnored private var contentRevision = 0
  @ObservationIgnored private var turnAccepted = false

  private func endFailedOrCancelledTurn(_ outcome: AgentPresence.Outcome) {
    loading = false
    GuideController.shared.chatTurnEnded(self, reply: lastReply)
    busy = false
    session.presence.turnEnded(outcome)
    refreshAfterTurn()
  }

  func handle(_ e: AgentEvent, of number: Int) {
    guard number == answer else { return }
    switch e {
    case .presentation(let rows):
      contentRevision += 1
      displayedId = currentId
      loading = false
      items = rows.map(Self.presentedItem)
    case .presentationPatch(let count, let rows):
      contentRevision += 1
      displayedId = currentId
      loading = false
      if items.count > count { items.removeLast(items.count - count) }
      for (index, row) in rows {
        let item = Self.presentedItem(row)
        if index == items.count { items.append(item) }
        else if index < items.count { items[index] = item }
      }
    case .modelAccepted:
      turnAccepted = true
      guard let agent else { return }
      Task {
        let binding = await agent.modelBinding
        guard number == answer, self.agent === agent else { return }
        modelBinding = binding
      }
    case .text:
      session.presence.doing(String(localized: "考えています"))
    case .helperStarted(let task):
      startHelpers("{\"tasks\":[" + task + "]}")
    case .helper(let name, let event):
      handleHelper(name, event)
    case .toolInput(let index, let tool, let delta):
      session.presence.toolInput(index: index, tool: tool, delta: delta)
    case .toolStarted(_, "guide_show", let args):
      // The bird flies and speaks; the chat keeps the choices under the answer.
      let shown = GuideAction.parse(args)
      choices = shown.choices
      offered = shown.actions
      // The bird flies for it: in demo mode, and outside it to show where a
      // feature the user asked about is (the rules keep it to that).
      GuideController.shared.chatShow(self, arguments: args)
      if shown.endTour { demoMode = false }
    case .toolFinished(_, "guide_show", _, _):
      break
    case .toolStarted(_, let name, let args):
      if name == "delegate" { startHelpers(args) }
      session.presence.doing(PresenceEvents.activity(tool: name))
      showOnCanvas(tool: name, arguments: args)
    case .toolFinished(_, let name, let ok, _):
      if PresenceEvents.writesSources(tool: name) { session.presence.toolInputEnded(ok: ok) }
    case .compacting:
      // The next reply waits for it (over a minute with a long conversation).
      status = .info(String(localized: "会話を圧縮しています…"))
    case .compacted:
      // Earlier messages were summarized for the model; the whole text stays
      // in the conversation, so nothing is announced.
      status = nil
    case .retrying(let s):
      // The reply is asked again from its beginning.
      session.presence.toolInputEnded(ok: false)
      status = .info(String(localized: "再試行中: \(s)"))
    case .discardText:
      // The reply is asked again: what it had streamed goes.
      session.presence.toolInputEnded(ok: false)
    case .cancelled:
      canContinue = true
      notes = []
      failed = false
      usageLimited = false
      contextFull = false
      status = .info(String(localized: "回答を停止しました（Workflow の実行は止めていません）。"))
      endFailedOrCancelledTurn(.stopped)
    case .error(let message, let code):
      failed = true
      usageLimited = code == "subscription_sharing_usage_limit_exceeded"
      contextFull = code == "context_full"
      status = .error(usageLimited ? String(localized: "Usage limit reached: ChatGPT の設定で、プランかこのアプリの利用上限を確かめてください。")
        : contextFull ? String(localized: "この会話はモデルの文脈に収まらなくなりました。新しい会話を始めてください（この会話は一覧に残ります）。")
        : ChatGPTError.localizedMessage(message, code: code))
      endFailedOrCancelledTurn(.failed)
    case .interrupted:
      busy = false
      session.presence.turnEnded(.stopped)
      refreshAfterTurn()
    case .finished:
      if failed || canContinue {
        refreshAfterTurn()
        return
      }
      GuideController.shared.chatTurnEnded(self, reply: lastReply)
      busy = false
      // A note of this turn (a retry, the compaction) is no longer current.
      status = nil
      session.presence.turnEnded()
      refreshAfterTurn()
      flushNotes()

    }
  }

  private func refreshAfterTurn() {
    // A rejected send has no replacement in the host; keep the typed message.
    guard turnAccepted else { return }
    guard let agent else { return }
    let number = answer, revision = contentRevision
    Task {
      do {
        try await agent.refresh()
        let conversation = await agent.conversation
        guard number == answer, self.agent === agent else { return }
        await adoptInterruption(agent)
        guard number == answer, self.agent === agent else { return }
        if revision == contentRevision { load(conversation) }
        usage = conversation.usage
        modelBinding = await agent.modelBinding
        refreshSessions()
      } catch {
        guard number == answer, self.agent === agent else { return }
        status = .error(error.localizedDescription)
      }
    }
  }

}

@MainActor
enum AgentSettings {
  static func selected(_ value: Tsugumi_Service_ProviderSelectionT) -> ProviderConfig {
    var config = config(for: value.providerId ?? "anthropic")
    config.model = value.model ?? ""
    config.purpose = value.purpose
    return config
  }

  static func guide() async -> ProviderConfig {
    do { return selected(try await CoreHostClient.shared.modelSelection("guide")) }
    catch {
      var config = current()
      config.purpose = "guide"
      return config
    }
  }

  /// The connection chosen in Settings > API ("anthropic", "openai", "chatgpt" or "fixture").
  static var provider: String { CorePreferences.shared.string(forKey: "agent.provider") ?? "anthropic" }

  static func current() -> ProviderConfig { config(for: provider) }

  /// The connection of the chat's Agent and its helpers: with the effort and
  /// the Fast mode chosen in the model menu. The guide, the summaries and the
  /// checks use `current()`, without them.
  static func chat() -> ProviderConfig {
    let d = CorePreferences.shared
    return current().choosing(effort: d.string(forKey: effortKey) ?? "", fastModel: d.string(forKey: fastModelKey) ?? "")
  }

  /// The model menu's effort ("" or none: the model's default), for every model that takes it.
  static let effortKey = "agent.effort"
  /// The one model Fast mode was turned on for.
  static let fastModelKey = "agent.fastModel"

  /// A connection with its chosen model (each keeps its own).
  static func config(for provider: String) -> ProviderConfig {
    let d = CorePreferences.shared
    switch provider {
    case "fixture":
      return .fixture
    case "chatgpt":
      var c = ProviderConfig.chatGPT
      if let m = d.string(forKey: "agent.model.chatgpt"), !m.isEmpty { c.model = m }
      return c
    case "openai":
      var c = ProviderConfig.openAI
      if let m = d.string(forKey: "agent.model.openai"), !m.isEmpty { c.model = m }
      return c
    default:
      var c = ProviderConfig.anthropic
      if let m = d.string(forKey: "agent.model"), !m.isEmpty { c.model = m }
      return c
    }
  }

  /// The chat's Agent may search the web through the provider (Settings > API;
  /// on until the user turns it off: its queries leave for a search service).
  static let webSearchKey = "agent.webSearch"

  /// Where a connection keeps its chosen model.
  static func modelKey(_ provider: String) -> String {
    provider == "chatgpt" ? "agent.model.chatgpt" : provider == "openai" ? "agent.model.openai" : "agent.model"
  }

}
