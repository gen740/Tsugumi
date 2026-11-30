import Foundation
import TsugumiAgentClient
import TsugumiRPC

/// The layout operations made from the canvas scene of a ProjectSession:
/// arrange, untangle, move, port order and junctions, and what a marquee
/// touches. Each Card's node (ports, size, placement) is worked out by the
/// canvas itself (Canvas/CardNode.swift).
extension ProjectSession {
  func noteRect(_ n: JSONValue) -> CGRect {
    CGRect(x: n["x"]?.double ?? 0, y: n["y"]?.double ?? 0, width: n["width"]?.double ?? 240, height: n["height"]?.double ?? 120)
  }

  /// What a marquee (world units) touches in a scope.
  func marqueeItems(_ r: CGRect, in scope: [String]) -> (cards: Set<CardKey>, notes: Set<String>) {
    let keys = cards(in: scope).compactMap { $0["id"]?.string }.map { key(scope + [$0]) }
    return (Set(keys.filter { r.intersects(CGRect(origin: placedPosition($0), size: geometry($0).size)) }),
            Set(notes(in: scope).filter { r.intersects(noteRect($0)) }.compactMap { $0["id"]?.string }))
  }

  /// Moves a selection (world units) as one edit: one save, one undo. Layout
  /// only: no computation is re-resolved for a move. Ports around the moved Cards
  /// are then reordered in the same undo step when that removes wire crossings. With a grid (`snap`) the
  /// Cards go by whole grids from where they are drawn, and what moves with them
  /// goes by the same step, so the arrangement stays. Notes alone
  /// land on whole numbers, as when dragged alone.
  @discardableResult
  func moveSelection(cards: Set<CardKey>, notes: Set<String>, by moved: CGSize, snap: Double?) -> Task<Void, Never> {
    let scope = cards.first.map { Array(path($0).dropLast()) } ?? scopeHolding("notes", notes.first ?? "") ?? []
    let body = Tsugumi_Host_ProjectMoveT()
    body.projectPath = (projectPrefix(scope) ?? "").trimmingCharacters(in: CharacterSet(charactersIn: "/"))
    body.cards = cards.map { layoutKey($0) }.sorted(); body.notes = notes.sorted()
    body.dx = moved.width; body.dy = moved.height; body.snap = snap ?? 0; body.scene = layoutScene(scope)
    return enqueueOperation(.projectmove, body: body)
  }

  /// The host applies the measured layout in one operation with undo; the
  /// canvases of the scope then show all of the arranged graph.
  func arrange(_ scope: [String]) async {
    guard let prefix = projectPrefix(scope) else { return }
    let body = Tsugumi_Host_ProjectLayoutT()
    body.projectPath = prefix.isEmpty ? "" : String(prefix.dropLast())
    body.action = .arrange
    body.scene = layoutScene(scope)
    do {
      try await operate(.projectlayout, body: body)
      NotificationCenter.default.post(name: .canvasArranged, object: self, userInfo: ["scope": scope])
    } catch { notice = .error(error.localizedDescription) }
  }

  /// Measurements only. Geometry and saved port order belong to presentation;
  /// all decisions that rewrite the layout are made by the host service.
  func layoutScene(_ scope: [String]) -> Tsugumi_Host_LayoutSceneT {
    let scene = Tsugumi_Host_LayoutSceneT()
    scene.grid = AppPreferences.shared.gridSize
    scene.snap = AppPreferences.shared.showGrid
    let ids = cards(in: scope).compactMap { $0["id"]?.string }
    scene.cards = ids.map { id in
      let k = key(scope + [id]), g = geometry(k), at = placedPosition(k)
      func ports(_ names: [String], output: Bool) -> [Tsugumi_Host_LayoutPortT?] {
        names.map { name in
          let p = g.port(name, output: output), v = Tsugumi_Host_LayoutPortT()
          v.name = name; v.x = p.x; v.y = p.y
          return v
        }
      }
      let c = Tsugumi_Host_LayoutCardT()
      c.id = id; c.x = at.x; c.y = at.y; c.width = g.size.width; c.height = g.size.height
      // Unnamed visual anchors locate Draft wires without declaring Card ports.
      c.inputs = ports(kind(k) == .draft ? [""] : g.inputs, output: false)
      c.outputs = ports(kind(k) == .draft ? [""] : g.outputs, output: true)
      c.reorderable = [.code, .subgraph].contains(kind(k))
      return c
    }
    scene.wires = connections(in: scope).compactMap { c in
      guard let from = c["from"]?["card"]?.string, let to = c["to"]?["card"]?.string else { return nil }
      let w = Tsugumi_Host_LayoutWireT()
      w.from = from; w.fromPort = c["from"]?["port"]?.string ?? ""
      w.to = to; w.toPort = c["to"]?["port"]?.string ?? ""
      return w
    }
    scene.notes = notes(in: scope).compactMap { n in
      guard let id = n["id"]?.string else { return nil }
      let b = Tsugumi_Host_LayoutBoxT()
      b.id = id; b.x = n["x"]?.double ?? 0; b.y = n["y"]?.double ?? 0
      b.width = n["width"]?.double ?? 240; b.height = n["height"]?.double ?? 120
      return b
    }
    func bar(_ side: String) -> Tsugumi_Host_LayoutBarT? {
      guard !scope.isEmpty else { return nil }
      let b = Tsugumi_Host_LayoutBarT()
      b.ends = (boundary(key(scope))?[side]?.object ?? []).compactMap { name, endpoint in
        guard let card = endpoint["card"]?.string, let port = endpoint["port"]?.string else { return nil }
        let e = Tsugumi_Host_LayoutBarEndT()
        e.name = name; e.card = card; e.port = port
        return e
      }
      let at = boundaryPosition(scope, side)
      b.x = at.map { Double($0.x) }; b.y = at.map { Double($0.y) }
      return b
    }
    scene.inputs = bar("inputs"); scene.outputs = bar("outputs")
    return scene
  }

