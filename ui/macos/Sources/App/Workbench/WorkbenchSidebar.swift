import AppKit
import SwiftUI
import TsugumiRPC

/// Left column: workflow hierarchy, new Cards (each with a definition folder
/// of its own) and the Cards shown in the current scope.
struct WorkbenchSidebar: View {
  @Environment(\.openSettings) private var openSettings
  let workspace: Workspace
  let session: ProjectSession
  let tab: WorkflowTab
  let onSwitchProject: (() -> Void)?
  @State private var search = ""
  @State private var defSearch = ""
  /// Expanded tree nodes; kept across searches and reloads.
  @State private var expanded: Set<String> = ["origin:"]
  @State private var importError: String?

  var body: some View {
    VStack(spacing: 0) {
      if let onSwitchProject {
        homeButton(onSwitchProject)
      }
      // Keep the recursive tree and the changing Card groups out of an
      // NSTableView delegate update. Only materialize rows near the viewport.
      ScrollViewReader { proxy in
        ScrollView {
          LazyVStack(alignment: .leading, spacing: 5) {
            ScopeRow(workspace: workspace, session: session, tab: tab, scope: [])
            TextField("Card を検索（名前・説明）", text: $search)
              .textFieldStyle(.roundedBorder)
            VisibleCards(session: session, tab: tab, proxy: proxy, search: search)
              .id(tab.id)
            HStack {
              Text("Card を追加")
              Spacer()
              Button { importProject() } label: { Image(systemName: "square.and.arrow.down.on.square") }
                .buttonStyle(.borderless)
                .disabled(!session.isEditable)
                .help("他のプロジェクトを取り込む（externals にコピーして Card in Card として置きます）")
                .accessibilityLabel("プロジェクトを取り込む")
            }
            .sidebarHeading()
            definitions
          }
          .padding(.horizontal, 12).padding(.vertical, 6)
        }
      }
      .background(.regularMaterial)
      .safeAreaInset(edge: .bottom, spacing: 0) {
        // The settings window (⌘,) at this project's settings. The versions
        // open from the status bar's revision.
        HStack {
          Button {
            ProjectSettingsPane.open(session, with: openSettings)
          } label: {
            Image(systemName: "gearshape").font(.system(size: 16)).frame(width: 30, height: 28)
              .contentShape(Rectangle())
          }
            .buttonStyle(.borderless)
            .help("このプロジェクトの設定（設定ウインドウの「このプロジェクト」）")
            .accessibilityLabel("プロジェクトの設定")
            .guideTarget("project_settings")
          Spacer()
          StatusBar(workspace: workspace, session: session, tab: tab, projectInfo: true)
        }
        .padding(.leading, 6).padding(.trailing, 8).padding(.vertical, 4)
      }
    }
    .alert("取り込めませんでした", isPresented: Binding(get: { importError != nil }, set: { if !$0 { importError = nil } })) {
      Button("OK", role: .cancel) {}
    } message: { Text(importError ?? "") }
  }

