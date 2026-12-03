import AppKit
import SwiftUI
import TsugumiRPC

// Cards are drawn at the screen scale (sizes and fonts multiplied by the
// zoom) instead of being scaled as a bitmap, and placed on whole device
// pixels, so text stays sharp at any zoom. Ports, wires, the selection and
// hit-testing all use the same geometry and the same world → screen mapping.

/// The canvas's grid of dots, which follows the camera by itself.
struct CanvasDots: View {
  let session: ProjectSession
  let scope: CardKey
  let shown: Bool
  let spacing: Double

  var body: some View {
    let camera = session.cameras[scope] ?? (40, 40, 1)
    CanvasGrid(camera: CanvasCamera(x: camera.x, y: camera.y, zoom: camera.zoom),
               show: shown, size: spacing)
  }
}

/// A part of the canvas that is drawn again only when what it shows changes
/// (`key`), not at every move of the canvas: its place is given outside of it.
/// The content's closures are those of when the key last changed, so the key
/// names everything they depend on that is not read when they are called.
/// Without a key it is drawn again every time.
struct Settled<Key: Equatable, Content: View>: View, @MainActor Equatable {
  let key: Key?
  @ViewBuilder let content: () -> Content

  static func == (a: Self, b: Self) -> Bool { a.key != nil && a.key == b.key }

  var body: some View { content() }
}

extension View {
  /// Places a view drawn at screen scale (`size` × `zoom`) with its top-left
  /// corner at `topLeft` (screen units), using the same coordinates as the wires.
  func placeScaled(at topLeft: CGPoint, size: CGSize, zoom: Double) -> some View {
    let w = size.width * zoom, h = size.height * zoom
    return frame(width: w, height: h).position(x: topLeft.x + w / 2, y: topLeft.y + h / 2)
  }

  /// Places a view of `size` world units (frames, notes, groups) laid out at
  /// screen size: the view draws itself at `canvasZoom` (fonts and spacing
  /// times the zoom), so text stays sharp at any zoom (nothing is scaled up
  /// as a bitmap).
  func place(at topLeft: CGPoint, size: CGSize, zoom: Double) -> some View {
    frame(width: size.width * zoom, height: size.height * zoom, alignment: .topLeading)
      .environment(\.canvasZoom, CGFloat(zoom))
      .position(x: topLeft.x + size.width * zoom / 2, y: topLeft.y + size.height * zoom / 2)
  }
}

// MARK: - Self-contained canvas (previews)

struct CanvasItem: Identifiable, Equatable {
  var id: String
  var data: CardNodeData
  var origin: CGPoint
}

struct CanvasWire: Equatable {
  var from: String
  var fromPort: String
  var to: String
  var toPort: String
  var active = false
}

/// A small canvas with the main canvas' Card view, wires, selection, drag
/// and zoom, over local state only (it never edits a project).
/// It frames its Cards once they are there and again when `fitKey` or its
/// size changes, until the user moves or zooms it.
struct CanvasSurface: View {
  @Binding var items: [CanvasItem]
  var wires: [CanvasWire]
  var grid = true
  var gridSize: Double = 20
  var animateWires = false
  var fitKey: String = ""
  var maxZoom: Double = 1
  @State private var camera = CanvasCamera()
  @State private var selection: Set<String> = []
  @State private var drag: (id: String, offset: CGSize)?
  @State private var zoomStart: Double?
  @State private var userAdjusted = false
  @State private var lastPan: CGSize?

