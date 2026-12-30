import SwiftUI
import TsugumiRPC

struct PortData: Hashable {
  var name: String
  var typeName: String?
  var connected = false
  var recorded = false
}

/// What the user and the Agent write about a Card (_comments.json), and the record
/// of who did what ("agent" or "user"; nil when not recorded).
struct CardComment: Equatable, Identifiable {
  var id: String
  var text: String
  var resolved = false
  var finding = false
  /// One line on what was done about it.
  var resolution: String?
  var author: String?
  var editedBy: String?
  var stateBy: String?
  /// The Cards the save that resolved it changed.
  var cards: [String] = []

  static func list(in meta: JSONValue?) -> [CardComment] {
    (meta?["comments"]?.array ?? []).compactMap { c in
      guard let id = c["id"]?.string, let text = c["text"]?.string, !id.isEmpty else { return nil }
      let line = c["resolution"]?.string ?? ""
      return CardComment(id: id, text: text, resolved: c["resolved"]?.bool ?? false, finding: c["finding"]?.bool ?? false, resolution: line.isEmpty ? nil : line,
                         author: c["author"]?.string, editedBy: c["edited_by"]?.string, stateBy: c["state_by"]?.string,
                         cards: c["cards"]?.array?.compactMap(\.string) ?? [])
    }
  }

  /// Who did something to a comment, for the sentences that say so.
  static func actor(_ by: String?) -> String? {
    by == "agent" ? "Agent" : by == "user" ? String(localized: "あなた") : nil
  }

  /// What a version did to a comment (VersionComment), and who did it when that is recorded.
  static func change(_ change: Tsugumi_RPC_CommentChange, by: Tsugumi_Document_CommentActor) -> String {
    let actor: String? = switch by {
    case .agent: "agent"
    case .user: "user"
    default: nil
    }
    return Self.change(String(describing: change), by: actor)
  }

  /// What a version or a save did to a comment, and who did it when that is recorded.
  static func change(_ change: String, by: String?) -> String {
    let what: String
    switch change {
    case "added": what = String(localized: "追加")
    case "edited": what = String(localized: "編集")
    case "resolved": what = String(localized: "解決")
    case "reopened": what = String(localized: "開き直し")
    case "removed": what = String(localized: "削除")
    default: what = change
    }
    return actor(by).map { "\(what)（\($0)）" } ?? what
  }
}

enum CardRecording {
  case off, savedSources, liveSources, residentWorker
}

/// The visible wires at this Card, including wires from the graph boundary.
struct CardWiring {
  var inputs: Set<String> = []
  var outputs: Set<String> = []
  var hasUnrecordedSource = false
}

/// Everything a Card view needs, with no dependency on a session.
struct CardNodeData: Equatable {
  var title: String
  var kind: CardKind
  var symbol: String?
  /// Description (on hover; a Draft's content on its Card, a few lines).
  var summary: String?
  var inputs: [PortData]
  var outputs: [PortData]
  /// Why the Card does not run (it waits on a Draft): said in its status line.
  var result: String?
  /// What the invocation is doing outside its stages (a file transfer, the
  /// execution service's queue): told in the status line, which every Card
  /// has, so the Card keeps its size and its wires stay where they are.
  var activity: String?
  var state: Tsugumi_Data_CardState?
  var executionList = false
  var stage: StageProgress?
  /// Invocation number in the current run (0: not run in this run).
  var invocation: UInt64 = 0
  /// The run is still going on (a succeeded Card may run again).
  var runContinues = false
  var runMark: String?
  /// Output from another run, independent of the run mode or a cached build.
  var reusedOutput = false
  var failure: String?
  /// Each worker's reason, when the Card failed because no worker could be
  /// chosen and so never started (its face says so, the reasons on hover).
  var notStarted: String?
  /// When the latest invocation ended, and how long it took.
  var endedAt: Date?
  var seconds: Double?
  var errors: [String] = []
  var warnings: [String] = []
  /// What it may do beyond computing (network, no sandbox, Mac folders).
  var permissions: [CardPermission] = []
  /// A Draft being written on the canvas: the Card opens up for it.
  var draftEditing = false
  /// A Draft without a name of its own: its content is all it shows.
  var untitled = false
  /// The canvas grid's spacing while the grid is on: the ports follow it.
  var portGrid: CGFloat?
  var recording: CardRecording = .off
  /// Comments on the Card not resolved yet.
  var openComments = 0
  /// Whether a running invocation is working (CPU time, last output), on hover.
  var liveness: String?
  /// What a remote execution waits for or does, in full (on hover; the
  /// status line has the short form in `activity`).
  var activityDetail: String?
  /// Where the invocation runs (its execution service), on hover.
  var worker: String?

