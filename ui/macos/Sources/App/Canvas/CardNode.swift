import AppKit
import SwiftUI
import TsugumiRPC

/// Builds the canvas data of Cards from a project session (and, for previews
/// in Card settings, from unapplied working copies).
extension ProjectSession {
  /// Ports for drawing: resolved ports when available, else declared inputs.
  func ports(_ k: CardKey) -> (inputs: [String], outputs: [String]) {
    let d = portData(k)
    return (d.inputs.map(\.name), d.outputs.map(\.name))
  }

  func portData(_ k: CardKey, definition: JSONValue? = nil) -> (inputs: [PortData], outputs: [PortData]) {
    let def = definition ?? cardDefinition(k)
    let draft = definitionKind(def) == .draft
    if draft || definitionKind(def) == .invalid { return ([], []) }
    if kind(k) == .collect {
      let r = resolution[k]
      return ([PortData(name: "in", typeName: r?.inputs.first { $0.name == "in" }?.typeName)],
              [PortData(name: "out", typeName: r?.outputs.first { $0.name == "out" }?.typeName)])
    }
    if definition == nil, !draft, let r = resolution[k] {
      return (r.inputs.map { PortData(name: $0.name, typeName: $0.typeName) },
              r.outputs.map { PortData(name: $0.name, typeName: $0.typeName) })
    }
    // Not resolved yet (unsaved) or a working copy: declared ports.
    let ins = (def?["inputs"]?.array ?? []).compactMap { i -> PortData? in
      guard let n = i["name"]?.string else { return nil }
      return PortData(name: n, typeName: resolution[k]?.inputs.first { $0.name == n }?.typeName)
    }
    let outs = resolution[k]?.outputs.map { PortData(name: $0.name, typeName: $0.typeName) } ?? []
    return (ins, outs)
  }

  func cardDescription(_ k: CardKey) -> String? {
    if let d = cardMeta(k)?["description"]?.string, !d.isEmpty { return d }
    return nil
  }

  /// What a Card says about itself on hover: a Draft's summary and content.
  func cardDetails(_ k: CardKey) -> (description: String?, lines: [String]) {
    var lines: [String] = []
    let id = layoutKey(k)
    let names = groups(in: Array(path(k).dropLast())).compactMap { group -> String? in
      guard group["cards"]?.array?.contains(where: { $0.string == id }) == true else { return nil }
      return group["name"]?.string ?? String(localized: "グループ")
    }
    if !names.isEmpty {
      let list = names.joined(separator: " / ")
      lines.append(String(localized: "所属グループ　\(list)"))
    }
    if kind(k) == .draft, let c = cardMeta(k)?["content"]?.string, !c.isEmpty { lines.append(c) }
    lines += openComments(k).map {
      $0.author == "agent" ? String(localized: "コメント（Agent）: \($0.text)") : String(localized: "コメント: \($0.text)")
    }
    return (cardDescription(k), lines)
  }

  /// Whether a wire is drawn dotted: either end is a Draft, with no code
  /// behind it yet (`to` is nil at the bar of a Card in Card's outputs or inputs).
  func isDraftWire(from: CardKey, to: CardKey?) -> Bool {
    kind(from) == .draft || to.map { kind($0) == .draft } ?? false
  }

  /// Whether a Card does not run because it needs a Draft's output: a
  /// connected input fed by a Draft or a Card waiting on one (the core
  /// leaves the same Cards out of a run).
  private func waitsOnDraft(_ k: CardKey, waiting: Set<String>?) -> Bool {
    let parts = path(k)
    return (waiting ?? draftWaiting(in: Array(parts.dropLast()))).contains(parts.last ?? k)
  }

