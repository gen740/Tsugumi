import Foundation
import TsugumiAgentClient
import TsugumiRPC

/// What changes the project's structure: Cards (new, copied, imported,
/// placed, removed), wires, Cards in Card, comments, canvas notes and groups.
/// Each is one hostd operation; identifiers come from the core.
extension ProjectSession {
  func updateNixPathLock(prefix: String, name: String? = nil) async throws {
    let update = Tsugumi_Host_ProjectUpdateNixPathLockT()
    update.projectPath = prefix.isEmpty ? nil : String(prefix.dropLast())
    update.name = name
    try await operate(.projectupdatenixpathlock, body: update, record: false)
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
    let id = try await reserveReference(.comment, scope: k)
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

  /// Places a definition folder no Card uses as its Card (the same name).
  @discardableResult
  func placeDefinition(_ id: String, at point: CGPoint) -> CardKey {
    selectionOperation(.place, cards: [key([id])], in: [], at: point)
    return key([id])
  }

  private func selectionOperation(_ action: Tsugumi_Host_ProjectSelectionAction, cards: Set<CardKey>, notes: Set<String> = [], in scope: [String], connections: [JSONValue]? = nil, at point: CGPoint = .zero) {
    guard let prefix = projectPrefix(scope) else { return }
    let body = Tsugumi_Host_ProjectSelectionT()
    body.projectPath = prefix.trimmingCharacters(in: CharacterSet(charactersIn: "/")); body.action = action
    body.cards = cards.map { layoutKey($0) }.sorted(); body.notes = notes.sorted()
    body.connections = (connections ?? []).map { Tsugumi_Host_StructuredValueT.fromDocument($0) }; body.x = point.x; body.y = point.y
    _ = enqueueOperation(.projectselection, body: body)
  }

  // MARK: - Cards and connections

  /// Runs an asynchronous canvas edit and presents any failure in the workbench.
  func performCardEdit(_ operation: @escaping @MainActor () async throws -> Void) {
    Task { do { try await operation() } catch { notice = .error(error.localizedDescription) } }
  }

  /// All new identifiers come from the core, including unsaved nested projects.
  func newCardId(_ name: String, in scope: [String] = []) async throws -> String {
    guard let prefix = projectPrefix(scope) else { throw RPCFailure(kind: .invalidPath, diagnostic: "unknown Card scope") }
    let id: String
    if let cardIdProvider { id = try await cardIdProvider(name, prefix) }
    else {
      guard let rpc else { throw RPCError.disconnected }
      id = try await rpc.cardId(name: name, projectPath: prefix).id
    }
    guard validName(id) else { throw RPCFailure(kind: .invalidPath, diagnostic: "Invalid Card id from allocator") }
    guard projectPrefix(scope) == prefix else { throw RPCFailure(kind: .invalidPath, diagnostic: "Card scope changed") }
    return id
  }

  /// The host saves the definition and placement together.
  @discardableResult
  func addCard(template t: DefinitionTemplate, in scope: [String], at point: CGPoint, name: String? = nil,
               automaticPlacement: Bool = false) async throws -> CardKey {
    let id = try await newCardId(name ?? t.baseName, in: scope)
    let body = Tsugumi_Host_ProjectCreateCardT()
    body.projectPath = (projectPrefix(scope) ?? "").trimmingCharacters(in: CharacterSet(charactersIn: "/"))
    body.id = id; body.kind = t.kind
    body.x = point.x; body.y = point.y; body.automaticPlacement = automaticPlacement
    try await operate(.projectcreatecard, body: body)
    forgetResult(key(scope + [id]))
    return key(scope + [id])
  }

  func listTemplates() async throws -> [Tsugumi_Host_TemplateEntryT] {
    guard let projectId else { throw RPCError.disconnected }
    let request = Tsugumi_Host_TemplateListRequestT()
    request.projectId = projectId
    let reply: Tsugumi_Host_TemplateListT = try await CoreHostClient.shared.hostCall(.templatelistrequest, request)
    return reply.entries.compactMap { $0 }
  }

  func copyTemplate(_ template: Tsugumi_Host_TemplateEntryT, in scope: [String], at point: CGPoint) async throws {
    guard let prefix = projectPrefix(scope) else {
      throw RPCFailure(kind: .invalidPath, diagnostic: "Unknown Card scope")
    }
    let body = Tsugumi_Host_ProjectTemplateCopyT()
    body.projectPath = prefix.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
    body.store = template.store
    body.name = template.name
    body.x = point.x
    body.y = point.y
    try await operate(.projecttemplatecopy, body: body)
  }

  func addTemplate(_ addition: Tsugumi_Host_TemplateAddT, to store: Tsugumi_Host_TemplateStore) async throws {
    if store == .project {
      try await operate(.templateadd, body: addition)
    } else {
      let request = Tsugumi_Host_HostTemplateAddRequestT()
      request.addition = addition
      let _: Tsugumi_Service_AcknowledgementT = try await CoreHostClient.shared.hostCall(.hosttemplateaddrequest, request)
    }
  }

  @discardableResult
  func placeExternalCopy(from: String, in scope: [String], at point: CGPoint) async -> CardKey? {
    let base = from.split(separator: "/").last.map(String.init) ?? "sub"
    do {
      let id = try await newCardId(base, in: scope)
      let item = Tsugumi_Host_ProjectCopyItemT()
      item.from = from; item.id = id; item.x = point.x; item.y = point.y
      try await copyCards([item], in: scope)
      return key(scope + [id])
    } catch { notice = .error(error.localizedDescription); return nil }
  }

  @discardableResult
  func placeDefinitionCopy(prefix: String, id: String, in scope: [String], at point: CGPoint) async -> CardKey? {
    do {
      let newId = try await newCardId(id, in: scope)
      let item = Tsugumi_Host_ProjectCopyItemT()
      item.from = prefix + "definitions/\(id)/"; item.id = newId; item.x = point.x; item.y = point.y
      try await copyCards([item], in: scope)
      return key(scope + [newId])
    } catch { notice = .error(error.localizedDescription); return nil }
  }

  @discardableResult
  func importProject(from folder: URL, in scope: [String], at point: CGPoint) async throws -> CardKey {
    let id = try await newCardId(folder.lastPathComponent, in: scope)
    let body = Tsugumi_Host_ProjectImportT()
    body.projectPath = (projectPrefix(scope) ?? "").trimmingCharacters(in: CharacterSet(charactersIn: "/"))
    body.path = folder.path; body.id = id; body.x = point.x; body.y = point.y
    try await operate(.projectimport, body: body)
    forgetResult(key(scope + [id]))
    return key(scope + [id])
  }

  private func copyCards(_ items: [Tsugumi_Host_ProjectCopyItemT], in scope: [String], connections: Bool = false) async throws {
    let body = Tsugumi_Host_ProjectCopyT()
    body.projectPath = (projectPrefix(scope) ?? "").trimmingCharacters(in: CharacterSet(charactersIn: "/"))
    body.items = items.map(Optional.some); body.copyConnections = connections
    try await operate(.projectcopy, body: body)
    for item in items { forgetResult(key(scope + [item.id])) }
  }

  func duplicate(_ keys: Set<CardKey>, in scope: [String]) async -> Set<CardKey> {
    guard !keys.isEmpty, keys.allSatisfy({ Array(path($0).dropLast()) == scope }), let prefix = projectPrefix(scope) else { return [] }
    do {
      var items: [Tsugumi_Host_ProjectCopyItemT] = []
      for k in keys.sorted() {
        guard let old = path(k).last else { continue }
        let item = Tsugumi_Host_ProjectCopyItemT()
        item.from = prefix + "definitions/\(old)/"; item.id = try await newCardId(old, in: scope)
        items.append(item)
      }
      try await copyCards(items, in: scope, connections: true)
      return Set(items.map { key(scope + [$0.id]) })
    } catch { notice = .error(error.localizedDescription); return [] }
  }

  func deleteCards(_ keys: Set<CardKey>, in scope: [String]) {
    selectionOperation(.delete, cards: keys, in: scope)
  }

  func connect(from: (CardKey, String), to: (CardKey, String), in scope: [String]) async throws {
    guard let fromId = path(from.0).last, let toId = path(to.0).last, let prefix = projectPrefix(scope), isEditable else { return }
    guard validName(fromId), validName(toId), [from.1, to.1].allSatisfy({ $0.isEmpty || validName($0) }) else { return }
    let body = Tsugumi_Host_ProjectConnectT()
    body.projectPath = prefix.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
    body.fromCard = fromId; body.fromPort = from.1; body.toCard = toId; body.toPort = to.1
    try await operate(.projectconnect, body: body)
  }

  func removeConnection(at index: Int, in scope: [String]) {
    let wires = connections(in: scope)
    guard wires.indices.contains(index) else { return }
    removeConnections([wires[index]], in: scope)
  }

  func removeConnections(_ list: [JSONValue], in scope: [String]) {
    if !list.isEmpty { selectionOperation(.removeconnections, cards: [], in: scope, connections: list) }
  }

  func disconnect(_ k: CardKey, inputs: Bool, in scope: [String]) {
    selectionOperation(inputs ? .disconnectinputs : .disconnectoutputs, cards: [k], in: scope)
  }

  @discardableResult
  func setParam(_ k: CardKey, _ name: String, _ literal: String, expectedRev: UInt64) async throws -> UInt64 {
    let edit = Tsugumi_Host_ProjectRewriteParamLiteralT()
    edit.card = cardPath(path(k))
    edit.name = name
    edit.literal = literal
    edit.expectedRev = expectedRev
    return try await operate(.projectrewriteparamliteral, body: edit).rev ?? rev
  }

  /// Moves the selected Cards into a new Card in Card: a new external project
  /// (externals/<name>/) with their definitions and the wires between them.
  /// Wires crossing the selection become its boundary ports, so the graph
  /// The host moves the complete selected definition/external closure.
  @discardableResult
  func makeSubgraph(_ keys: Set<CardKey>, in scope: [String], name: String = "sub") async -> CardKey? {
    guard !keys.isEmpty, keys.allSatisfy({ Array(path($0).dropLast()) == scope }), let prefix = projectPrefix(scope) else { return nil }
    do {
      let id = try await newCardId(name, in: scope)
      let body = Tsugumi_Host_ProjectMakeSubgraphT()
      body.projectPath = prefix.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
      body.cards = keys.compactMap { path($0).last }.sorted(); body.id = id
      try await operate(.projectmakesubgraph, body: body)
      return key(scope + [id])
    } catch { notice = .error(error.localizedDescription); return nil }
  }

  // MARK: - Layout: notes and groups

  func reserveReference(_ kind: Tsugumi_Host_IdentifierKind, scope: String = "") async throws -> String {
    let project = projectId
    var occupied: [String] = []
    if kind == .comment { occupied = comments(scope).map(\.id) }
    else {
      var queue: [[String]] = [[]]
      while !queue.isEmpty {
        let at = queue.removeFirst()
        occupied += (layout(of: at)[kind == .note ? "notes" : "groups"]?.array ?? []).compactMap { $0["id"]?.string }
        queue += childScopes(of: at)
      }
    }
    if let referenceIdProvider { return try await referenceIdProvider(kind, scope, occupied) }
    guard let project else { throw RPCError.disconnected }
    let reply = try await CoreHostClient.shared.call("IdentifierReserveRequest", ["project_id": project, "kind": kind, "scope": scope, "occupied": occupied])
    guard projectId == project, connected, let id = reply["id"] as? String else { throw RPCError.disconnected }
    return id
  }

  func addNote(in scope: [String], at p: CGPoint, card: CardKey? = nil) async throws -> String {
    let id = try await reserveReference(.note)
    var note = JSONValue.object([
      ("id", .string(id)), ("scope", .string("")), ("text", .string(String(localized: "メモ"))), ("color", .string("yellow")),
      ("x", .real(p.x)), ("y", .real(p.y)), ("width", .real(240)), ("height", .real(120)),
    ])
    if let card { note["card"] = .string(layoutKey(card)) }
    try await operateLayoutEntity(scope, "notes", id, old: nil, new: note)
    return id
  }

  private func operateLayoutEntity(_ scope: [String], _ field: String, _ id: String, old: JSONValue?, new: JSONValue?) async throws {
    guard let prefix = projectPrefix(scope) else { return }
    try await operateFields([fieldEdit(prefix + "layout.bin", [.string(field), .object([("id", .string(id))])], old: old, new: new)])
  }

  func updateNote(_ id: String, _ fn: @escaping (inout JSONValue) -> Void) {
    queueFields { [self] in
      guard let scope = scopeHolding("notes", id), let prefix = projectPrefix(scope), let before = note(id) else {
        throw RPCFailure(kind: .notFound, diagnostic: "Unknown note: \(id)")
      }
      var after = before; fn(&after)
      return [fieldEdit(prefix + "layout.bin", [.string("notes"), .object([("id", .string(id))])], old: before, new: after)]
    }
  }

  func removeNote(_ id: String) {
    queueFields { [self] in
      guard let scope = scopeHolding("notes", id), let prefix = projectPrefix(scope), let before = note(id) else {
        throw RPCFailure(kind: .notFound, diagnostic: "Unknown note: \(id)")
      }
      return [fieldEdit(prefix + "layout.bin", [.string("notes"), .object([("id", .string(id))])], old: before, new: nil)]
    }
  }

  func addGroup(_ keys: Set<CardKey>, in scope: [String], name: String = String(localized: "グループ")) async throws -> String {
    let id = try await reserveReference(.group)
    try await operateLayoutEntity(scope, "groups", id, old: nil, new: .object([
      ("id", .string(id)), ("scope", .string("")), ("name", .string(name)), ("color", .string("blue")),
      ("cards", .array(keys.compactMap { path($0).last }.sorted().map { .string($0) })),
    ]))
    return id
  }

  /// Removes the group frame only; its Cards stay where they are.
  func ungroup(_ id: String) {
    queueFields { [self] in
      guard let scope = scopeHolding("groups", id), let prefix = projectPrefix(scope),
            let before = groups(in: scope).first(where: { $0["id"]?.string == id }) else {
        throw RPCFailure(kind: .notFound, diagnostic: "Unknown group: \(id)")
      }
      return [fieldEdit(prefix + "layout.bin", [.string("groups"), .object([("id", .string(id))])], old: before, new: nil)]
    }
  }

  /// Deletes the selected Cards and notes as one edit.
  func deleteSelection(cards: Set<CardKey>, notes: Set<String>, in scope: [String]) {
    selectionOperation(.delete, cards: cards, notes: notes, in: scope)
  }

  func setBoundaryPosition(_ scope: [String], _ side: String, _ p: CGPoint) {
    guard let prefix = projectPrefix(scope) else { return }
    queueFields { [self] in [fieldEdit(prefix + "layout.bin", [.string("boundary"), .string(side)], old: layout(of: scope)["boundary"]?[side],
                         new: .object([("x", .real((p.x * 10).rounded() / 10)), ("y", .real((p.y * 10).rounded() / 10)) ]))] }
  }

  // MARK: - Definitions

  func removeDefinition(_ id: String) {
    selectionOperation(.deletedefinitions, cards: [key([id])], in: [])
  }
}