  /// Reduces crossings while keeping all positions, as one undo step.
  func untangle(_ scope: [String]) async {
    guard let prefix = projectPrefix(scope) else { return }
    let body = Tsugumi_Host_ProjectLayoutT()
    body.projectPath = prefix.isEmpty ? "" : String(prefix.dropLast())
    body.action = .untangle
    body.scene = layoutScene(scope)
    do { try await operate(.projectlayout, body: body) }
    catch { notice = .error(error.localizedDescription) }
  }

  /// Whether the canvas shows this Card's ports in an order of its own.
  func hasPortOrder(_ k: CardKey) -> Bool {
    let entry = layout(of: Array(path(k).dropLast()))["cards"]?[layoutKey(k)]
    return !(entry?["inputOrder"]?.array ?? []).isEmpty || !(entry?["outputOrder"]?.array ?? []).isEmpty
  }

  /// Back to the declared order of the ports, in one undo step.
  @discardableResult
  func resetPortOrder(_ keys: Set<CardKey>) -> Task<Void, Never> {
    let targets = keys.filter { hasPortOrder($0) }
    if targets.isEmpty { return Task {} }
    var edits: [Tsugumi_Host_ProjectEditT] = []
    for k in targets.sorted() {
      let scope = Array(path(k).dropLast())
      guard let prefix = projectPrefix(scope) else { continue }
      let entry = layout(of: scope)["cards"]?[layoutKey(k)]
      for field in ["inputOrder", "outputOrder"] {
        if let value = entry?[field] {
          edits.append(fieldEdit(prefix + "layout.bin", [.string("cards"), .string(layoutKey(k)), .string(field)], old: value, new: nil))
        }
      }
    }
    return Task { @MainActor in
      do { try await operateFields(edits) }
      catch { notice = .error(error.localizedDescription) }
    }
  }

  // MARK: - Junctions

  /// An output needs this many connected inputs for its wires to branch at a
  /// junction (hostd's layout::junction_inputs): a person may place one from
  /// the Card menu. Arrange places one by itself only from three
  /// (layout::junction_fan).
  static let junctionInputs = 2

  /// The inputs an output of a Card is connected to, each once.
  func fanout(_ k: CardKey, _ port: String) -> Int {
    let scope = Array(path(k).dropLast()), id = path(k).last
    var seen = Set<String>()
    for c in connections(in: scope) where c["from"]?["card"]?.string == id && c["from"]?["port"]?.string == port {
      seen.insert("\(c["to"]?["card"]?.string ?? "")\u{0}\(c["to"]?["port"]?.string ?? "")")
    }
    return seen.count
  }

  /// Where an output's wires split (world units), when it has a junction and
  /// enough inputs for one. Layout only: the connections stay as they are.
  func junction(_ k: CardKey, _ port: String) -> CGPoint? {
    guard fanout(k, port) >= Self.junctionInputs, let j = savedJunction(k, port),
          let x = j["x"]?.double, let y = j["y"]?.double else { return nil }
    return CGPoint(x: x, y: y)
  }

  struct JunctionPlace: Equatable, Identifiable {
    var id: String { "\(card)\u{0}\(port)" }
    let card: CardKey
    let port: String
    let at: CGPoint
  }

  /// The junctions drawn in a scope: of the outputs with enough inputs.
  func junctions(in scope: [String]) -> [JunctionPlace] {
    var inputs: [String: Set<String>] = [:], order: [(String, String)] = []
    for c in connections(in: scope) {
      guard let from = c["from"]?["card"]?.string, let port = c["from"]?["port"]?.string else { continue }
      let id = "\(from)\u{0}\(port)"
      if inputs[id] == nil { order.append((from, port)) }
      inputs[id, default: []].insert("\(c["to"]?["card"]?.string ?? "")\u{0}\(c["to"]?["port"]?.string ?? "")")
    }
    return order.compactMap { from, port in
      let k = key(scope + [from])
      guard (inputs["\(from)\u{0}\(port)"]?.count ?? 0) >= Self.junctionInputs, let j = savedJunction(k, port),
            let x = j["x"]?.double, let y = j["y"]?.double else { return nil }
      return JunctionPlace(card: k, port: port, at: CGPoint(x: x, y: y))
    }
  }

