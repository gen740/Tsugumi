import TsugumiViewPresentation
import TsugumiAgentClient
import FlatBuffers
import Foundation
import Observation
import TsugumiLauncher
import TsugumiRPC

/// One open project: shared by every window showing it. Owns the RPC
/// connection, the confirmed document (from tsugumid), the local draft with
/// undo/redo, run progress, displays and logs. Every edit is saved at once:
/// the draft holds only what is on its way to the core, or what could not be
/// saved (a run in progress, a lost connection).
///
/// Its parts are layers, named and divided as the Web UI's ProjectSession
/// (ui/web/src/model/session*.ts): SessionConnection, SessionDocument,
/// SessionEditing, SessionOperations, SessionViews, SessionRuns,
/// SessionCanvas and SessionVersions, each an extension in a file of that
/// name. Swift extensions cannot keep stored properties, so the state of
/// every layer is declared here, grouped by layer. This class ties them
/// together: it applies the opened snapshot and the notifications, and keeps
/// the view state saved with ViewSave. Each Card's node on the canvas is
/// worked out in Canvas/CardNode.swift, and the Agent's presence in
/// Presence/ProjectSession+Presence.swift.
@MainActor
@Observable
final class ProjectSession {
  /// Derived layout remains a read-only host query.
  var prepareLayout: (String, String, [String: String]) async throws -> String = {
    try await CoreHostClient.shared.completeLayout(project: $0, layout: $1, definitions: $2)
  }
  var referenceIdProvider: ((Tsugumi_Host_IdentifierKind, String, [String]) async throws -> String)?
  var cardIdProvider: ((String, String) async throws -> String)?
  let identity: ProjectIdentity
  let environments: EnvironmentManager
  let viewId: UUID

  // Connection
  var projectTrust: Int?
  var trustedFolder = ""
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
  @ObservationIgnored var startTask: Task<Void, Never>?
  /// A tsugumid to use instead of starting the environment (tests).
  @ObservationIgnored var endpointOverride: Endpoint?
  /// The last connection failed before the project could be read (tsugumid was not reached), not while reading it.
  var connectionFailed = false
  /// How many notifications the UI has taken in, and in how many batches (UI script `state`).
  private(set) var notificationCount = 0
  var notificationBatches = 0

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
  var derivedLayouts: [String: JSONValue] = [:]
  @ObservationIgnored var layoutTasks: [String: Task<Void, Never>] = [:]

  // Draft: edits not saved yet. Every edit is saved at once (`edit`), so the
  // draft holds only what is on its way to the core, or what could not be
  // saved (a run in progress, a lost connection).
  var project: JSONValue = .object([])
  var layout: JSONValue = .object([])
  var undoStack: [UndoEntry] = []
  var redoStack: [UndoEntry] = []
  var saveError: String?
  /// Last user-facing problem of an action (run refused, import failed, ...).
  var notice: WorkbenchNotice?
  /// The Draft being written on the canvas (geometry opens its Card up).
  var inlineDraft: InlineDraft?
  @ObservationIgnored var draftFinishTask: Task<CardKey?, Never>?
  @ObservationIgnored var commandEdits: [Tsugumi_Host_ProjectEditT]?
  var reloadApproval: ReloadApproval?
  var reloadingExternal = false

  @ObservationIgnored let documentRevisions = DocumentRevisions()
  @ObservationIgnored var operationTask: Task<Tsugumi_RPC_SaveResultT, Error>?
  var operateProject: (Tsugumi_Host_ProjectOperateRequestT) async throws -> Tsugumi_RPC_SaveResultT = {
    try await CoreHostClient.shared.operateProject($0)
  }
  var submittedOperations = 0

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

  // Versions (git): the graph as last read.
  var versionComments: [String: [Tsugumi_RPC_VersionCommentT]] = [:]
  var versionGraphRevision = 0
  var versionGraph: Tsugumi_RPC_VersionGraphT?
  /// A version's Cards and wires (a commit never changes: read once).
  var versionCanvases: [String: Tsugumi_Host_VersionCanvasT] = [:]
  var versionNoteBusy: Set<String> = []
  var versionNoteErrors: [String: String] = [:]
  var versionNotes: [String: String] = [:]
  var versionNoteRequests: [String: UUID] = [:]