  /// Card ids of a scope that do not run because of a Draft.
  func draftWaiting(in scope: [String]) -> Set<String> {
    let ids = cards(in: scope).compactMap { $0["id"]?.string }
    var waits = Set(ids.filter { kind(key(scope + [$0])) == .draft })
    guard !waits.isEmpty else { return [] }
    let conns = connections(in: scope)
    var changed = true
    while changed {
      changed = false
      for id in ids where !waits.contains(id) {
        let k = key(scope + [id])
        let sources = conns.filter { $0["to"]?["card"]?.string == id }
          .compactMap { $0["from"]?["card"]?.string }
        let blocked = kind(k) == .merge
          ? !sources.isEmpty && sources.allSatisfy(waits.contains)
          : sources.contains(where: waits.contains)
        if blocked {
          waits.insert(id)
          changed = true
        }
      }
    }
    return waits
  }

  /// Stages of the latest invocation (nil before any run of the Card).
  func stageProgress(_ k: CardKey) -> StageProgress? {
    guard let s = cardStates[k], s.invocation > 0 else { return nil }
    return .of(s, code: kind(k) == .code)
  }

  // Presentation: each UI combines the inner Cards' states itself, not hostd.
  /// State of a Card in Card from the Cards inside it: failed or running
  /// when one of them is, succeeded when every one that ran succeeded.
  func compositeState(_ k: CardKey) -> Tsugumi_Data_CardState? {
    let inner = Set(cardStates.keys).union(resolution.keys).filter { $0.hasPrefix(k + "/") }.compactMap(canvasCardState)
    guard !inner.isEmpty else { return nil }
    if inner.contains(.failed) { return .failed }
    if inner.contains(.cancelled) { return .cancelled }
    if inner.contains(where: { [.running, .preparing].contains($0) }) { return .running }
    if runActive && inner.contains(where: { [.waiting, .ready].contains($0) }) { return .running }
    if inner.contains(.blocked) { return .blocked }
    return .succeeded
  }

  /// The inner Card and port exposed by a Card in Card.
  func boundaryEndpoint(_ k: CardKey, port: String, output: Bool) -> (CardKey, String)? {
    guard let ep = boundary(k)?[output ? "outputs" : "inputs"]?[port],
          let c = ep["card"]?.string, let p = ep["port"]?.string else { return nil }
    return (key(path(k) + [c]), p)
  }

  func boundaryInputSource(_ scope: [String], port: String) -> (CardKey, String)? {
    guard let container = scope.last else { return nil }
    let parent = Array(scope.dropLast())
    let links = connections(in: parent).filter { $0["to"]?["card"]?.string == container && $0["to"]?["port"]?.string == port }
    guard links.count == 1, let from = links[0]["from"]?["card"]?.string, let output = links[0]["from"]?["port"]?.string else { return nil }
    return (key(parent + [from]), output)
  }

  private func recordsIO(_ card: CardKey, definition: JSONValue? = nil) -> Bool {
    let def = definition ?? cardDefinition(card)
    guard ![.draft, .invalid, .subgraph].contains(definitionKind(def)) else { return false }
    if let policy = def?["recordIO"]?.string, policy != "project" { return policy == "on" }
    guard let prefix = projectPrefix(Array(path(card).dropLast())) else { return false }
    return (prefix.isEmpty ? project : externals[prefix]?.project)?["recordIO"]?.bool == true
  }

  /// Follow a subgraph's output through its boundary to the producer.
  private func recordsOutput(_ card: CardKey, _ port: String) -> Bool {
    if kind(card) == .subgraph {
      guard let (inner, output) = boundaryEndpoint(card, port: port, output: true) else { return false }
      return recordsOutput(inner, output)
    }
    return recordsIO(card)
  }

  /// An input to a nested project can come from its parent's input boundary.
  private func recordedBoundarySource(_ scope: [String], _ port: String) -> Bool {
    if let (source, output) = boundaryInputSource(scope, port: port) { return recordsOutput(source, output) }
    let parent = Array(scope.dropLast())
    guard let container = scope.last, !parent.isEmpty,
          let entry = boundary(key(parent))?["inputs"]?.object?.first(where: {
            $0.1["card"]?.string == container && $0.1["port"]?.string == port
          }) else { return false }
    return recordedBoundarySource(parent, entry.0)
  }

