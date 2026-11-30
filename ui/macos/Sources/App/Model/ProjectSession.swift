import TsugumiViewPresentation
import TsugumiAgentClient
import FlatBuffers
import Foundation
import Observation
import TsugumiLauncher
import TsugumiRPC

/// One open project: shared by every window showing it. Owns the RPC
/// connection, the confirmed document (from tsugumid), the local draft with
/// undo/redo, run progress, displays and logs.
@MainActor
@Observable
final class ProjectSession {
  var projectTrust: Int?
  var trustedFolder = ""
  /// Derived layout remains a read-only host query.
  var prepareLayout: (String, String, [String: String]) async throws -> String = {
    try await CoreHostClient.shared.completeLayout(project: $0, layout: $1, definitions: $2)
  }
  var referenceIdProvider: ((String, String, [String]) async throws -> String)?
  var cardIdProvider: ((String, String) async throws -> String)?
  let identity: ProjectIdentity
  let environments: EnvironmentManager
  let viewId: UUID

  // Connection
  var environment: EnvironmentState = .stopped
  var connected = false
  /// The project's terminal tabs and their shells (Workbench/ProjectTerminal.swift).
  let terminals: ProjectTerminals
  /// Closed for good (close): it will not connect again.
  var closed = false
  var connectionMessage: String?
  /// Hostd is restarting the environment to share attached folders: the view
  /// keeps the project and the chat and shows the restart as a status.
  var restartingEnvironment = false
  @ObservationIgnored var client: RPCClient?
  @ObservationIgnored var subscription: String?
  @ObservationIgnored var lastSeq: UInt64 = 0
  @ObservationIgnored var listenTask: Task<Void, Never>?
  /// The one reconnection in progress (a gap and a lost connection reported
  /// together start it once).
  @ObservationIgnored var reconnectTask: Task<Void, Never>?
  @ObservationIgnored var attachmentTask: Task<[(folder: String, resource: String)], Error>?
  @ObservationIgnored var attachmentID: UUID?
  @ObservationIgnored var observerToken: UUID?
  var projectId: String?

  // Confirmed document (owned by core)
  var rev: UInt64 = 0
  var executionRev: UInt64 = 0
  var confirmedProject: JSONValue = .object([])
  var confirmedLayout: JSONValue = .object([])
  var confirmedDefinitions: [String: JSONValue] = [:]
  var confirmedDefinitionMeta: [String: JSONValue] = [:]
  /// The Agent on the canvas: what it reads, writes and threads.
  let presence = AgentPresence()
  /// The helpers' birds while the Agent has work delegated (one per helper),
  /// and which helper owns which root-level Card.
  var helperPresences: [AgentPresence] = []
  var cardHelper: [String: String] = [:]
  /// Externals by folder ("externals/<name>/", nested "…/externals/<name>/").
  var externals: [String: ExternalProject] = [:]
  /// Bytes of the files the core carries: nested projects' documents and the
  /// canvas notes (notes/<id>.md).
  @ObservationIgnored var sourceDocuments: [String: [UInt8]] = [:]
  /// The confirmed layout.bin; confirmedLayout is its view with the notes.
  @ObservationIgnored var confirmedLayoutBytes: [UInt8] = []
  var sources: [String: (hash: String, size: UInt64)] = [:]
  var resolution: [CardKey: ResolvedCard] = [:]
  var diagnostics: [Diagnostic] = []
  var executionServices: [Tsugumi_RPC_ExecutionServiceT] = []

  // Draft: edits not saved yet. Every edit is saved at once (`edit`), so the
  // draft holds only what is on its way to the core, or what could not be
  // saved (a run in progress, a lost connection).
  var project: JSONValue = .object([])
  var layout: JSONValue = .object([])
  var undoStack: [UndoEntry] = []
  var redoStack: [UndoEntry] = []
  var saveError: String?
  /// Last user-facing problem of an action (run refused, import failed, ...).
  var cacheUsage: Tsugumi_RPC_ProjectCacheUsageResultT?
  var notice: WorkbenchNotice?
  /// The Draft being written on the canvas (geometry opens its Card up).
  var inlineDraft: InlineDraft?
  @ObservationIgnored var draftFinishTask: Task<CardKey?, Never>?
  var hasUnsavedEdits: Bool {
    dirty || draftFinishTask != nil || inlineDraft.map { $0.content != $0.initialContent } == true
  }

  @ObservationIgnored let documentRevisions = DocumentRevisions()
  @ObservationIgnored var operationTask: Task<Tsugumi_RPC_SaveResultT, Error>?
  var operateProject: (Tsugumi_Host_ProjectOperateRequestT) async throws -> Tsugumi_RPC_SaveResultT = {
    try await CoreHostClient.shared.operateProject($0)
  }
  var submittedOperations = 0
  var dirty: Bool { submittedOperations > 0 }
  var syncState: SyncState {
    if !connected { return .offline }
    if let e = saveError { return .failed(e) }
    return dirty ? .saving : .saved
  }

  // View state saved with ViewSave: the active tab's scope and selection.
  private(set) var initialScope: [String] = []
  private(set) var initialSelection: Set<CardKey> = []
  var cameras: [CardKey: (x: Double, y: Double, zoom: Double)] = [:]
  /// A scope's camera, read without observing it: the canvas lays itself out
  /// with it and follows its moves by a transform (CanvasPan), instead of
  /// drawing every Card again at every move.
  func cameraUnobserved(_ k: CardKey) -> (x: Double, y: Double, zoom: Double)? { _cameras[k] }
  @ObservationIgnored private var viewRev: UInt64 = 0
  @ObservationIgnored private var viewSaveTask: Task<Void, Never>?

