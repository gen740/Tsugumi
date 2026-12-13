import Foundation
import TsugumiAgentClient
import TsugumiRPC

/// The project as tsugumid confirmed it: its documents, the files it carries
/// (nested projects, notes), the resolved Cards and the derived layout, and
/// how to read them by scope and Card. Deltas are applied in revision order.
extension ProjectSession {
  var definitions: [String: JSONValue] { confirmedDefinitions }
  var definitionMeta: [String: JSONValue] { confirmedDefinitionMeta }
  var sourcePaths: [String] { sources.keys.sorted() }

  func applyResolution(_ res: [Tsugumi_RPC_ResolvedCardT], _ diags: [Tsugumi_Data_DiagnosticT]) {
    var r: [CardKey: ResolvedCard] = [:]
    var all = diags.map(Diagnostic.init)
    for rc in res {
      let p = rc.card.path
      let port = { (x: Tsugumi_Data_PortT) -> PortInfo in
        PortInfo(name: x.name, rootType: x.rootType, mergeMemberTypes: x.mergeMemberTypes.compactMap { $0 })
      }
      let d = rc.diagnostics.compactMap { $0 }.map(Diagnostic.init)
      r[key(p)] = ResolvedCard(inputs: rc.inputs.compactMap { $0 }.map(port),
                               outputs: rc.outputs.compactMap { $0 }.map(port), diagnostics: d,
                               parameters: rc.parameters.compactMap { $0 }.compactMap(CardParameter.init))
      all += d
    }
    resolution = r
    diagnostics = all
  }

  func applyDelta(_ d: Tsugumi_RPC_DocumentDeltaT) {
    documentRevisions.receive(d) { delta in
      applyOrderedDelta(delta)
    }
  }

  func applyOrderedDelta(_ d: Tsugumi_RPC_DocumentDeltaT) {
    guard d.baseRev == rev else {
      if let r = d.rev, r <= rev { return }  // already applied (our own save reply)
      reconnect()
      return
    }
    // What the Agent's save changed, seen against the document before it.
    let presenceBefore = d.origin == "agent" ? presenceSnapshot() : nil
    rev = d.rev ?? rev
    executionRev = d.executionRev ?? executionRev
    if let project = d.project { confirmedProject = project.fileValue }
    if d.layoutChanged { confirmedLayoutBytes = d.layout }
    for def in d.definitionsRemoved.compactMap({ $0 }) {
      confirmedDefinitions[def] = nil
      confirmedDefinitionMeta[def] = nil
    }
    for def in d.definitionsUpsert.compactMap({ $0 }) {
      confirmedDefinitions[def.id] = def.card.fileValue
      confirmedDefinitionMeta[def.id] = Documents.cardNotes(readme: def.readme, comments: def.comments?.fileValue)
    }
    applySources(d.sourcesUpsert.compactMap { $0 }, removed: d.sourcesRemoved.compactMap { $0 })
    confirmedLayout = layout(at: "")
    refreshDerivedLayout()
    applyResolution(d.resolution.compactMap { $0 }, d.diagnostics.compactMap { $0 })
    if let presenceBefore { notePresence(d, before: presenceBefore) }
    project = confirmedProject
    layout = confirmedLayout
  }

  /// Confirmed definitions as definition files (card and meta).
  var confirmedDefinitionDrafts: [String: DefinitionDraft] {
    var d: [String: DefinitionDraft] = [:]
    for (id, c) in confirmedDefinitions { d[id] = DefinitionDraft(card: c, meta: confirmedDefinitionMeta[id]) }
    return d
  }

  func nixPathLock(prefix: String) -> JSONValue? {
    let file = prefix + "tsugumi.lock"
    guard sources[file] != nil, let text = carriedText(file) else { return nil }
    return try? JSONValue.parse(text)
  }

  func refreshExecutionServices() async {
    guard let client, let snapshot = try? await client.inspect(), self.client === client, snapshot.rev == rev else { return }
    applyResolution(snapshot.resolution.compactMap { $0 }, snapshot.diagnostics.compactMap { $0 })
    executionServices = snapshot.executionServices.compactMap { $0 }
  }

  /// The project a scope's Cards are written in: "" for this project,
  /// "externals/<name>/" (nested further) inside a Card in Card; nil when the
  /// scope is not a Card in Card.
  func projectPrefix(_ scope: [String]) -> String? {
    var prefix = ""
    for id in scope {
      guard isSubgraph(prefix: prefix, id: id) else { return nil }
      prefix += "externals/\(id)/"
    }
    return prefix
  }