  func canvasWiring(in scope: [String]) -> [CardKey: CardWiring] {
    var result: [CardKey: CardWiring] = [:]
    for wire in connections(in: scope) {
      guard let source = wire["from"]?["card"]?.string, let dest = wire["to"]?["card"]?.string else { continue }
      let from = key(scope + [source]), to = key(scope + [dest])
      let output = wire["from"]?["port"]?.string ?? ""
      result[from, default: CardWiring()].outputs.insert(output)
      result[to, default: CardWiring()].inputs.insert(wire["to"]?["port"]?.string ?? "")
      if !recordsOutput(from, output) { result[to]?.hasUnrecordedSource = true }
    }
    if !scope.isEmpty, let ports = boundary(key(scope)) {
      for (name, ep) in ports["inputs"]?.object ?? [] {
        guard let id = ep["card"]?.string, let port = ep["port"]?.string else { continue }
        let card = key(scope + [id])
        result[card, default: CardWiring()].inputs.insert(port)
        if !recordedBoundarySource(scope, name) { result[card]?.hasUnrecordedSource = true }
      }
      for (_, ep) in ports["outputs"]?.object ?? [] {
        guard let id = ep["card"]?.string, let port = ep["port"]?.string else { continue }
        result[key(scope + [id]), default: CardWiring()].outputs.insert(port)
      }
    }
    return result
  }

  /// A subgraph exposes the actual recorded value of its inner port.
  func hasRecordedValue(_ card: CardKey, port: String, output: Bool) -> Bool {
    if kind(card) == .subgraph {
      guard let (inner, name) = boundaryEndpoint(card, port: port, output: output) else { return false }
      return hasRecordedValue(inner, port: name, output: output)
    }
    if let batch = executionBatch(card), batch.executionList && batch.complete && !batch.failed && batch.invocationCount == 0 {
      return false
    }
    let state = cardStates[card]
    return (output ? state?.recordedOutputs : state?.recordedInputs)?.contains(port) == true
  }