  var body: some View {
    GeometryReader { geo in
      ZStack(alignment: .topLeading) {
        CanvasGrid(camera: camera, show: grid, size: gridSize)
          .background(Color(nsColor: .textBackgroundColor))
          .contentShape(Rectangle())
          .onTapGesture { selection = [] }
          .gesture(DragGesture(minimumDistance: 2).onChanged { v in
            userAdjusted = true
            camera.x += v.translation.width - (lastPan?.width ?? 0)
            camera.y += v.translation.height - (lastPan?.height ?? 0)
            lastPan = v.translation
          }.onEnded { _ in lastPan = nil })
        WireLayer(wires: wireDraws, animate: animateWires, zoom: camera.zoom)
        ForEach(items) { item in
          CardNodeView(data: data(item), zoom: camera.zoom, selected: selection.contains(item.id))
            .placeScaled(at: camera.screen(origin(item)), size: CardGeometry(data(item)).size,
                         zoom: camera.zoom)
            .gesture(DragGesture(minimumDistance: 2, coordinateSpace: .named("canvas"))
              .onChanged { v in
                userAdjusted = true
                if !selection.contains(item.id) { selection = [item.id] }
                drag = (item.id, v.translation)
              }
              .onEnded { v in
                for i in items.indices where selection.contains(items[i].id) {
                  items[i].origin.x += v.translation.width / camera.zoom
                  items[i].origin.y += v.translation.height / camera.zoom
                }
                drag = nil
              })
            .onTapGesture { selection = NSEvent.modifierFlags.contains(.shift) ? selection.symmetricDifference([item.id]) : [item.id] }
        }
        HStack(spacing: 4) {
          Button { userAdjusted = true; camera.zoom(to: camera.zoom / 1.2, around: CGPoint(x: geo.size.width / 2, y: geo.size.height / 2)) } label: {
            Image(systemName: "minus.magnifyingglass")
          }
          .help("縮小")
          Text("\(Int((camera.zoom * 100).rounded()))%").font(.caption.monospacedDigit()).frame(minWidth: 36)
          Button { userAdjusted = true; camera.zoom(to: camera.zoom * 1.2, around: CGPoint(x: geo.size.width / 2, y: geo.size.height / 2)) } label: {
            Image(systemName: "plus.magnifyingglass")
          }
          .help("拡大")
          Button { userAdjusted = false; fit(geo.size) } label: { Image(systemName: "arrow.up.left.and.down.right.magnifyingglass") }
            .help("全体表示")
        }
        .buttonStyle(.borderless)
        .controlSize(.small)
        .padding(3)
        .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 6))
        .padding(6)
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .bottomTrailing)
      }
      .coordinateSpace(name: "canvas")
      .clipped()
      .gesture(MagnifyGesture().onChanged { v in
        userAdjusted = true
        if zoomStart == nil { zoomStart = camera.zoom }
        camera.zoom(to: (zoomStart ?? 1) * v.magnification, around: CGPoint(x: geo.size.width / 2, y: geo.size.height / 2))
      }.onEnded { _ in zoomStart = nil })
      // Framing waits for the Cards; later content updates do not re-centre
      // a view the user moved or zoomed.
      .onAppear { fit(geo.size) }
      .onChange(of: itemsBox) { if !userAdjusted { fit(geo.size) } }
      .onChange(of: geo.size) { if !userAdjusted { fit(geo.size) } }
      .onChange(of: fitKey) { userAdjusted = false; fit(geo.size) }
    }
  }

  /// Bounding box of the Cards (re-framed when a Card appears or changes size).
  private var itemsBox: CGRect {
    items.reduce(CGRect.null) { $0.union(CGRect(origin: placed($1), size: CardGeometry(data($1)).size)) }
  }

  private var wireDraws: [WireDraw] {
    var router = WireRouter(obstacles: items.map { CGRect(origin: origin($0), size: CardGeometry(data($0)).size) })
    let routes = router.routeAll(wires.map { (a: point($0.from, $0.fromPort, output: true), b: point($0.to, $0.toPort, output: false)) })
    return zip(wires, routes).map { w, world in
      WireDraw(path: world.applying(camera.transform), style: w.active ? .active : .normal)
    }
  }

  private func data(_ item: CanvasItem) -> CardNodeData {
    var d = item.data
    for wire in wires {
      if wire.from == item.id, let i = d.outputs.firstIndex(where: { $0.name == wire.fromPort }) {
        d.outputs[i].connected = true
      }
      if wire.to == item.id, let i = d.inputs.firstIndex(where: { $0.name == wire.toPort }) {
        d.inputs[i].connected = true
      }
    }
    d.portGrid = grid ? gridSize : nil
    return d
  }

  private func placed(_ item: CanvasItem) -> CGPoint {
    grid ? CGPoint(x: snapToGrid(item.origin.x, gridSize), y: snapToGrid(item.origin.y, gridSize)) : item.origin
  }

  private func origin(_ item: CanvasItem) -> CGPoint {
    var o = placed(item)
    if let d = drag, selection.contains(item.id) {
      o.x += d.offset.width / camera.zoom
      o.y += d.offset.height / camera.zoom
    }
    return o
  }

  /// A port in world units.
  private func point(_ id: String, _ port: String, output: Bool) -> CGPoint {
    guard let item = items.first(where: { $0.id == id }) else { return .zero }
    let o = origin(item), p = CardGeometry(data(item)).port(port, output: output)
    return CGPoint(x: o.x + p.x, y: o.y + p.y)
  }

  private func fit(_ size: CGSize) {
    guard !items.isEmpty, size.width > 0 else { return }
    camera.fit(itemsBox, in: size, insets: EdgeInsets(top: 4, leading: 4, bottom: 30, trailing: 4), maxZoom: maxZoom, margin: 24)
  }
}