  /// An external's documents with the draft applied.
  func external(_ prefix: String) -> ExternalProject? {
    return externals[prefix]
  }

  private func graph(_ scope: [String]) -> JSONValue? {
    guard let prefix = projectPrefix(scope) else { return nil }
    return prefix.isEmpty ? project["canvas"] : external(prefix)?.project["canvas"]
  }

  /// Cards of a scope: this project's, or (inside a Card in Card) the external's.
  func cards(in scope: [String]) -> [JSONValue] { graph(scope)?["cards"]?.array ?? [] }

  func connections(in scope: [String]) -> [JSONValue] { graph(scope)?["connections"]?.array ?? [] }

  /// The layout a scope's Cards, notes and groups are kept in, and the key of
  /// a Card there (inside a Card in Card: the external's layout, by Card id).
  func layout(of scope: [String]) -> JSONValue {
    guard let prefix = projectPrefix(scope), !prefix.isEmpty else { return layout }
    return external(prefix)?.layout ?? .object([])
  }

  /// A Card's key in the layout of its scope.
  func layoutKey(_ k: CardKey) -> String { path(k).count > 1 ? (path(k).last ?? k) : k }

  func instance(_ k: CardKey) -> JSONValue? {
    let p = path(k)
    guard let last = p.last else { return nil }
    return cards(in: Array(p.dropLast())).first { $0["id"]?.string == last }
  }

  /// The Card's definition files with the draft applied (its own project's, or the external's).
  func cardDefinitionDraft(_ k: CardKey) -> DefinitionDraft? {
    let p = path(k)
    guard let id = p.last, let prefix = projectPrefix(Array(p.dropLast())) else { return nil }
    if !prefix.isEmpty { return external(prefix)?.definitions[id] }
    guard let card = confirmedDefinitions[id] else { return nil }
    return DefinitionDraft(card: card, meta: confirmedDefinitionMeta[id])
  }

  /// The Card's settings (its _card.json).
  func cardDefinition(_ k: CardKey) -> JSONValue? {
    cardDefinitionDraft(k)?.card
  }

  /// The Card's notes: {title, description, content, comments}.
  func cardMeta(_ k: CardKey) -> JSONValue? { cardDefinitionDraft(k)?.meta }

  /// The external project of a Card in Card ("externals/<name>/…"), if it is one.
  func cardExternal(_ k: CardKey) -> String? {
    let p = path(k)
    guard let id = p.last, let prefix = projectPrefix(Array(p.dropLast())) else { return nil }
    return isSubgraph(prefix: prefix, id: id) ? prefix + "externals/\(id)/" : nil
  }

  private func isSubgraph(prefix: String, id: String) -> Bool {
    let card = prefix.isEmpty ? definitions[id] : external(prefix)?.definitions[id]?.card
    return definitionKind(card) == .subgraph
  }

  /// The folder of the Card's definition, project relative ("definitions/<id>/").
  func definitionDir(_ k: CardKey) -> String? {
    let p = path(k)
    guard let id = p.last, let prefix = projectPrefix(Array(p.dropLast())) else { return nil }
    return prefix + "definitions/\(id)/"
  }

  /// A Card in Card's ports: its external's boundary.
  func boundary(_ k: CardKey) -> JSONValue? {
    guard let ext = cardExternal(k) else { return nil }
    guard let boundary = external(ext)?.project["boundary"] else { return nil }
    return .object(["inputs", "outputs"].map { side in
      (side, .object((boundary[side]?.array ?? []).compactMap { port in
        port["name"]?.string.map { ($0, port) }
      }))
    })
  }

  // MARK: - Comments on a Card (its _comments.json)

  /// What the user asks of this Card, in the order written.
  func comments(_ k: CardKey) -> [CardComment] { CardComment.list(in: cardMeta(k)) }

  /// Comments not resolved yet.
  func openComments(_ k: CardKey) -> [CardComment] { comments(k).filter { !$0.resolved } }

  func changeRequests(_ k: CardKey) -> [CardComment] { openComments(k).filter { !$0.finding } }

  /// The Cards of a scope with change requests not resolved yet.
  func cardsWithOpenComments(in scope: [String]) -> [CardKey] {
    cards(in: scope).compactMap { $0["id"]?.string }.map { key(scope + [$0]) }.filter { !changeRequests($0).isEmpty }
  }