  // Versions (git): the graph as last read, and whether this project is new
  // (made or copied by the app), so it becomes a repository when it connects.
  var versionComments: [String: [Tsugumi_RPC_VersionCommentT]] = [:]
  var versionGraphRevision = 0
  var versionGraph: Tsugumi_RPC_VersionGraphT?
  /// A version's Cards and wires (a commit never changes: read once).
  var versionCanvases: [String: Tsugumi_Host_VersionCanvasT] = [:]
  var versionNoteBusy: Set<String> = []
  var versionNoteErrors: [String: String] = [:]
  var versionNotes: [String: String] = [:]
  var versionNoteRequests: [String: UUID] = [:]
  @ObservationIgnored var makeRepositoryOnConnect = false

  // Runs
  var stopRunId: String?
  var stopError: String?
  var stopRequested: Bool { stopRunId != nil }
  var canStopRun: Bool { runActive && !stopRequested && runStatus?.state != .cancelling }
  /// Every Card of the run that is under way only waits (for a worker slot or its Nix store).
  var runOnlyWaits: Bool {
    let live = cardStates.values.filter { $0.state == .running || $0.state == .preparing }
    return !live.isEmpty && live.allSatisfy { ExecutionActivityText($0)?.waiting == true }
  }
  var runStatus: Tsugumi_RPC_RunStatusT? {
    didSet {
      if oldValue?.runId != currentRunId {
        runBatches = [:]
        cardStates = [:]
        timeline = []
      }
      if oldValue?.runId != currentRunId || !runActive || runStatus?.state == .cancelling {
        stopError = nil
      }
      if stopRunId != currentRunId || !runActive || runStatus?.state == .cancelling {
        stopRunId = nil
      }
    }
  }
  var cardStates: [CardKey: CardRunState] = [:]
  let cardViews = CardViewPresentation()
  @ObservationIgnored var viewEventsTask: Task<Void, Never>?
  var lastFinished: Date?
  var remoteHistoryRevision = 0
  private(set) var recordingRevision = 0
  var batchHistoryRevision = 0
  var runBatches: [CardKey: Tsugumi_RPC_RunBatchT] = [:]
  /// Invocations of the current (or last) run, for the timeline.
  var timeline: [TimelineEntry] = []
  var runActive: Bool {
    guard let s = runStatus?.state else { return false }
    return [.queued, .preparing, .running, .cancelling].contains(s)
  }
  var currentRunId: String? { runStatus?.runId }
  /// Mac clock minus core clock (ms), estimated from event timestamps: the
  /// smallest difference seen (an event is never received before it happened).
  var coreClockOffset: Int64?
  /// The core clock now (ms since 1970), for elapsed times of a running run.
  func coreNow() -> Int64 { Int64(Date().timeIntervalSince1970 * 1000) - (coreClockOffset ?? 0) }
  private func sampleClock(_ coreMs: Int64?) {
    guard let coreMs else { return }
    let d = Int64(Date().timeIntervalSince1970 * 1000) - coreMs
    if coreClockOffset == nil || d < coreClockOffset! { coreClockOffset = d }
  }
  @ObservationIgnored var logListeners: [UUID: (Tsugumi_RPC_LogAvailableT?) -> Void] = [:]

  func subscribeLogs(_ listener: @escaping (Tsugumi_RPC_LogAvailableT?) -> Void) -> () -> Void {
    let id = UUID()
    logListeners[id] = listener
    return { [weak self] in self?.logListeners.removeValue(forKey: id) }
  }

  init(identity: ProjectIdentity, environments: EnvironmentManager) {
    self.identity = identity
    self.environments = environments
    terminals = ProjectTerminals(identity: identity) { [environments] identity, rows, cols in
      try await environments.openTerminal(identity, rows: rows, cols: cols)
    }
    // A stable view id per project and machine keeps camera/selection across launches.
    let keyName = "view.\(identity.id)"
    if let s = UserDefaults.standard.string(forKey: keyName), let id = UUID(uuidString: s) {
      viewId = id
    } else {
      viewId = UUID()
      UserDefaults.standard.set(viewId.uuidString, forKey: keyName)
    }
  }

  // MARK: - Connection

  @ObservationIgnored var startTask: Task<Void, Never>?

  func refreshCacheUsage() async {
    guard let rpc else { return }
    do {
      let request = Tsugumi_Host_HostRuntimeRequestT(); request.action = .command; request.command = "cache-usage"
      let _: Tsugumi_Host_HostRuntimeT = try await CoreHostClient.shared.hostCall(.hostruntimerequest, request)
      let usage = try await rpc.cacheUsage()
      cacheUsage = usage
    } catch { /* A failed measurement never interrupts execution. */ }
  }

  /// A tsugumid to use instead of starting the environment (tests).
  @ObservationIgnored var endpointOverride: Endpoint?
  /// The last connection failed before the project could be read (tsugumid was not reached), not while reading it.
  var connectionFailed = false

  /// How many notifications the UI has taken in, and in how many batches (UI script `state`).
  private(set) var notificationCount = 0
  var notificationBatches = 0

  /// False when the state cannot be trusted any more (the caller stops).
  @discardableResult
  func handle(_ e: NotificationEvent) async -> Bool {
    notificationCount += 1
    guard e.subscriptionId == subscription else { return true }  // stale subscription
    if e.seq != lastSeq + 1 {
      // A gap means we cannot trust our state: open again.
      reconnect()
      return false
    }
    lastSeq = e.seq
    switch e.payload.type {
    case .docpatched:
      if let d = (e.payload.value as? Tsugumi_RPC_DocPatchedT)?.delta { applyDelta(d) }
    case .versionrunrecorded:
      versionGraphRevision += 1
    case .runevent:
      if let r = e.payload.value as? Tsugumi_RPC_RunEventT { applyRunEvent(r) }
    case .viewopened, .viewrecipientchanged, .viewclosed, .displayupdated, .viewpicturerecorded:
      applyViewNotification(e.payload)
    case .runcategorydeleteresult:
      if let deleted = e.payload.value as? Tsugumi_RPC_RunCategoryDeleteResultT, deleted.category == .views {
        cardViews.removePictures { $0 == deleted.runId }
      }
      recordingRevision += 1
    case .logavailable:
      if let log = e.payload.value as? Tsugumi_RPC_LogAvailableT {
        for listener in logListeners.values { listener(log) }
      }
    default:
      break
    }
    return true
  }