  private func savedJunction(_ k: CardKey, _ port: String) -> JSONValue? {
    let entry = layout(of: Array(path(k).dropLast()))["cards"]?[layoutKey(k)]
    return entry?["junctions"]?.array?.first { $0["port"]?.string == port }
  }

  /// The outputs of a Card whose wires can branch at a junction.
  func junctionOutputs(_ k: CardKey) -> [String] {
    geometry(k).outputs.filter { fanout(k, $0) >= Self.junctionInputs }
  }

  /// Puts an output's junction where Arrange would (hostd's layout::junctions,
  /// `junctionPlace`).
  func addJunction(_ k: CardKey, _ port: String) {
    let scope = Array(path(k).dropLast()), id = path(k).last
    func world(_ c: CardKey, _ name: String, output: Bool) -> CGPoint {
      let o = placedPosition(c), p = geometry(c).port(name, output: output)
      return CGPoint(x: o.x + p.x, y: o.y + p.y)
    }
    let source = world(k, port, output: true)
    let inputs = connections(in: scope).compactMap { c -> CGPoint? in
      guard c["from"]?["card"]?.string == id, c["from"]?["port"]?.string == port,
            let to = c["to"]?["card"]?.string, let tp = c["to"]?["port"]?.string else { return nil }
      let tk = key(scope + [to])
      return instance(tk) == nil ? nil : world(tk, tp, output: false)
    }
    guard !inputs.isEmpty else { return }
    let rects = cards(in: scope).compactMap { $0["id"]?.string }.map { id -> CGRect in
      let c = key(scope + [id])
      return CGRect(origin: placedPosition(c), size: geometry(c).size)
    }
    let grid = CGFloat(AppPreferences.shared.gridSize > 0 ? AppPreferences.shared.gridSize : 20)
    setJunction(k, port, at: Self.junctionPlace(source: source, inputs: inputs, cards: rects,
                                                grid: grid,
                                                snap: AppPreferences.shared.showGrid))
  }

  /// Where an output's junction goes (hostd's layout::junctions, the rule
  /// Arrange uses). Along the flow: in the middle of the free lane between the
  /// output and its nearest input, past the Cards spanning the inputs' width
  /// that reach into it (two grids past the output when no input is further
  /// along), on the grid when snapping. Across it: at the median of the
  /// inputs, moved to the nearer side of a Card it would fall on.
  nonisolated static func junctionPlace(source: CGPoint, inputs: [CGPoint], cards: [CGRect],
                                        grid: CGFloat, snap: Bool) -> CGPoint {
    let along = source.y, across = source.x
    let sides = inputs.map(\.x).sorted()
    let nearest = inputs.map(\.y).min() ?? along
    let low = min(across, sides.first ?? across), high = max(across, sides.last ?? across)
    let extents = cards.map { r in (top: r.minY, bottom: r.maxY, left: r.minX, right: r.maxX) }
    var laneLow = along, laneHigh = nearest
    if nearest > along {
      var moved = true
      while moved {
        moved = false
        for e in extents where e.left < high && e.right > low {
          if e.top <= laneLow && e.bottom > laneLow && e.bottom < laneHigh { laneLow = e.bottom; moved = true }
          if e.top < laneHigh && e.bottom >= laneHigh && e.top > laneLow { laneHigh = e.top; moved = true }
        }
      }
    }
    var at = nearest > along ? laneLow + (laneHigh - laneLow) / 2 : along + 2 * grid
    if snap {
      let snapped = snapToGrid(at, grid)
      if snapped > laneLow && (nearest <= along || snapped < laneHigh) { at = snapped }
    }
    let middle = sides.count / 2
    var side = sides.isEmpty ? across : sides.count % 2 == 1 ? sides[middle] : (sides[middle - 1] + sides[middle]) / 2
    let margin = grid / 2
    for _ in 0...extents.count {
      var moved = false
      for e in extents {
        if at <= e.top || at >= e.bottom || side <= e.left - margin || side >= e.right + margin { continue }
        side = side - (e.left - margin) <= (e.right + margin) - side ? e.left - margin : e.right + margin
        moved = true
      }
      if !moved { break }
    }
    return CGPoint(x: side, y: at)
  }

  /// Moves an output's junction, or removes it (nil), in one undo step.
  func setJunction(_ k: CardKey, _ port: String, at p: CGPoint?) {
    let scope = Array(path(k).dropLast())
    guard let prefix = projectPrefix(scope) else { return }
    queueFields { [self] in
      let old = savedJunction(k, port)
      let new: JSONValue? = p.map { .object([("port", .string(port)), ("x", .real(($0.x * 10).rounded() / 10)),
                                               ("y", .real(($0.y * 10).rounded() / 10))]) }
      if old == nil && new == nil { return [] }
      return [fieldEdit(prefix + "layout.bin", [.string("cards"), .string(layoutKey(k)), .string("junctions"),
                                                .object([("port", .string(port))])], old: old, new: new)]
    }
  }
}