  @discardableResult
  func refreshDerivedLayout(prefix: String = "") -> Task<Void, Never> {
    let graph = prefix.isEmpty ? confirmedProject : externals[prefix]?.project ?? .object([])
    let saved = prefix.isEmpty ? confirmedLayout : externals[prefix]?.layout ?? .object([])
    let definitions = prefix.isEmpty ? confirmedDefinitionDrafts : externals[prefix]?.definitions ?? [:]
    layoutTasks[prefix]?.cancel()
    let task = Task { [weak self, prepareLayout] in
      do {
        try Task.checkCancellation()
        let text = try await prepareLayout(graph.serialized(), saved.serialized(),
          definitions.mapValues { $0.card.serialized() })
        guard let self, !Task.isCancelled else { return }
        let currentGraph = prefix.isEmpty ? confirmedProject : externals[prefix]?.project ?? .object([])
        let currentLayout = prefix.isEmpty ? confirmedLayout : externals[prefix]?.layout ?? .object([])
        let currentDefinitions = prefix.isEmpty ? confirmedDefinitionDrafts : externals[prefix]?.definitions ?? [:]
        guard graph == currentGraph, saved == currentLayout,
          definitions == currentDefinitions else { return }
        derivedLayouts[prefix] = try JSONValue.parse(text)
      } catch {
        guard let self, !Task.isCancelled else { return }
        derivedLayouts[prefix] = nil
        notice = .error(error.localizedDescription)
      }
    }
    layoutTasks[prefix] = task
    return task
  }

  /// Waits for the placement inputs currently shown in this scope.
  func waitForPlacement(_ k: CardKey) async -> Bool {
    let scope = Array(path(k).dropLast())
    while true {
      guard let prefix = projectPrefix(scope), instance(k) != nil else { return false }
      let saved = layout(of: scope)["cards"]?[layoutKey(k)]
      if saved?["x"]?.double != nil, saved?["y"]?.double != nil { return true }
      let layout = layoutTasks[prefix]
      await layout?.value
      if layout != layoutTasks[prefix] { continue }
      return projectPrefix(scope) == prefix && instance(k) != nil &&
        derivedLayouts[prefix]?["cards"]?[layoutKey(k)] != nil
    }
  }

  func position(_ k: CardKey) -> CGPoint {
    let scope = Array(path(k).dropLast())
    let key = layoutKey(k)
    let saved = layout(of: scope)["cards"]?[key]
    if let x = saved?["x"]?.double, let y = saved?["y"]?.double {
      return CGPoint(x: x, y: y)
    }
    let derived = derivedLayouts[projectPrefix(scope) ?? ""]?["cards"]?[key]
    return CGPoint(x: derived?["x"]?.double ?? 0, y: derived?["y"]?.double ?? 0)
  }

  /// The text of a carried file.
  private func carriedText(_ path: String) -> String? {
    sourceDocuments[path].map { String(decoding: $0, as: UTF8.self) }
  }

  /// The layout view of a project ("" or "externals/<p>/…"): its layout.bin
  /// and the text of its notes.
  func layout(at prefix: String) -> JSONValue {
    var notes: [String: String] = [:]
    for path in sourceDocuments.keys {
      guard let id = Documents.noteId(prefix: prefix, path: path),
            path.dropFirst(prefix.count).split(separator: "/").count == 2 else { continue }
      notes[id] = carriedText(path) ?? ""
    }
    return Documents.layoutView(prefix.isEmpty ? confirmedLayoutBytes : sourceDocuments[prefix + "layout.bin"] ?? [], notes: notes)
  }