  /// Externals of this project: their definitions (copied into the scope as
  /// new Cards) and the external itself (a new Card in Card, a copy of its own).
  @ViewBuilder private var definitions: some View {
    let exts = session.externals.keys.filter { $0.split(separator: "/").count == 2 }.sorted()
    if !exts.isEmpty || !session.unplacedDefinitions.isEmpty {
      TextField("検索", text: $defSearch).textFieldStyle(.roundedBorder)
    }
    ForEach(exts, id: \.self) { prefix in
      let subgraph = prefix.split(separator: "/").last.map(String.init) ?? prefix
      let name = session.displayName(key([subgraph]))
      let ids = (session.external(prefix)?.definitions.keys.sorted() ?? [])
        .filter { defSearch.isEmpty || $0.localizedCaseInsensitiveContains(defSearch) || session.displayName(key([subgraph, $0])).localizedCaseInsensitiveContains(defSearch) || name.localizedCaseInsensitiveContains(defSearch) }
      DisclosureGroup(isExpanded: Binding(get: { expanded.contains(prefix) || !defSearch.isEmpty },
                                          set: { if $0 { expanded.insert(prefix) } else { expanded.remove(prefix) } })) {
        row(symbol: definitionIcon(session.cardDefinition(key([subgraph]))), title: String(localized: "\(name) 全体（Card in Card）"),
            drag: DefinitionDrag.externalPrefix + prefix,
            help: String(localized: "このプロジェクト全体のコピーを Card in Card として置きます")) {
          Task { await placeExternal(prefix) }
        }
        ForEach(ids, id: \.self) { id in
          let d = session.external(prefix)?.definitions[id]
          row(symbol: definitionIcon(d?.card), title: session.displayName(key([subgraph, id])),
              drag: DefinitionDrag.externalDefinitionPrefix + prefix + "\n" + id,
              help: String(localized: "定義をこのプロジェクトの definitions にコピーして Card を置きます")) {
            Task { await placeCopy(prefix, id) }
          }
        }
      } label: {
        Label(name, systemImage: "shippingbox").lineLimit(1)
      }
    }
    // Definition folders without a Card (left over).
    let unplaced = session.unplacedDefinitions.filter { defSearch.isEmpty || (session.displayName(key([$0])).localizedCaseInsensitiveContains(defSearch) || $0.localizedCaseInsensitiveContains(defSearch)) }
    if !unplaced.isEmpty {
      DisclosureGroup(isExpanded: Binding(get: { expanded.contains("unplaced") || !defSearch.isEmpty },
                                          set: { if $0 { expanded.insert("unplaced") } else { expanded.remove("unplaced") } })) {
        ForEach(unplaced, id: \.self) { id in
          row(symbol: definitionIcon(session.definitions[id]), title: session.displayName(key([id])), drag: DefinitionDrag.prefix + id,
              help: String(localized: "ダブルクリックまたは Canvas へドラッグして配置")) { place(id) }
            .contextMenu {
              Button("Canvas に配置") { place(id) }.disabled(!session.isEditable)
              Button("削除", role: .destructive) { session.removeDefinition(id) }.disabled(!session.isEditable)
            }
        }
      } label: {
        Label("配置されていない定義", systemImage: "tray").font(.callout).foregroundStyle(.secondary)
      }
    }
  }

  /// The title above the scroll view, outside its title-bar edge effect; it
  /// returns to Home.
  private func homeButton(_ action: @escaping () -> Void) -> some View {
    Button(action: action) {
      Text(verbatim: "Tsugumi").font(.title2.weight(.semibold))
        .frame(height: 44)
        .padding(.horizontal, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .contentShape(Rectangle())
    }
    .buttonStyle(.plain)
    .help(tip(String(localized: "Home へ戻る"), .home))
    .accessibilityLabel("Home へ戻る")
    .guideTarget("home")
  }

  private func row(symbol: String, title: String, drag: String, help: String, add: @escaping () -> Void) -> some View {
    HStack(spacing: 6) {
      cardSymbolImage(symbol).foregroundStyle(.secondary).frame(width: 16)
      Text(title).lineLimit(1)
      Spacer()
    }
    .contentShape(Rectangle())
    .draggable(drag)
    .onTapGesture(count: 2) { if session.isEditable { add() } }
    .help(help + String(localized: "（ダブルクリックまたは Canvas へドラッグ）"))
    .contextMenu { Button("Canvas に追加") { add() }.disabled(!session.isEditable) }
  }

  private var dropPoint: CGPoint {
    let cam = session.cameras[key(tab.scope)] ?? (40, 40, 1)
    return CGPoint(x: (240 - cam.x) / cam.zoom, y: (160 - cam.y) / cam.zoom)
  }

  private func place(_ id: String) {
    guard session.isEditable, tab.scope.isEmpty else { return }
    tab.selection = [session.placeDefinition(id, at: dropPoint)]
  }

  private func placeCopy(_ prefix: String, _ id: String) async {
    if let k = await session.placeDefinitionCopy(prefix: prefix, id: id, in: tab.scope, at: dropPoint) { tab.selection = [k] }
  }

  private func placeExternal(_ prefix: String) async {
    if let k = await session.placeExternalCopy(from: prefix, in: tab.scope, at: dropPoint) { tab.selection = [k] }
  }

  /// Chooses a Tsugumi project folder and takes it in as a Card in Card.
  private func importProject() {
    let p = NSOpenPanel()
    p.canChooseDirectories = true
    p.canChooseFiles = false
    p.prompt = String(localized: "取り込む")
    p.message = String(localized: "取り込む Tsugumi のプロジェクト（tsugumi.json のあるフォルダ）を選んでください。externals にコピーされ、元のフォルダとは連動しません。")
    guard p.runModal() == .OK, let url = p.url else { return }
    Task {
      do { tab.selection = [try await session.importProject(from: url, in: tab.scope, at: dropPoint)] }
      catch { importError = (error as? RPCFailure)?.diagnostic ?? "\(error)" }
    }
  }
}

/// Dragging onto the canvas: a template makes a new Card, a definition
/// folder without a Card is placed (carried as prefixed strings).
enum DefinitionDrag {
  static let prefix = "tsugumi-definition:"
  /// A definition of an external ("<folder>\n<id>"), copied as a new Card.
  static let externalDefinitionPrefix = "tsugumi-external-definition:"
  /// An external itself, copied as a new Card in Card.
  static let externalPrefix = "tsugumi-external:"
  static func id(_ s: String) -> String? { s.hasPrefix(prefix) ? String(s.dropFirst(prefix.count)) : nil }

}

private extension View {
  func sidebarHeading() -> some View {
    font(.callout.weight(.semibold)).foregroundStyle(.secondary).padding(.top, 10)
  }
}

/// One scope in the hierarchy, with its child workflows.
struct ScopeRow: View {
  @Environment(\.openWindow) private var openWindow
  let workspace: Workspace
  let session: ProjectSession
  let tab: WorkflowTab
  let scope: [String]
  @State private var expanded = true