  var isDraft: Bool { kind == .draft }

  /// "Invocation #3 · Succeeded" and the like; nil before the first invocation.
  var runText: String? {
    if executionList { return state.map { $0.label + (runMark.map { " · " + $0 } ?? "") } ?? runMark }
    guard let state, invocation > 0 else { return runMark }
    var s = String(localized: "実行 #\(invocation)")
    if let activity {
      s += " · " + activity
    } else if let cur = stage?.current, state == .running || state == .preparing {
      s += " · " + cur.stage.activeLabel
    } else {
      s += " · " + state.label
      if state == .succeeded && runContinues { s += String(localized: "（次の入力を待てます）") }
    }
    return s + (runMark.map { " · " + $0 } ?? "")
  }

  /// Plain status for a Card that did not run in this run.
  var idleText: String {
    if isDraft { return String(localized: "未実装（Draft）") }
    if kind == .invalid { return String(localized: "定義エラー") }
    if let state, state != .notStarted { return state.label }
    return String(localized: "未実行（0 回）")
  }

  /// Only a quiet, ordinary Card collapses to one symbol. Never hide a
  /// diagnostic, an execution list or a reason why a Card has not run.
  var compactStatus: Bool {
    guard errors.isEmpty, result == nil, !executionList, !reusedOutput else { return false }
    return state == nil || state == .notStarted || state == .succeeded
  }

  var showsStages: Bool { state == .preparing || state == .running || state == .failed }

  func statusLine(now: Date = Date()) -> CardStatusLine {
    // No worker could be chosen (core failure stage=worker_selection): the
    // Card never started, and the hover says each worker's reason.
    if state == .failed, let reasons = notStarted {
      return .init(text: String(localized: "worker を選べず未開始"), tone: .failed, hover: reasons.isEmpty ? nil : reasons)
    }
    if state == .blocked {
      return .init(text: String(localized: "上流で停止"), tone: .plain, hover: failure)
    }
    if let state, state == .failed {
      var text = failure.map(firstMeaningfulLine) ?? state.label
      if text.isEmpty { text = state.label }
      if let stage = stage?.failedPart ?? stage?.failed?.stage, stage.name != text { text = stage.name + ": " + text }
      return .init(text: text, tone: .failed)
    }
    if !errors.isEmpty, state == nil || state == .notStarted {
      return .init(text: firstMeaningfulLine(errors[0]), tone: .failed)
    }
    if executionList { return .init(text: state?.label ?? idleText, tone: state.map(CardStatusLine.Tone.state) ?? .plain) }
    guard let state, state != .notStarted else {
      return .init(text: (result ?? String(localized: "未実行")), tone: .plain)
    }
    switch state {
    case .running, .preparing:
      let doing = activity ?? stage?.current?.stage.activeLabel ?? state.label
      return .init(text: doing, tone: .state(state))
    case .succeeded:
      var text = reusedOutput ? String(localized: "出力を再利用") : state.label
      if invocation > 1 { text += " ×\(invocation)" }
      if let seconds, !reusedOutput { text += " · " + formatShortDuration(seconds) }
      return .init(text: text, tone: .plain, hover: endedAt.map { relativeAge($0, now: now) })
    default:
      return .init(text: state.label, tone: .state(state))
    }
  }
}

/// A duration as a Card's face says it: "4.0 s", "3:12", "1:02:03".
func formatShortDuration(_ seconds: Double) -> String {
  let t = max(0, seconds)
  if t < 1 { return String(format: "%.0f ms", t * 1000) }
  if t < 59.95 { return String(format: "%.1f s", t) }
  let s = Int(t.rounded(.down))
  if s < 3600 { return String(format: "%d:%02d", s / 60, s % 60) }
  return String(format: "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60)
}

/// A Card's status line and how it is coloured.
struct CardStatusLine: Equatable {
  enum Tone: Equatable {
    case plain
    case failed
    case state(Tsugumi_Data_CardState)
  }
  var text: String
  var tone: Tone
  /// What the line's hover says, when more than the line.
  var hover: String?

  var color: Color {
    switch tone {
    case .plain: return .secondary
    case .failed: return Tsugumi_Data_CardState.failed.color
    case .state(let s): return s.color
    }
  }
}

/// The first line of a diagnostic that says something: blank lines and a
/// bare "error:" prefix are skipped.
func firstMeaningfulLine(_ text: String) -> String {
  for raw in strippingTerminalControls(text).split(whereSeparator: \.isNewline) {
    var line = raw.trimmingCharacters(in: .whitespaces)
    if line.lowercased().hasPrefix("error:") { line = String(line.dropFirst(6)).trimmingCharacters(in: .whitespaces) }
    if !line.isEmpty { return line }
  }
  return ""
}