  func applyHostViewEvent(_ event: HostViewEvent) {
    guard !closed, connected, let project = projectId else { return }
    switch event {
    case .connected:
      for opening in cardViews.openings {
        Task { await reportView(opening, project: project) }
      }
    case .command(let command):
      guard command.project == project, cardViews.openings.contains(where: { $0.id == command.session }) else { return }
      Task {
        let png: Data?
        do {
          switch command.action {
          case .snapshot:
            png = try await cardViews.snapshot(session: command.session)
          case .input(let input):
            let event: CardViewInput
            switch input {
            case let .pointer(kind, x, y, buttons, wheelX, wheelY, modifiers):
              event = .pointer(kind: kind, x: x, y: y, buttons: buttons, wheelX: wheelX, wheelY: wheelY, modifiers: modifiers)
            case let .key(kind, code, modifiers):
              event = .key(kind: kind, code: code, modifiers: modifiers)
            case let .text(text):
              event = .text(text)
            case let .gamepad(pad, kind, buttons, lx, ly, rx, ry, lt, rt):
              event = .gamepad(pad: pad, kind: kind, buttons: buttons, lx: lx, ly: ly, rx: rx, ry: ry, lt: lt, rt: rt)
            }
            try await cardViews.sendInput(event, session: command.session)
            png = nil
          }
        } catch {
          try? await CoreHostClient.shared.completeViewCommand(command, error: error.localizedDescription)
          return
        }
        try? await CoreHostClient.shared.completeViewCommand(command, png: png)
      }
    }
  }

  /// This window stops showing the project's views. Their sessions stay open
  /// for the Cards and the other UIs; only a Card closes a session.
  func releaseCardViews() {
    let released = cardViews.closeAll()
    guard endpointOverride == nil, let projectId else { return }
    for opening in released { Task { await reportView(opening, project: projectId, closed: true) } }
  }

  private func reportView(_ opening: CardViewOpening, project: String, closed: Bool = false) async {
    let window = Tsugumi_Host_ViewWindowT()
    window.session = opening.id.uuidString.lowercased()
    window.card.segments = opening.card.map(Optional.some)
    window.name = opening.name; window.type = opening.type; window.mode = opening.mode.rawValue
    window.width = opening.width; window.height = opening.height; window.flags = opening.flags
    let host = CoreHostClient.shared
    if !closed && !cardViews.openings.contains(where: { $0.id == opening.id }) { return }
    try? await host.reportView(project: project, window: window, closed: closed)
    if !closed && !cardViews.openings.contains(where: { $0.id == opening.id }) {
      // A close can race connection establishment. Withdraw the registration
      // after it settled, even if the initial close reached hostd first.
      try? await host.reportView(project: project, window: window, closed: true)
    }
  }

  func applyViewNotification(_ payload: Tsugumi_RPC_NotificationPayloadUnion) {
    guard let client, let subscription else { return }
    switch payload.type {
    case .viewopened:
      guard let u = payload.value as? Tsugumi_RPC_ViewOpenedT,
            let id = UUID(uuidString: u.session), let mode = CardViewMode(rawValue: u.mode) else { return }
      let opening = CardViewOpening(id: id, card: u.card.path, name: u.name, type: u.type,
                                    mode: mode, width: u.width, height: u.height, flags: u.flags)
      let hostProject = endpointOverride == nil ? projectId : nil
      let files = CardViewFiles { session, offset in
        let page = try await client.readCardView(session: session, offset: offset)
        return CardViewFilePage(bytes: Data(page.bytes), eof: page.eof == true, nextOffset: page.nextOffset)
      }
      cardViews.open(opening, files: files, send: { to, bytes in
        try await client.sendView(session: id, to: to, bytes: bytes)
      })
      if let hostProject { Task { await reportView(opening, project: hostProject) } }
    case .viewrecipientchanged:
      guard let recipient = payload.value as? Tsugumi_RPC_ViewRecipientChangedT,
            let session = UUID(uuidString: recipient.session) else { return }
      cardViews.setRecipient(recipient.path, registered: recipient.registered, session: session)
    case .viewclosed:
      guard let closed = payload.value as? Tsugumi_RPC_ViewClosedT,
            let id = UUID(uuidString: closed.session),
            let opening = cardViews.openings.first(where: { $0.id == id }) else { return }
      let hostProject = endpointOverride == nil ? projectId : nil
      if closed.freeze {
        // The run ended: its view stays in place as a picture of its last state.
        let run = currentRunId
        Task {
          if let hostProject { await reportView(opening, project: hostProject, closed: true) }
          guard let png = await cardViews.freeze(id, run: run) else { return }
          pictureRun = run
          if closed.record { try? await client.sendViewPicture(subscription: subscription, session: id, png: png) }
        }
      } else {
        cardViews.sessionClosed(id)
        if let hostProject { Task { await reportView(opening, project: hostProject, closed: true) } }
      }
    case .viewpicturerecorded:
      // A view this UI could not capture gets the picture another UI took.
      guard let recorded = payload.value as? Tsugumi_RPC_ViewPictureRecordedT,
            recorded.runId == currentRunId,
            let id = UUID(uuidString: recorded.session), !cardViews.isPicture(id) else { return }
      let run = recorded.runId
      if pictureRun == nil { pictureRun = run }
      Task {
        guard let pictures = try? await client.runViewPictures(runId: run),
              let picture = pictures.first(where: { $0.session == recorded.session }) else { return }
        await showRecordedPicture(picture, run: run, client: client)
      }
    case .displayupdated:
      guard let d = (payload.value as? Tsugumi_RPC_DisplayUpdatedT)?.display,
            let id = UUID(uuidString: d.session) else { return }
      let size = UInt32(d.bytes.count)
      cardViews.receive(id, bytes: Data(d.bytes)) { [credit = d.creditId] in
        guard let credit else { return }
        Task { try? await client.returnViewCredit(subscription: subscription, session: id,
                                                  bytes: size, creditId: credit) }
      }
    default:
      break
    }
  }

