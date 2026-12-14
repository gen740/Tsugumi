import Foundation
import TsugumiRPC

/// One execution stage of an invocation, in the order the core runs them.
enum Stage: Int, CaseIterable, Identifiable {
  case waiting, prepare, evaluate, build, execute, validate, save, done
  var id: Int { rawValue }

  var label: String {
    switch self {
    case .waiting: return String(localized: "入力待ち")
    case .prepare: return String(localized: "スキーマ生成")
    case .evaluate: return String(localized: "環境の確認")
    case .build: return "build"
    case .execute: return "run"
    case .validate: return "validate"
    case .save: return String(localized: "保存")
    case .done: return String(localized: "完了")
    }
  }

  /// The stage in words on a Card's face (the gist of a failure).
  var name: String {
    switch self {
    case .prepare: return String(localized: "準備")
    default: return label
    }
  }

  /// Short "in progress" wording for the status row.
  var activeLabel: String {
    switch self {
    case .waiting: return String(localized: "入力待ち")
    case .prepare: return String(localized: "スキーマ生成中")
    case .evaluate: return String(localized: "Nix を評価中")
    case .build: return String(localized: "ビルド中")
    case .execute: return String(localized: "実行中")
    case .validate: return String(localized: "出力を検証中")
    case .save: return String(localized: "保存中")
    case .done: return String(localized: "完了")
    }
  }

  /// The ordinal follows the visible dots, even when a worker builds during execute.
  func progressLabel(code: Bool, detail: String? = nil, shown: Stage? = nil) -> String {
    let steps = Stage.applicable(code: code)
    let current = shown ?? self
    let text = detail ?? (self == .prepare ? String(localized: "実行環境を準備中") : current == .build && self == .execute ? current.activeLabel : activeLabel)
    guard let index = steps.firstIndex(where: { $0.parts.contains(current) }) else { return text }
    return "\(index + 1)/\(steps.count) " + text
  }

  /// The stage's own icon (kept in every state; the state is shown by color
  /// and a small badge). Only symbols that exist are named here.
  var symbol: String {
    switch self {
    case .waiting: return "tray.and.arrow.down"
    case .prepare: return "shippingbox"
    case .evaluate: return "snowflake"
    case .build: return "hammer"
    case .execute: return "play"
    case .validate: return "checkmark.shield"
    case .save: return "externaldrive"
    case .done: return "flag.checkered"
    }
  }

  init?(phase: Tsugumi_Data_Phase) {
    switch phase {
    case .prepare: self = .prepare
    case .evaluate: self = .evaluate
    case .build: self = .build
    case .execute: self = .execute
    case .validate: self = .validate
    case .save: self = .save
    default: return nil
    }
  }

  /// Stages shown for a Card, in order: build (schema generation, Nix
  /// evaluation and build), run, validate (output check and saving).
  /// Builtin Cards do not build.
  static func applicable(code: Bool) -> [Stage] {
    code ? [.build, .execute, .validate] : [.execute, .validate]
  }

  /// The core's stages a shown stage stands for.
  var parts: [Stage] {
    switch self {
    case .build: return [.prepare, .evaluate, .build]
    case .validate: return [.validate, .save]
    default: return [self]
    }
  }
}

/// Progress of the latest invocation as the stage circles show it, from the
/// stages the core recorded (never inferred from the final state).
struct StageProgress: Equatable {
  enum Status: Equatable {
    case pending     // not reached (yet)
    case running
    case done
    case cached      // the Nix store had the build: no work
    case reused      // kept from an earlier invocation of the run
    case failed
    case cancelled
    case notRun      // the invocation ended before this stage
    case skipped     // the Card never received its inputs (a branch not taken)
    case blocked     // the Card never ran: a Card upstream failed or stopped

    var label: String {
      switch self {
      case .pending: return String(localized: "未開始")
      case .running: return String(localized: "進行中")
      case .done: return String(localized: "完了")
      case .cached: return String(localized: "キャッシュを利用（処理なし）")
      case .reused: return String(localized: "再利用")
      case .failed: return String(localized: "失敗")
      case .cancelled: return String(localized: "停止")
      case .notRun: return String(localized: "実行されませんでした")
      case .skipped: return String(localized: "スキップ")
      case .blocked: return String(localized: "ブロック")
      }
    }

    /// Not reached: the stage did not run (yet).
    var unreached: Bool { [.pending, .notRun, .skipped, .blocked].contains(self) }

    /// How a Card's stages that never ran look when the Card was skipped or blocked.
    static func unreached(_ state: Tsugumi_Data_CardState?) -> Status? {
      switch state {
      case .skipped?: return .skipped
      case .blocked?: return .blocked
      default: return nil
      }
    }
  }