  var body: some View {
    let children = session.childScopes(of: scope)
    let current = tab.scope == scope
    let row = HStack {
      Image(systemName: scope.isEmpty ? "square.stack.3d.up.fill" : "square.stack.3d.up")
        .foregroundStyle(current ? Color.accentColor : .secondary)
      Text(session.scopeName(scope)).fontWeight(current ? .semibold : .regular).lineLimit(1)
      Spacer()
      if current { Text("表示中").font(.caption2).foregroundStyle(.secondary) }
    }
    .contentShape(Rectangle())
    .onTapGesture { tab.enter(scope) }
    .contextMenu {
      Button("このタブで開く") { tab.enter(scope) }
      Button("新しいタブで開く") { workspace.openTab(scope) }
      Button("別ウインドウで開く") { openWindow(id: "workflow", value: WorkflowRef(path: session.identity.url.path, scope: scope)) }
    }
    if children.isEmpty {
      row
    } else {
      DisclosureGroup(isExpanded: $expanded) {
        ForEach(children, id: \.self) { c in
          ScopeRow(workspace: workspace, session: session, tab: tab, scope: c)
        }
      } label: { row }
    }
  }
}

/// Ranges follow display order, including grouped Cards. The canvas may
/// replace the selection between keyboard or pointer events.
struct SidebarSelection {
  private var anchor: CardKey?
  private var cursor: CardKey?

  func next(in order: [CardKey], selected: Set<CardKey>, down: Bool) -> CardKey? {
    guard !order.isEmpty else { return nil }
    let current = cursor.flatMap { selected.contains($0) ? order.firstIndex(of: $0) : nil }
      ?? order.firstIndex(where: selected.contains)
    let index = current.map { min(max(0, $0 + (down ? 1 : -1)), order.count - 1) } ?? (down ? 0 : order.count - 1)
    return order[index]
  }

  mutating func select(_ k: CardKey, in order: [CardKey], selected: Set<CardKey>, extend: Bool, toggle: Bool) -> Set<CardKey> {
    var selected = selected
    let base = anchor.flatMap { selected.contains($0) ? $0 : nil } ?? order.first(where: selected.contains)
    if extend, let base, let a = order.firstIndex(of: base), let b = order.firstIndex(of: k) {
      anchor = base
      selected = Set(order[min(a, b)...max(a, b)])
    } else {
      anchor = k
      selected = toggle ? selected.symmetricDifference([k]) : [k]
    }
    cursor = k
    return selected
  }
}

/// The Cards of the current scope, under the headings of their visual
/// groups. A row selects its Card and moves the canvas to it; a composite
/// Card has an explicit "Open".
struct VisibleCards: View {
  let session: ProjectSession
  let tab: WorkflowTab

  let proxy: ScrollViewProxy
  var search = ""
  @State private var navigation = SidebarSelection()
  @FocusState private var focused: Bool