  func nodeData(_ k: CardKey, definition: JSONValue? = nil, notes: JSONValue? = nil,
                outputs: [PortData]? = nil, wiring: CardWiring? = nil, waiting: Set<String>? = nil) -> CardNodeData {
    let kind = definition.map(definitionKind) ?? self.kind(k)
    let state = cardStates[k]
    let batch = executionBatch(k)
    let executionList = batch?.executionList == true
    let empty = executionList && batch?.complete == true && batch?.failed == false && batch?.invocationCount == 0
    let diags = resolution[k]?.diagnostics ?? []
    let ports = portData(k, definition: definition)
    let def = definition ?? cardDefinition(k)
    let m = notes ?? cardMeta(k)
    let editedTitle = m?["title"]?.string
    let title = editedTitle.flatMap { $0.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ? nil : $0 } ?? displayName(k)
    var summary = m?["description"]?.string
    // What a Draft shows on its Card is what it says it will do.
    if kind == .draft, let content = m?["content"]?.string, !content.isEmpty { summary = content }
    let errors = diags.filter(\.error).map(\.message)
    let invalid = kind == .invalid && errors.isEmpty ? [String(localized: "Card の定義を読めません")] : []
    if summary?.isEmpty ?? true { summary = nil }
    let editing = kind == .draft && inlineDraft?.card == k
    let wires = wiring ?? canvasWiring(in: Array(path(k).dropLast()))[k] ?? CardWiring()
    func marks(_ ports: [PortData], output: Bool) -> [PortData] {
      let connected = output ? wires.outputs : wires.inputs
      return visualPorts(k, ports, output: output).map { port in
        PortData(name: port.name, typeName: port.typeName, connected: connected.contains(port.name),
                 recorded: hasRecordedValue(k, port: port.name, output: output))
      }
    }
    let recording: CardRecording
    if !recordsIO(k, definition: def) { recording = .off }
    else if wires.hasUnrecordedSource { recording = .liveSources }
    else if def?["reuseWorker"]?.bool == true { recording = .residentWorker }
    else { recording = .savedSources }
    let pending = preparingCards[k]
    let progress: StageProgress? = pending != nil ? .preparing : (empty ? nil : stageProgress(k))
    let detail = state?.transfer ?? state.flatMap(ExecutionActivityText.init)?.short ?? state?.executionState?.pendingLabel
    let runningStage = state?.state == .running || state?.state == .preparing ? state?.stage : nil
    let activity = pending?.progressLabel(code: true)
      ?? runningStage?.progressLabel(code: kind == .code, detail: detail, shown: progress?.current?.stage) ?? detail
    return CardNodeData(
      title: title, kind: kind,
      symbol: kind.displaySymbol(def?["symbol"]?.string),
      summary: summary, inputs: marks(ports.inputs, output: false), outputs: marks(outputs ?? ports.outputs, output: true),
      result: state == nil && kind != .draft && waitsOnDraft(k, waiting: waiting) ? String(localized: "Draft のため実行しない") : nil,
      activity: activity,
      state: pending != nil ? .preparing : (kind == .subgraph ? compositeState(k) : canvasCardState(k)), executionList: executionList, stage: progress,
      invocation: empty ? 0 : state?.invocation ?? 0, runContinues: runActive, runMark: (state != nil || batch != nil ? runMark(runStatus) : nil),
      reusedOutput: state?.reusedRun?.isEmpty == false,
      failure: state.flatMap { $0.state == .failed || $0.state == .blocked ? ($0.failure ?? $0.state.label) : nil },
      notStarted: state.flatMap { $0.state == .failed ? $0.notStarted : nil },
      // The core's clock, on this Mac's.
      endedAt: state?.endedAt.map { Date(timeIntervalSince1970: Double($0 + (coreClockOffset ?? 0)) / 1000) },
      seconds: state.flatMap { s in s.endedAt.flatMap { e in s.startedAt.map { Double(max(0, e - $0)) / 1000 } } },
      errors: errors + invalid, warnings: diags.filter { !$0.error }.map(\.message),
      permissions: CardPermission.of(def),
      draftEditing: editing,
      portGrid: AppPreferences.shared.showGrid ? AppPreferences.shared.gridSize : nil,
      recording: recording,
      openComments: CardComment.list(in: m).filter { !$0.resolved }.count,
      liveness: state.flatMap { $0.livenessText(now: coreNow()) },
      activityDetail: state?.reusedRun.map { String(localized: "Run \($0) の出力を再利用") } ?? state.flatMap(ExecutionActivityText.init)?.text,
      worker: state?.executionService.flatMap { $0.isEmpty ? nil : $0 == "local" ? String(localized: "プロジェクトの実行環境") : $0 })
  }

  /// Where a Card is drawn: with the grid on, one saved off the grid (placed
  /// before the grid was on, or under another spacing) is shown on the nearest
  /// line, so its ports are on the grid too. Nothing is saved until it is moved.
  func placedPosition(_ k: CardKey) -> CGPoint {
    let p = position(k), prefs = AppPreferences.shared
    return prefs.showGrid ? CGPoint(x: snapToGrid(p.x, prefs.gridSize), y: snapToGrid(p.y, prefs.gridSize)) : p
  }

  // Shown ports and their order (layout.bin inputOrder / outputOrder) are
  // presentation: each UI works them out itself rather than asking hostd.
  private func visualPorts(_ k: CardKey, _ ports: [PortData], output: Bool) -> [PortData] {
    guard [.code, .draft, .subgraph, .merge].contains(kind(k)) else { return ports }
    let saved = layout(of: Array(path(k).dropLast()))["cards"]?[layoutKey(k)]?[output ? "outputOrder" : "inputOrder"]?.array?.compactMap(\.string) ?? []
    return orderedPorts(ports, saved: saved)
  }

  func geometry(_ k: CardKey) -> CardGeometry { CardGeometry(nodeData(k, wiring: CardWiring())) }
}

func orderedPorts(_ ports: [PortData], saved: [String]) -> [PortData] {
  var rank: [String: Int] = [:]
  for (i, name) in saved.enumerated() where rank[name] == nil { rank[name] = i }
  return ports.enumerated().sorted {
    (rank[$0.element.name] ?? saved.count + $0.offset) < (rank[$1.element.name] ?? saved.count + $1.offset)
  }.map(\.element)
}