  // MARK: - Applying core state

  /// Adopt an opened host project before accepting operations from a client.
  func receiveProjectSnapshot(_ snapshot: Tsugumi_RPC_ProjectSnapshotT, projectId: String) {
    versionGraphRevision += 1
    self.projectId = projectId
    apply(snapshot: snapshot)
    setConnected(true)
  }

  private func apply(snapshot s: Tsugumi_RPC_ProjectSnapshotT) {
    rev = s.rev ?? 0
    documentRevisions.reset(rev)
    executionRev = s.executionRev ?? 0
    executionServices = s.executionServices.compactMap { $0 }
    confirmedProject = s.project.fileValue
    confirmedLayoutBytes = s.layout
    confirmedDefinitions = [:]
    confirmedDefinitionMeta = [:]
    for d in s.definitions.compactMap({ $0 }) {
      confirmedDefinitions[d.id] = d.card.fileValue
      confirmedDefinitionMeta[d.id] = Documents.cardNotes(readme: d.readme, comments: d.comments?.fileValue)
    }
    sources = [:]
    sourceDocuments = [:]
    externals = [:]
    derivedLayouts = [:]
    for task in layoutTasks.values { task.cancel() }
    layoutTasks = [:]
    applySources(s.sources.compactMap { $0 }, removed: [])
    confirmedLayout = layout(at: "")
    refreshDerivedLayout()
    applyResolution(s.resolution.compactMap { $0 }, s.diagnostics.compactMap { $0 })
    runStatus = s.run
    viewRev = s.viewRev ?? 0
    if let v = ClientViewState(bytes: s.view) {
      initialScope = v.scope
      for cam in v.cameras where cam.valid { cameras[key(cam.scope)] = (cam.x, cam.y, cam.zoom) }
      initialSelection = Set(v.selected_cards.map { key($0) })
    }
    project = confirmedProject
    layout = confirmedLayout
    documentRevisions.drain { delta in applyOrderedDelta(delta) }
  }

  /// What a Card's invocation says about the Card, from a notification or from the run's record.
  private func noteInvocation(_ inv: Tsugumi_RPC_InvocationSummaryT) {
    let k = key(inv.card.path)
    let prev = cardStates[k]
    let n = inv.invocation ?? 0
    if prev == nil || prev!.invocation <= n {
      var next = CardRunState(state: inv.state, invocation: n, failure: inv.failure?.plainText)
      next.notStarted = inv.failure?.notStartedText
      next.executionState = inv.executionState
      next.executionService = inv.executionService
      next.executionActivity = inv.executionActivity
      next.executionActivityDetail = inv.executionActivityDetail
      next.executionLastActivity = inv.executionLastActivity
      next.cpuMs = inv.cpuMs
      next.lastOutputAt = inv.lastOutputAt
      if (inv.state == .running || inv.state == .preparing) && inv.transferDirection?.isEmpty == false && inv.transferDone < inv.transferTotal {
        next.transfer = String(localized: "ファイル転送: \(inv.transferName ?? "") (\(inv.transferDone)/\(inv.transferTotal) bytes)")
      }
      // Each notification carries the invocation's stages so far.
      next.stages = inv.stages.compactMap { $0 }.compactMap { t in
        Stage(phase: t.phase).map { StageRecord(stage: $0, outcome: t.outcome, start: t.start, end: t.end) }
      }
      next.cached = inv.buildCached == true
      next.workerReused = inv.workerReused == true
      next.sent = Set(inv.outputsSent.compactMap { $0 })
      next.sentInRun = (prev?.sentInRun ?? []).union(next.sent)
      next.startedAt = inv.startedAt
      next.endedAt = inv.endedAt
      cardStates[k] = next
    }
  }

  private func noteBatch(_ batch: Tsugumi_RPC_RunBatchT) {
    let card = key(batch.card.path)
    if let current = runBatches[card] {
      guard batch.activation > current.activation ||
        (batch.activation == current.activation && (!current.complete || batch.complete)) else { return }
    }
    runBatches[card] = batch
  }

  func executionBatch(_ card: CardKey) -> Tsugumi_RPC_RunBatchT? {
    guard let batch = runBatches[card], currentRunId != nil, runStatus?.executionRev == executionRev, !dirty else { return nil }
    return batch
  }

  // The state the Canvas shows is presentation: each UI derives it from run
  // notifications (execution-list batches) rather than asking hostd.
  func canvasCardState(_ card: CardKey) -> Tsugumi_Data_CardState? {
    if let batch = executionBatch(card), batch.executionList {
      if runStatus?.state == .cancelled, !batch.complete || batch.failed { return .cancelled }
      return batch.complete ? (batch.failed ? .failed : .succeeded) : .running
    }
    return cardStates[card]?.state
  }