  var body: some View {
    let query = search.trimmingCharacters(in: .whitespacesAndNewlines)
    let ids = session.cards(in: tab.scope).compactMap { $0["id"]?.string }.filter { id in
      let k = key(tab.scope + [id])
      return query.isEmpty || id.localizedCaseInsensitiveContains(query) ||
        session.displayName(k).localizedCaseInsensitiveContains(query) ||
        session.cardDescription(k)?.localizedCaseInsensitiveContains(query) == true
    }
    let available = Set(ids)
    let groups = session.groups(in: tab.scope).compactMap { g -> (id: String, title: String, members: [String])? in
      guard let id = g["id"]?.string else { return nil }
      let members = (g["cards"]?.array ?? []).compactMap(\.string).filter(available.contains)
      guard !members.isEmpty else { return nil }
      return (id, g["name"]?.string ?? String(localized: "グループ"), members)
    }
    let members = groups.flatMap(\.members)
    let grouped = Set(members)
    let rest = ids.filter { !grouped.contains($0) }
    let order = (members + rest).map { key(tab.scope + [$0]) }
    LazyVStack(alignment: .leading, spacing: 2) {
      if ids.isEmpty { Text("Card はありません").foregroundStyle(.secondary) }
      ForEach(groups, id: \.id) { group in
        Label(group.title, systemImage: "rectangle.3.group")
          .font(.caption.weight(.semibold)).foregroundStyle(.secondary)
        ForEach(group.members, id: \.self) { id in row(id, indent: true, order: order) }
      }
      ForEach(rest, id: \.self) { id in row(id, indent: !groups.isEmpty, order: order) }
    }
    .focusable(!order.isEmpty)
    .focused($focused)
    .focusEffectDisabled()
    .onKeyPress(keys: [.upArrow, .downArrow]) { press in
      guard let k = navigation.next(in: order, selected: tab.selection, down: press.key == .downArrow) else { return .ignored }
      select(k, in: order, extend: press.modifiers.contains(.shift), toggle: false)
      proxy.scrollTo(k)
      return .handled
    }
  }

  private func row(_ id: String, indent: Bool, order: [CardKey]) -> some View {
    let k = key(tab.scope + [id])
    let selected = tab.selection.contains(k)
    return VisibleCardRow(session: session, tab: tab, cardKey: k)
      .padding(.leading, indent ? 10 : 0)
      .padding(.horizontal, 6).padding(.vertical, 4)
      .background(selected ? Color.accentColor.opacity(focused ? 0.3 : 0.16) : .clear, in: RoundedRectangle(cornerRadius: 6))
      .contentShape(Rectangle())
      .onTapGesture {
        focused = true
        let flags = NSEvent.modifierFlags
        select(k, in: order, extend: flags.contains(.shift), toggle: flags.contains(.command))
      }
      .accessibilityAddTraits(selected ? [.isSelected, .isButton] : .isButton)
      .accessibilityAction { select(k, in: order, extend: false, toggle: false) }
      .id(k)
  }

  private func select(_ k: CardKey, in order: [CardKey], extend: Bool, toggle: Bool) {
    tab.selection = navigation.select(k, in: order, selected: tab.selection, extend: extend, toggle: toggle)
    if tab.selection.contains(k) {
      NotificationCenter.default.post(name: .canvasReveal, object: tab.id, userInfo: ["card": k])
    }
  }
}

/// A Card of the current scope: name, kind and run state.
struct VisibleCardRow: View {
  let session: ProjectSession
  let tab: WorkflowTab
  let cardKey: CardKey

  var body: some View {
    let state = session.cardStates[cardKey]
    let errors = session.resolution[cardKey]?.diagnostics.filter(\.error).count ?? 0
    let kind = session.kind(cardKey)
    HStack(spacing: 6) {
      cardSymbolImage(definitionIcon(session.cardDefinition(cardKey)))
        .foregroundStyle(.secondary).frame(width: 14)
      Text(session.displayName(cardKey)).lineLimit(1)
      Spacer()
      if errors > 0 {
        Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(.yellow).help("問題 \(errors) 件")
      }
      if let state {
        let failed = state.state == .failed || state.state == .blocked
        HStack(spacing: 2) {
          CardStateMark(state: state.state, size: 10)
          if state.invocation > 0 {
            Text("#\(state.invocation)").font(.caption2.monospacedDigit()).foregroundStyle(failed ? StagePalette.failed : .secondary)
          }
        }
        .help("\(state.state.label)（実行 #\(state.invocation)）")
      }
      if kind == .subgraph {
        Button("開く") { tab.enter(path(cardKey)) }
          .buttonStyle(.borderless).font(.caption)
          .help("Card in Card の中を表示（読み取り専用。編集は externals のプロジェクトを単体で開いて行います）")
      }
    }
    .contentShape(Rectangle())
    .accessibilityElement(children: .combine)
    .accessibilityLabel("\(session.displayName(cardKey)), \(kind.label), \(state.map { $0.state.label } ?? String(localized: "未実行"))")
  }
}