  func applySources(_ upserts: [Tsugumi_RPC_SourceInfoT], removed: [String]) {
    var changed = false
    for path in removed {
      sources[path] = nil
      if sourceDocuments.removeValue(forKey: path) != nil { changed = true }
    }
    for source in upserts {
      sources[source.path] = (source.hash ?? "", source.sizeBytes ?? 0)
      // A carried file: a nested project's documents or a note (which may be empty).
      let notes = source.path.range(of: "notes/", options: .backwards).map { String(source.path[..<$0.lowerBound]) } ?? ""
      guard !source.document.isEmpty || Documents.noteId(prefix: notes, path: source.path) != nil else { continue }
      changed = true
      sourceDocuments[source.path] = source.document
    }
    guard changed else { return }
    func json(_ path: String) -> JSONValue? {
      guard let text = carriedText(path) else { return nil }
      do { return try JSONValue.parse(text) } catch { notice = .error("\(path): \(error.localizedDescription)"); return nil }
    }
    var found: [String: ExternalProject] = [:]
    for path in sourceDocuments.keys where path.hasSuffix("/tsugumi.json") {
      let prefix = String(path.dropLast("tsugumi.json".count))
      guard let project = json(path) else { continue }
      found[prefix] = ExternalProject(project: project, layout: layout(at: prefix), definitions: [:])
    }
    for path in sourceDocuments.keys where path.hasSuffix("/_card.json") {
      guard let card = json(path) else { continue }
      let dir = path.dropLast("_card.json".count)
      let parent = dir.dropLast()
      guard let split = parent.lastIndex(of: "/") else { continue }
      let id = String(parent[parent.index(after: split)...])
      let prefix = String(parent[...split].dropLast("definitions/".count))
      found[prefix]?.definitions[id] = DefinitionDraft(
        card: card, meta: Documents.cardNotes(readme: carriedText(String(dir) + "README.md"), comments: carriedText(String(dir) + "_comments.json").flatMap { try? JSONValue.parse($0) }))
    }
    let previous = externals
    externals = found
    for prefix in previous.keys where found[prefix] == nil {
      derivedLayouts[prefix] = nil
      layoutTasks.removeValue(forKey: prefix)?.cancel()
    }
    for (prefix, next) in found where previous[prefix] != next {
      refreshDerivedLayout(prefix: prefix)
    }
  }

  func kind(_ k: CardKey) -> CardKind { definitionKind(cardDefinitionDraft(k)?.card) }

  /// The human name; exact addresses keep the permanent identifier.
  /// A Card's name: its id, the only name it has.
  func displayName(_ k: CardKey) -> String { cardMeta(k)?["title"]?.string ?? path(k).last ?? k }

  /// A human-readable path. Tools and evidence links use the original segments.
  func displayPath(_ segments: [String]) -> String {
    segments.indices.map { displayName(key(Array(segments.prefix($0 + 1)))) }.joined(separator: "/")
  }

  func scopeName(_ scope: [String]) -> String {
    scope.isEmpty ? (project["name"]?.string ?? identity.url.lastPathComponent) : displayName(key(scope))
  }

  /// The Cards in Card of a scope, for the hierarchy.
  func childScopes(of scope: [String]) -> [[String]] {
    cards(in: scope).compactMap { c in
      guard let id = c["id"]?.string, cardExternal(key(scope + [id])) != nil else { return nil }
      return scope + [id]
    }
  }

  /// Definition folders of this project that no Card uses (copied from
  /// another project, or left over).
  var unplacedDefinitions: [String] {
    let used = Set(cards(in: []).compactMap { $0["id"]?.string })
    return Set(definitions.keys).subtracting(used).sorted()
  }

  /// Source bytes as the draft sees them.
  func sourceBytes(_ p: String) async throws -> Data {
    guard let rpc else { throw RPCError.disconnected }
    return try await rpc.readFile(path: p, atRev: rev)
  }

  func notes(in scope: [String]) -> [JSONValue] {
    (layout(of: scope)["notes"]?.array ?? []).filter { ($0["scope"]?.string ?? "") == "" }
  }

  /// The scope whose layout holds a note or group (ids are unique).
  func scopeHolding(_ field: String, _ id: String) -> [String]? {
    func has(_ l: JSONValue) -> Bool { (l[field]?.array ?? []).contains { $0["id"]?.string == id } }
    if has(layout) { return [] }
    var queue: [[String]] = childScopes(of: [])
    while let sc = queue.first {
      queue.removeFirst()
      if has(layout(of: sc)) { return sc }
      queue += childScopes(of: sc)
    }
    return nil
  }

  func note(_ id: String) -> JSONValue? {
    guard let sc = scopeHolding("notes", id) else { return nil }
    return (layout(of: sc)["notes"]?.array ?? []).first { $0["id"]?.string == id }
  }

  func groups(in scope: [String]) -> [JSONValue] {
    (layout(of: scope)["groups"]?.array ?? []).filter { ($0["scope"]?.string ?? "") == "" }
  }

  /// Where a scope's boundary ports are drawn (inside a Card in Card).
  func boundaryPosition(_ scope: [String], _ side: String) -> CGPoint? {
    guard let v = layout(of: scope)["boundary"]?[side], let x = v["x"]?.double, let y = v["y"]?.double else { return nil }
    return CGPoint(x: x, y: y)
  }
}