  func executionWire(_ card: CardKey, _ port: String, output: Bool = true) -> (executionList: Bool, count: UInt32?) {
    if output, kind(card) == .subgraph, let inner = boundarySource(card, output: port) {
      return executionWire(inner.0, inner.1)
    }
    let batch = output ? executionBatch(card) : nil
    if let emitted = batch?.outputs.compactMap({ $0 }).first(where: { $0.port == port }) {
      return (emitted.executionList, emitted.executionList ? emitted.count : nil)
    }
    return (batch?.executionList == true && kind(card) != .collect, nil)
  }

  /// The Cards of the last run, for a project just opened: their notifications were sent before it was.
  func restoreCardStates(_ c: RPCClient) async {
    guard let run = runStatus?.runId, let page = try? await c.latestInvocations(runId: run),
      runStatus?.runId == run  // a run started meanwhile has its own states
    else { return }
    for inv in page.records.compactMap({ $0 }) { noteInvocation(inv) }
    for batch in page.batches.compactMap({ $0 }) { noteBatch(batch) }
    if !runActive { await showRunPictures(run) }
  }

  /// The run whose view pictures stand in the views' places.
  @ObservationIgnored var pictureRun: String?

  /// Shows the pictures `runId` kept of its views in their places instead of
  /// another run's. Live views stay, and keep the place of their pictures.
  func showRunPictures(_ runId: String?) async {
    pictureRun = runId
    cardViews.removePictures { $0 != runId }
    guard let client, let runId, let pictures = try? await client.runViewPictures(runId: runId) else { return }
    for picture in pictures { await showRecordedPicture(picture, run: runId, client: client) }
  }

  private func showRecordedPicture(_ picture: Tsugumi_RPC_RunViewPictureT, run: String, client: RPCClient) async {
    guard pictureRun == run, let id = UUID(uuidString: picture.session), !cardViews.isPicture(id),
          let png = try? await client.readRunViewPicture(runId: run, session: picture.session),
          pictureRun == run, self.client === client else { return }
    let opening = CardViewOpening(id: id, card: picture.card.path, name: picture.name, type: "picture",
                                  mode: CardViewMode(rawValue: picture.mode) ?? .panel,
                                  width: picture.width, height: picture.height)
    cardViews.showPicture(opening, png: png, run: run)
  }

  func applyRunEvent(_ e: Tsugumi_RPC_RunEventT) {
    guard let v = e.value else { return }
    switch v.type {
    case .runacceptedevent:
      for bird in presences { bird.running() }
      if let s = (v.value as? Tsugumi_RPC_RunAcceptedEventT)?.status, currentRunId != s.runId {
        runStatus = s
        sampleClock(s.acceptedAt)
      }
    case .runstatuschanged:
      if let s = (v.value as? Tsugumi_RPC_RunStatusChangedT)?.status, s.runId == runStatus?.runId || runStatus == nil {
        runStatus = s
      }
    case .runcardchanged:
      if let inv = (v.value as? Tsugumi_RPC_RunCardChangedT)?.invocation {
        if inv.batchActivation != nil {
          batchHistoryRevision += 1
          guard e.runId == currentRunId else { break }
        }
        if inv.executionState != .unspecified {
          remoteHistoryRevision += 1
          for listener in logListeners.values { listener(nil) }
          // Recovery also publishes events for runs already in history.
          guard e.runId == currentRunId else { break }
        }
        noteInvocation(inv)
        sampleClock(inv.endedAt ?? (inv.state == .running ? inv.stages.last??.start : nil))
        recordTimeline(key(inv.card.path), inv)
      }
    case .runbatchchanged:
      if let batch = (v.value as? Tsugumi_RPC_RunBatchChangedT)?.batch {
        batchHistoryRevision += 1
        if e.runId == currentRunId { noteBatch(batch) }
      }
    case .runfinished:
      if let s = (v.value as? Tsugumi_RPC_RunFinishedT)?.summary.status { runStatus = s }
      lastFinished = Date()
    default:
      break
    }
  }

  private func recordTimeline(_ k: CardKey, _ inv: Tsugumi_RPC_InvocationSummaryT) {
    let n = inv.invocation ?? 0
    let stages = TimelineEntry.stages(inv.stages)
    if let i = timeline.firstIndex(where: { $0.card == k && $0.invocation == n }) {
      timeline[i].state = inv.state
      timeline[i].startedAt = inv.startedAt ?? timeline[i].startedAt
      timeline[i].endedAt = inv.endedAt ?? timeline[i].endedAt
      if !stages.isEmpty { timeline[i].stages = stages }
    } else {
      timeline.append(TimelineEntry(card: k, invocation: n, state: inv.state, startedAt: inv.startedAt, endedAt: inv.endedAt,
                                    stages: stages))
    }
  }

  // MARK: - Editing (draft, undo/redo)

  /// Applies an edit and saves it at once. One call is one step of undo. The
  /// change is computed when its turn comes, from the document the earlier
  /// actions left: a quick second edit of the same value is not a conflict.
  func edit(_ change: @escaping (ProjectSession) -> Void) {
    let task = submitOperation(.projectedits, body: { self.mutation(change) })
    Task { @MainActor in
      do { _ = try await task.value }
      catch { notice = .error(error.localizedDescription) }
    }
  }

  @ObservationIgnored var commandEdits: [Tsugumi_Host_ProjectEditT]?

  func jsonEdit(_ file: String, old: JSONValue?, new: JSONValue?) -> Tsugumi_Host_ProjectEditT {
    let value = Tsugumi_Host_ProjectJSONEditT()
    value.filePath = file
    value.oldValue = Tsugumi_Host_ProjectValueT(); value.oldValue.present = old != nil; value.oldValue.json = old?.serialized()
    value.newValue = Tsugumi_Host_ProjectValueT(); value.newValue.present = new != nil; value.newValue.json = new?.serialized()
    let edit = Tsugumi_Host_ProjectEditT()
    edit.value = Tsugumi_Host_ProjectEditValueUnion(value, type: .projectjsonedit)
    return edit
  }