/// Dot grid behind a canvas.
struct CanvasGrid: View {
  let camera: CanvasCamera
  let show: Bool
  let size: Double

  var body: some View {
    Canvas { ctx, sz in
      guard show else { return }
      var step = size * camera.zoom
      guard step.isFinite, step > 0 else { return }
      // Every coarser grid is a subset of the finer one, anchored at the
      // same world origin. Dot size and contrast stay constant.
      let minimumSpacing = min(size, 12)
      while step < minimumSpacing { step *= 2 }
      var x = camera.x.truncatingRemainder(dividingBy: step)
      let dot = Path(ellipseIn: CGRect(x: 0, y: 0, width: 1.6, height: 1.6))
      while x < sz.width {
        var y = camera.y.truncatingRemainder(dividingBy: step)
        while y < sz.height {
          ctx.fill(dot.offsetBy(dx: x, dy: y), with: .color(.secondary.opacity(0.35)))
          y += step
        }
        x += step
      }
    }
  }
}

/// Sample Cards for previews of appearance settings.
enum PreviewSamples {
  static func items() -> [CanvasItem] {
    func port(_ n: String) -> PortData { PortData(name: n, typeName: "t.Number") }
    let input = CardNodeData(title: String(localized: "初期値"), kind: .code, summary: nil,
                             inputs: [], outputs: [port("value")],
                             state: .succeeded, invocation: 1)
    var step = CardNodeData(title: String(localized: "n / 2"), kind: .code,
                            summary: String(localized: "偶数を半分にする"), inputs: [port("number")], outputs: [port("next")],
                            state: .running, invocation: 3, runContinues: true)
    step.stage = StageProgress(items: [
      .init(stage: .build, status: .reused), .init(stage: .execute, status: .running), .init(stage: .validate, status: .pending),
    ])
    let gate = CardNodeData(title: String(localized: "合流"), kind: .merge, summary: nil,
                            inputs: [port("value"), port("next")], outputs: [port("out")])
    let out = CardNodeData(title: String(localized: "結果"), kind: .code, summary: nil,
                           inputs: [port("in")], outputs: [], state: .succeeded, invocation: 1)
    return [
      CanvasItem(id: "input", data: input, origin: CGPoint(x: 0, y: 0)),
      CanvasItem(id: "step", data: step, origin: CGPoint(x: 0, y: 150)),
      CanvasItem(id: "gate", data: gate, origin: CGPoint(x: 26, y: 300)),
      CanvasItem(id: "out", data: out, origin: CGPoint(x: 0, y: 460)),
    ]
  }

  static let wires = [
    CanvasWire(from: "input", fromPort: "value", to: "step", toPort: "number", active: true),
    CanvasWire(from: "step", fromPort: "next", to: "gate", toPort: "value"),
    CanvasWire(from: "gate", fromPort: "out", to: "out", toPort: "in"),
  ]
}