  // Runs
  var reuseWorkflowOutputs: Bool {
    get { project["reuseWorkflowOutputs"]?.bool == true }
    set { edit { $0.setProjectField("reuseWorkflowOutputs", .bool(newValue)) } }
  }
  var stopRunId: String?
  var stopError: String?
  var runStatus: Tsugumi_RPC_RunStatusT? {
    didSet {
      if runStatus?.state != .preparing && !preparingCards.isEmpty { preparingCards = [:] }
      if oldValue?.runId != currentRunId {
        preparingCards = [:]
        runBatches = [:]
        cardStates = [:]
        timeline = [:]
        timelinePositions = [:]
        checkpoints = []
      }
      if oldValue?.runId != currentRunId || !runActive || runStatus?.state == .cancelling {
        stopError = nil
      }
      if stopRunId != currentRunId || !runActive || runStatus?.state == .cancelling {
        stopRunId = nil
      }
    }
  }
  var preparingCards: [CardKey: Stage] = [:]
  var cardStates: [CardKey: CardRunState] = [:]
  var cacheUsage: Tsugumi_RPC_ProjectCacheUsageResultT?
  var lastFinished: Date?
  var remoteHistoryRevision = 0
  private(set) var recordingRevision = 0
  private(set) var runValuesRevision = 0
  var batchHistoryRevision = 0
  var runBatches: [CardKey: Tsugumi_RPC_RunBatchT] = [:]
  /// Invocations of the current (or last) run, for the timeline.
  // The visible panel samples these rows. A burst of worker events should
  // not invalidate the view for every intermediate stage of every Card.
  @ObservationIgnored var timeline: [CardKey: [TimelineEntry]] = [:]
  @ObservationIgnored var timelinePositions: [CardKey: [UInt64: Int]] = [:]
  /// The checkpoints the current (or last) run reached, in the order reached.
  var checkpoints: [Checkpoint] = []
  /// Mac clock minus core clock (ms), estimated from event timestamps: the
  /// smallest difference seen (an event is never received before it happened).
  var coreClockOffset: Int64?
  @ObservationIgnored var logListeners: [UUID: (Tsugumi_RPC_LogAvailableT?) -> Void] = [:]

  // Card views
  let cardViews = CardViewPresentation()
  @ObservationIgnored var viewEventsTask: Task<Void, Never>?
  /// The run whose view pictures stand in the views' places.
  @ObservationIgnored var pictureRun: String?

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
      if let deleted = e.payload.value as? Tsugumi_RPC_RunCategoryDeleteResultT {
        if deleted.category == .views { cardViews.removePictures { $0 == deleted.runId } }
        if deleted.category == .values, deleted.runId == currentRunId {
          runValuesRevision += 1
          for k in cardStates.keys {
            cardStates[k]?.recordedInputs.removeAll()
            cardStates[k]?.recordedOutputs.removeAll()
          }
        }
      }
      recordingRevision += 1
    case .runhistorydeleted:
      if let deletion = e.payload.value as? Tsugumi_RPC_RunHistoryDeletedT {
        let removed = Set(deletion.runIds.compactMap { $0 })
        if let run = currentRunId, removed.contains(run) { runStatus = nil }
        cardViews.removePictures { $0.map(removed.contains) == true }
        recordingRevision += 1
      }
    case .logavailable:
      if let log = e.payload.value as? Tsugumi_RPC_LogAvailableT {
        for listener in logListeners.values { listener(log) }
      }
    default:
      break
    }
    return true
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

  // MARK: - View state

  func cancelViewUpdates() {
    viewSaveTask?.cancel()
    viewSaveTask = nil
    for task in layoutTasks.values { task.cancel() }
    layoutTasks.removeAll()
  }

  func saveViewSoon(scope: [String], selection: Set<CardKey>) {
    guard !closed else { return }
    viewSaveTask?.cancel()
    viewSaveTask = Task { [weak self] in
      try? await Task.sleep(for: .milliseconds(600))
      guard !Task.isCancelled, let self, let client else { return }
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
}