  private func editJSON(_ file: String, old: JSONValue?, new: JSONValue?) {
    guard old != new else { return }
    let edit = jsonEdit(file, old: old, new: new)
    if commandEdits != nil { commandEdits!.append(edit) }
    else { queueFields { [edit] } }
  }

  /// Edits of a Card's notes: its README.md (as a JSON string) and _comments.json.
  func notesEdits(_ dir: String, old: JSONValue?, new: JSONValue?) -> [Tsugumi_Host_ProjectEditT] {
    let was = Documents.splitCardNotes(old), now = Documents.splitCardNotes(new)
    var edits: [Tsugumi_Host_ProjectEditT] = []
    if was.readme != now.readme {
      edits.append(jsonEdit(dir + "README.md", old: was.readme.map { .string($0) }, new: now.readme.map { .string($0) }))
    }
    if was.comments != now.comments { edits.append(jsonEdit(dir + "_comments.json", old: was.comments, new: now.comments)) }
    return edits
  }

  private func editNotes(_ dir: String, old: JSONValue?, new: JSONValue?) {
    let edits = notesEdits(dir, old: old, new: new)
    guard !edits.isEmpty else { return }
    if commandEdits != nil { commandEdits!.append(contentsOf: edits) }
    else { queueFields { edits } }
  }

  func appendEdits(_ edits: [Tsugumi_Host_ProjectEditT]) {
    precondition(commandEdits != nil)
    commandEdits!.append(contentsOf: edits)
  }

  private func mutation(_ change: (ProjectSession) -> Void) -> Tsugumi_Host_ProjectEditsT {
    precondition(commandEdits == nil)
    commandEdits = []
    defer { commandEdits = nil }
    change(self)
    let body = Tsugumi_Host_ProjectEditsT()
    body.edits = commandEdits!.map(Optional.some)
    return body
  }

  func applyMutation(_ change: (ProjectSession) -> Void) async throws -> UInt64 {
    let body = mutation(change)
    return try await operate(.projectedits, body: body).rev ?? rev
  }

  func setProjectField(_ name: String, _ value: JSONValue?, scope: String = "") {
    guard let before = scope.isEmpty ? project : external(scope)?.project else { return }
    var after = before
    after[name] = value
    editJSON(scope + "tsugumi.json", old: before, new: after)
  }

  func replaceDocuments(_ revision: UInt64, _ documents: [(String, JSONValue?)]) async throws -> UInt64 {
    let body = Tsugumi_Host_ProjectReplaceDocumentsT()
    body.expectedRev = revision
    body.documents = documents.map { path, value in
      let document = Tsugumi_Host_ProjectDocumentT()
      document.path = path; document.present = value != nil; document.json = value?.serialized()
      return document
    }
    return try await operate(.projectreplacedocuments, body: body).rev ?? rev
  }

  func undo() async { await revert(undo: true) }
  func redo() async { await revert(undo: false) }

  private func revert(undo: Bool) async {
    let task = submitOperation(.projectedits, body: {
      (undo ? self.undoStack : self.redoStack).last?.operation ?? Tsugumi_Host_ProjectEditsT()
    }, record: false, applied: { result in
      let inverse = try self.operationInverse(result)
      if undo { self.undoStack.removeLast() } else { self.redoStack.removeLast() }
      if !inverse.edits.isEmpty {
        let entry = UndoEntry(operation: inverse)
        if undo { self.redoStack.append(entry) } else { self.undoStack.append(entry) }
      }
    })
    do { _ = try await task.value }
    catch {
      saveError = error.localizedDescription
      notice = .error(error.localizedDescription)
    }
  }

  func discardDraft() { inlineDraft = nil }

  /// One human action completes when its reply has entered the ordered document.
  @discardableResult
  func operate(_ type: Tsugumi_Host_ProjectOperationBody, body: NativeObject, record: Bool = true) async throws -> Tsugumi_RPC_SaveResultT {
    try await submitOperation(type, body: { body }, record: record).value
  }

  /// Synchronous setters enter the same queue before returning to the canvas.
  private func submitOperation(_ type: Tsugumi_Host_ProjectOperationBody, body: @escaping () throws -> NativeObject, record: Bool = true, applied: ((Tsugumi_RPC_SaveResultT) throws -> Void)? = nil) -> Task<Tsugumi_RPC_SaveResultT, Error> {
    let previous = operationTask
    submittedOperations += 1
    let task = Task { @MainActor in
      defer { submittedOperations -= 1 }
      _ = try? await previous?.value
      guard connected, let projectId else { throw RPCError.disconnected }
      let connection = client
      let request = Tsugumi_Host_ProjectOperateRequestT()
      request.projectId = projectId
      request.opId = UUID().uuidString.lowercased()
      let payload = try body()
      if let edits = payload as? Tsugumi_Host_ProjectEditsT, edits.edits.isEmpty {
        let result = Tsugumi_RPC_SaveResultT(); result.rev = rev
        return result
      }
      request.body = Tsugumi_Host_ProjectOperationBodyUnion(payload, type: type)
      let result = try await operateProject(request)
      guard connected, self.client === connection else { throw RPCError.disconnected }
      if let delta = result.delta { applyDelta(delta) }
      try await documentRevisions.applied(result.rev ?? rev)
      let inverse = record ? try operationInverse(result) : Tsugumi_Host_ProjectEditsT()
      if record && !inverse.edits.isEmpty {
        let entry = UndoEntry(operation: inverse)
        undoStack.append(entry)
        if undoStack.count > 500 { undoStack.removeFirst() }
        redoStack = []
      }
      try applied?(result)
      saveError = nil
      return result
    }
    operationTask = task
    // A later action may already own operationTask when this one finishes.
    // Keeping the completed tail is harmless and preserves submission order.
    return task
  }