  struct Item: Equatable, Identifiable {
    var stage: Stage
    var status: Status
    var seconds: Double?
    /// Running, but waiting (for a free worker slot or its Nix store).
    var waiting = false
    var id: Int { stage.rawValue }
  }

  var items: [Item]
  /// The core's own stage that failed or stopped (a shown stage covers several).
  var failedPart: Stage?

  var current: Item? { items.first { $0.status == .running } }

  /// The status of a shown stage from the core's stages it covers.
  static func merge(_ parts: [Status], ended: Bool) -> Status {
    if parts.contains(.failed) { return .failed }
    if parts.contains(.cancelled) { return .cancelled }
    if parts.contains(.running) { return .running }
    let reached = parts.filter { !$0.unreached }
    if reached.isEmpty { return parts.first ?? .pending }
    // Part of it done, the rest still to come: in progress while the call runs.
    if reached.count < parts.count { return ended ? (reached.contains(.done) ? .done : reached[0]) : .running }
    if reached.contains(.done) { return .done }
    return reached.allSatisfy { $0 == .reused } ? .reused : .cached
  }
  var failed: Item? { items.first { $0.status == .failed || $0.status == .cancelled } }

  /// The latest invocation's stages from the stages the core recorded.
  /// Stages the invocation did not reach are "pending" while it runs and
  /// "not run" once it ended. On a worker, WorkerStages decides the build
  /// and execution circles.
  static func of(_ s: CardRunState, code: Bool) -> StageProgress {
    let ended = [.succeeded, .failed, .cancelled, .skipped, .blocked].contains(s.state)
    let failedPart = s.stages.last(where: { $0.outcome == .failed || $0.outcome == .cancelled })?.stage
    // One shown stage covers several of the core's (build: SDK, Nix
    // evaluation, build; validate: check and save).
    let items = Stage.applicable(code: code).map { shown -> StageProgress.Item in
      var parts: [StageProgress.Status] = []
      var seconds: Double?
      for st in shown.parts {
        guard let r = s.stages.last(where: { $0.stage == st }) else {
          parts.append(ended ? .notRun : .pending)
          continue
        }
        switch r.outcome {
        case .running: parts.append(ended ? .notRun : .running)
        case .cached: parts.append(.cached)
        case .reused: parts.append(.reused)
        case .failed: parts.append(.failed)
        case .cancelled: parts.append(.cancelled)
        default: parts.append(.done)
        }
        if let e = r.end, let b = r.start { seconds = (seconds ?? 0) + Double(max(0, e - b)) / 1000 }
      }
      return .init(stage: shown, status: StageProgress.merge(parts, ended: ended), seconds: seconds)
    }
    return StageProgress(items: items, failedPart: failedPart)
      .onWorker(WorkerStages(records: s.stages, service: s.executionService, live: ended ? nil : s,
                             lastActivity: s.executionLastActivity, buildCached: s.cached ? true : nil))
  }

  /// The build and execution circles as WorkerStages says: the worker's
  /// build runs before the Card does, never both at once.
  func onWorker(_ worker: WorkerStages) -> StageProgress {
    var next = self
    let run = items.first { $0.stage == .execute }
    if worker.endedInBuild { next.failedPart = .build }
    for i in next.items.indices {
      switch next.items[i].stage {
      case .build:
        if let status = worker.build {
          next.items[i].status = status
          next.items[i].waiting = worker.buildWaiting
          if worker.endedInBuild, let s = run?.seconds { next.items[i].seconds = (next.items[i].seconds ?? 0) + s }
        }
      case .execute:
        if let status = worker.execute { next.items[i].status = status }
        if worker.endedInBuild { next.items[i].seconds = nil }
        next.items[i].waiting = worker.executeWaiting && next.items[i].status == .running
      default: break
      }
    }
    return next
  }

  /// A skipped or blocked Card's stages that never ran say so.
  func marked(_ state: Tsugumi_Data_CardState?) -> StageProgress {
    guard let mark = Status.unreached(state) else { return self }
    var next = self
    for i in next.items.indices where next.items[i].status.unreached { next.items[i].status = mark }
    return next
  }

  /// Live preparation may precede publication of the first invocation.
  static let preparing = StageProgress(items: Stage.applicable(code: true).map {
    Item(stage: $0, status: $0 == .build ? .running : .pending)
  })

  /// A Card's stages before it ran in this run: all of them still to come.
  static func notRun(code: Bool) -> StageProgress {
    StageProgress(items: Stage.applicable(code: code).map { Item(stage: $0, status: .pending) })
  }
}
