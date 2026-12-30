import AppKit
import Foundation
import SwiftUI
import Observation
import TsugumiRPC

/// Window values for the scenes that show one project (and optionally a
/// Card or scope in it). SwiftUI wants them Codable; no window is restored (TsugumiApp).
struct ProjectRef: Codable, Hashable {
  var path: String
  /// Definition to show first (Card definitions window).
  var definition: String? = nil
}

struct WorkflowRef: Codable, Hashable {
  var path: String
  var scope: [String]
  var selected: CardKey? = nil
}

enum CardEditorCategory: String, Codable, CaseIterable, Identifiable {
  // In the sidebar's order. The Nix definition is edited in Source.
  case general, source, dependencies, ports, executions, log, artifacts, notes
  var section: Self {
    switch self {
    case .dependencies: return .source
    case .log, .artifacts: return .executions
    default: return self
    }
  }
  var sectionTitle: String { self == .executions ? String(localized: "実行結果") : title }
  var id: String { rawValue }

  var title: String {
    switch self {
    case .general: return String(localized: "一般")
    case .source: return String(localized: "ソース")
    case .ports: return String(localized: "入出力")
    case .log: return String(localized: "ログ")
    case .dependencies: return String(localized: "依存")
    case .executions: return String(localized: "実行履歴")
    case .artifacts: return String(localized: "成果物")
    case .notes: return String(localized: "コメント")
    }
  }

  var symbol: String {
    switch self {
    case .general: return "slider.horizontal.3"
    case .source: return "doc.text"
    case .ports: return "arrow.left.arrow.right"
    case .log: return "text.alignleft"
    case .dependencies: return "shippingbox.and.arrow.backward"
    case .executions: return "clock.arrow.circlepath"
    case .artifacts: return "shippingbox"
    case .notes: return "bubble.left"
    }
  }
}

struct CardRef: Codable, Hashable {
  var path: String
  var card: CardKey
  var category: CardEditorCategory = .general
  /// A file of the definition to show in Source ("default.nix").
  var file: String? = nil
}

/// A run and one of its invocations, as the Card window's Log shows it.
struct CardLogSelection: Equatable {
  let runId: String
  let invocation: UInt64?
}

/// One tab of the workbench: a scope (the root workflow or a child workflow)
/// with its own selection and back history.
@MainActor
@Observable
final class WorkflowTab: Identifiable {
  let id = UUID()
  var scope: [String]
  var selection: Set<CardKey> = [] {
    // Choosing Cards anew lets go of the notes: those come from a marquee.
    didSet {
      selectedNotes = []
    }
  }
  /// Sticky notes (ids) caught by a marquee, set after `selection`.
  var selectedNotes: Set<String> = []
  var back: [[String]] = []
  var selectedConnection: Int?
  @ObservationIgnored var framedScopes: Set<CardKey> = []

  init(scope: [String], selection: Set<CardKey> = []) {
    self.scope = scope
    self.selection = selection
  }

  var hasSelection: Bool { !selection.isEmpty || !selectedNotes.isEmpty || selectedConnection != nil }

  /// Switches the edited scope; the previous one goes on the back stack.
  func enter(_ s: [String]) {
    guard s != scope else { return }
    back.append(scope)
    scope = s
    selection = []
    selectedConnection = nil
  }

  func goBack() {
    guard let s = back.popLast() else { return }
    scope = s
    selection = []
    selectedConnection = nil
  }
}

enum BottomPanel: String, CaseIterable, Identifiable {
  case timeline, log, artifacts, terminal
  var id: String { rawValue }
  var title: String {
    switch self {
    case .log: return String(localized: "ログ")
    case .timeline: return String(localized: "タイムライン")
    case .artifacts: return String(localized: "成果物")
    case .terminal: return String(localized: "ターミナル")
    }
  }
  var symbol: String {
    switch self {
    case .log: return "text.alignleft"
    case .timeline: return "chart.bar.xaxis"
    case .artifacts: return "shippingbox"
    case .terminal: return "terminal"
    }
  }
}

/// A live Card view's bounds in its workflow's canvas coordinates.
struct CanvasCardViewPlacement {
  let scope: CardKey
  var rect: CGRect
}

/// State of one main window: which project is open, its tabs and panels.
@MainActor
@Observable
final class Workspace {
  let id = UUID()
  /// The window showing it (a main window: to bring it forward, to tell when it closes).
  @ObservationIgnored weak var window: NSWindow?
  var session: ProjectSession?
  var cardViewPlacements: [UUID: CanvasCardViewPlacement] = [:]
  /// Card view panels folded away from the canvas: hidden, still open and
  /// receiving data; their places are kept for when they are unfolded.
  var foldedCardViews: Set<UUID> = []
  /// "New project" asked for this window: its Home opens the sheet.
  var requestNewProject = false
  /// Where that new project's save panel starts (nil: the projects folder).
  var newProjectFolder: URL?
  /// A folder opened from Finder or `open` that is not a Tsugumi project, shown as an alert.
  var notAProject: URL?
  /// What this window could not do, shown as an alert.
  var alert: String?
  /// Why the changes cannot be saved, when leaving was asked for: the way out is to give them up.
  var unsavedReason: String?
  var tabs: [WorkflowTab] = []
  var activeTab: UUID?
  var showMcpActivity = false
  var handoff: McpHandoff?
  var showSidebar = false
  var showBottom = false
  var bottomPanel: BottomPanel = .timeline
  /// Log filter chosen from elsewhere (an issue, a Card menu, a stage icon).
  var logCard: CardKey?
  var logRunId: String?
  var logInvocation: UInt64?
  /// Stage whose log section to open (a click on a stage icon).
  var logStage: Stage?
  /// A Card hostd asked this window to show (PageShow), until the project has it.
  var revealCard: CardKey?

  var active: WorkflowTab? { tabs.first { $0.id == activeTab } ?? tabs.first }

  func open(_ s: ProjectSession) {
    if session !== s {
      handoff = nil
      showMcpActivity = false
      logRunId = nil
      logInvocation = nil
      logCard = nil
      logStage = nil
    }
    session = s
    let tab = WorkflowTab(scope: s.initialScope, selection: s.initialSelection)
    tabs = [tab]
    activeTab = tab.id
  }

  func close() {
    session = nil
    handoff = nil
    showMcpActivity = false
    tabs = []
    activeTab = nil
  }

  /// Opens a scope in a tab, reusing a tab that already shows it.
  func openTab(_ scope: [String]) {
    if let t = tabs.first(where: { $0.scope == scope }) {
      activeTab = t.id
      return
    }
    let t = WorkflowTab(scope: scope)
    tabs.append(t)
    activeTab = t.id
  }

  func closeTab(_ id: UUID) {
    guard tabs.count > 1, let i = tabs.firstIndex(where: { $0.id == id }) else { return }
    tabs.remove(at: i)
    if activeTab == id { activeTab = tabs[max(0, i - 1)].id }
  }

  /// The log / timeline icons: a click opens that panel, or closes it when
  /// it is already the one shown.
  func togglePanel(_ p: BottomPanel) {
    if showBottom && bottomPanel == p { showBottom = false } else { bottomPanel = p; showBottom = true }
  }

  /// Opens the log of a Card (or of the whole run), with the section of
  /// `stage` open.
  func showLog(for card: CardKey?, stage: Stage? = nil, invocation: UInt64? = nil, runId: String? = nil) {
    if let runId { logRunId = runId }
    logCard = card
    logInvocation = invocation
    logStage = stage
    bottomPanel = .log
    showBottom = true
  }
}