  private func operationInverse(_ result: Tsugumi_RPC_SaveResultT) throws -> Tsugumi_Host_ProjectEditsT {
    guard !result.operationData.isEmpty else { throw RPCError.protocolViolation("Missing operation changes") }
    var buffer = ByteBuffer(bytes: result.operationData)
    let root: Tsugumi_Host_ProjectEdits = try getCheckedRoot(byteBuffer: &buffer)
    return root.unpack()
  }

  func fieldEdit(_ file: String, _ selector: [JSONValue], old: JSONValue?, new: JSONValue?) -> Tsugumi_Host_ProjectEditT {
    let field = Tsugumi_Host_ProjectFieldEditT()
    field.filePath = file
    field.selector = selector.map { step in
      let value = Tsugumi_Host_ProjectSelectorT()
      if let name = step.string { value.field = name }
      else { value.match = Tsugumi_Host_StructuredValueT.fromDocument(step) }
      return value
    }
    field.oldValue = Tsugumi_Host_ProjectValueT()
    field.oldValue.present = old != nil; field.oldValue.json = old?.serialized()
    field.newValue = Tsugumi_Host_ProjectValueT()
    field.newValue.present = new != nil; field.newValue.json = new?.serialized()
    let edit = Tsugumi_Host_ProjectEditT()
    edit.value = Tsugumi_Host_ProjectEditValueUnion(field, type: .projectfieldedit)
    return edit
  }

  func operateFields(_ edits: [Tsugumi_Host_ProjectEditT]) async throws {
    if edits.isEmpty { return }
    let body = Tsugumi_Host_ProjectEditsT()
    body.edits = edits.map(Optional.some)
    try await operate(.projectedits, body: body)
  }

  func enqueueOperation(_ type: Tsugumi_Host_ProjectOperationBody, body: NativeObject) -> Task<Void, Never> {
    let task = submitOperation(type, body: { body })
    return Task { @MainActor in
      do { _ = try await task.value }
      catch { notice = .error(error.localizedDescription) }
    }
  }

  func queueFields(_ edits: @escaping () throws -> [Tsugumi_Host_ProjectEditT]) {
    let task = submitOperation(.projectedits, body: {
      let body = Tsugumi_Host_ProjectEditsT()
      body.edits = try edits().map(Optional.some)
      return body
    })
    Task { @MainActor in
      do { _ = try await task.value }
      catch { notice = .error(error.localizedDescription) }
    }
  }

  /// Wait for submitted actions. Rejected editor text remains with its editor.
  func save() async { _ = try? await operationTask?.value }

  var reloadApproval: ReloadApproval?
  var reloadingExternal = false

  func answerReloadApproval(_ allow: Bool, selected: Set<String>) async {
    let request = reloadApproval
    reloadApproval = nil
    if allow, let request { await reloadExternal(approved: request.permissions.filter { selected.contains($0) }, baseRev: request.baseRev) }
  }

  func reloadExternal(approved: [String] = [], baseRev: UInt64? = nil) async {
    guard client != nil, !reloadingExternal else { return }
    let base = baseRev ?? rev
    reloadingExternal = true
    defer { reloadingExternal = false }
    do {
      let body = Tsugumi_Host_ProjectReloadT()
      body.expectedRev = base; body.approvedPermissions = approved
      try await operate(.projectreload, body: body, record: false)
      saveError = nil
    } catch let failure as RPCFailure where failure.kind == .approvalRequired && !failure.permissions.isEmpty {
      reloadApproval = ReloadApproval(baseRev: base, permissions: Array(Set(approved + failure.permissions)).sorted())
      saveError = nil
    } catch {
      saveError = error.localizedDescription
      notice = .error(error.localizedDescription)
    }
  }

  // MARK: - View state

  func saveViewSoon(scope: [String], selection: Set<CardKey>) {
    viewSaveTask?.cancel()
    viewSaveTask = Task {
      try? await Task.sleep(for: .milliseconds(600))
      guard !Task.isCancelled, let client else { return }
      let v = ClientViewState(scope: scope, cameras: cameras.map { k, c in
        ClientViewState.Camera(scope: path(k), x: c.x, y: c.y, zoom: c.zoom)
      }, selectedCards: selection.sorted().map { path($0) })
      do {
        let r = try await client.saveView(viewId: viewId, baseRev: viewRev, view: v.bytes())
        viewRev = r.viewRev ?? viewRev
      } catch let f as RPCFailure where f.kind == .revisionConflict {
        viewRev = f.currentRev ?? viewRev
      } catch {}
    }
  }

  /// A Card that took a name another Card had starts without that Card's result and run state.
  func forgetResult(_ k: CardKey) {
    cardStates[k] = nil
  }

  func updateNixPathLock(prefix: String, name: String? = nil) async throws {
    let update = Tsugumi_Host_ProjectUpdateNixPathLockT()
    update.projectPath = prefix.isEmpty ? nil : String(prefix.dropLast())
    update.name = name
    try await operate(.projectupdatenixpathlock, body: update, record: false)
  }

  // MARK: - Runs

  func run(card: [String], propagate: Bool) async throws {
    _ = await finishDraftEdit()
    guard inlineDraft == nil else {
      throw RPCFailure(kind: .validationFailed, diagnostic: String(localized: "変更を保存できないため実行できません。"))
    }
    guard let client else { throw RPCError.disconnected }
    if dirty { await save() }
    if dirty {
      throw RPCFailure(kind: .validationFailed, diagnostic: saveError ?? String(localized: "変更を保存できないため実行できません。"))
    }
    let op = UUID()
    let parallel = UInt32(max(1, min(64, AppPreferences.shared.maxConcurrency)))
    do {
      let accepted = try await client.run(baseRev: rev, opId: op, card: card, propagate: propagate, maxConcurrency: parallel)
      // A fast or empty run may already have reported newer state.
      if currentRunId != accepted.run.runId {
        runStatus = accepted.run
      }
    } catch let failure as RPCFailure where failure.kind == .notFound && failure.args["host_path_name"] != nil {
      guard let projectId, let name = failure.args["host_path_name"] else { throw failure }
      if failure.args["host_path_refresh"] == "true" {
        reconnect()
        notice = .info(String(localized: "ホストパスを更新するために再接続しています。接続後にもう一度実行してください。"))
        return
      }
      let scope = failure.args["host_path_scope"] ?? ""
      let declarations = (scope.isEmpty ? project : external(scope)?.project)?["hostPaths"]?.array ?? []
      let description = declarations.first { $0["name"]?.string == name }?["description"]?.string
      guard let folder = await HostPathsSettings.chooseFolder(name, description: description) else { throw failure }
      _ = try await HostPathsSettings.setBinding(project: projectId, scope: scope, name: name, folder: folder)
      reconnect()
      notice = .info(String(localized: "フォルダを割り当てました。もう一度実行してください。"))
    } catch RPCError.disconnected {
      // Never re-send blindly: look the operation up after reconnecting.
      reconnect()
      throw RPCError.disconnected
    }
  }

  func cancelRun() async {
    await cancelRun { [client] id in
      guard let client else { throw RPCError.disconnected }
      return try await client.cancel(runId: id)
    }
  }

  func cancelRun(send: (String) async throws -> Tsugumi_RPC_RunStatusT) async {
    guard canStopRun, let id = currentRunId else { return }
    stopRunId = id
    stopError = nil
    do {
      let status = try await send(id)
      guard stopRunId == id, status.runId == id else { return }
      runStatus = status
    } catch {
      guard stopRunId == id else { return }
      stopRunId = nil
      let reason = error.localizedDescription
      stopError = String(localized: "停止を要求できませんでした（\(reason)）")
    }
  }

  /// Mutates a scope's canvas in the draft (inside a Card in Card: its external's).
  func updateGraph(_ scope: [String], _ fn: (inout JSONValue) -> Void) {
    guard let prefix = projectPrefix(scope), let before = prefix.isEmpty ? project : externals[prefix]?.project else { return }
    var after = before, canvas = before["canvas"] ?? .object([])
    fn(&canvas); after["canvas"] = canvas
    editJSON(prefix + "tsugumi.json", old: before, new: after)
  }

  func updateLayout(of scope: [String], _ fn: (inout JSONValue) -> Void) {
    guard let prefix = projectPrefix(scope) else { return }
    let before = layout(of: scope); var after = before
    fn(&after); editJSON(prefix + "layout.bin", old: before, new: after)
  }

  /// Sets a Card's definition files in the draft (nil removes them).
  func setCardDefinition(_ k: CardKey, _ d: DefinitionDraft?) {
    guard let dir = definitionDir(k), let d else { return }
    let before = cardDefinitionDraft(k)
    editJSON(dir + "_card.json", old: before?.card, new: d.card)
    editNotes(dir, old: before?.meta, new: d.meta)
  }

  /// Changes comments in the draft, through the same definition setter.
  private func changeComments(_ k: CardKey, _ fn: ([JSONValue]) -> [JSONValue]) {
    guard var d = cardDefinitionDraft(k) else { return }
    var meta = d.meta ?? .object([])
    let list = fn(meta["comments"]?.array ?? [])
    meta["comments"] = list.isEmpty ? nil : .array(list)
    d.meta = meta.object?.isEmpty ?? true ? nil : meta
    setCardDefinition(k, d)
  }

  /// Immediate comment actions have no open working copy.
  private func editComments(_ k: CardKey, _ fn: @escaping ([JSONValue]) -> [JSONValue]) {
    edit { $0.changeComments(k, fn) }
  }

  func addComment(_ k: CardKey, _ text: String, finding: Bool = false) async throws {
    let t = text.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !t.isEmpty else { return }
    let id = try await reserveReference("comment", scope: k)
    _ = try await applyMutation { s in s.changeComments(k) { $0 + [.object([("id", .string(id)), ("text", .string(t)), ("author", .string("user")), ("finding", .bool(finding))])] } }
  }

  /// Marks a comment by hand. Opening one again takes back what was said about it.
  func setCommentResolved(_ k: CardKey, id: String, _ resolved: Bool) {
    editComments(k) { list in
      list.map { c in
        guard c["id"]?.string == id else { return c }
        var n = c
        n["resolved"] = resolved ? .bool(true) : nil
        n["state_by"] = .string("user")
        if !resolved {
          n["resolution"] = nil
          n["cards"] = nil
        }
        return n
      }
    }
  }

  func removeComment(_ k: CardKey, id: String) {
    editComments(k) { $0.filter { $0["id"]?.string != id } }
  }

  var derivedLayouts: [String: JSONValue] = [:]
  @ObservationIgnored var layoutTasks: [String: Task<Void, Never>] = [:]

  func setPosition(_ k: CardKey, _ pt: CGPoint) {
    let lk = layoutKey(k)
    updateLayout(of: Array(path(k).dropLast())) { l in
      var cards = l["cards"] ?? .object([])
      var entry = cards[lk] ?? .object([])
      entry["x"] = .real((pt.x * 10).rounded() / 10)
      entry["y"] = .real((pt.y * 10).rounded() / 10)
      cards[lk] = entry
      l["cards"] = cards
    }
  }
}
