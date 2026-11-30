import TsugumiAgentClient
import AppKit
import FlatBuffers
import Foundation
import TsugumiRPC

/// What a Card is, for choosing what the canvas and the editor offer.
/// `invalid`: its _card.json has no type or one this build does not know.
enum CardKind: String {
  case trigger, merge, collect, draft, subgraph, code, invalid

  /// The _card.json "type" names.
  static let types: [CardKind] = [.trigger, .merge, .collect, .draft, .subgraph, .code]

  /// A kind by its _card.json "type" name (also VersionCanvasCard.kind, empty
  /// for a definition the daemon cannot read). Anything else is `invalid`: the
  /// Card shows as a definition error, with no ports and no run.
  static func named(_ name: String?) -> CardKind {
    types.first { $0.rawValue == name } ?? .invalid
  }

  func displaySymbol(_ custom: String?) -> String {
    guard self != .invalid, let custom, !custom.isEmpty, custom != "none" else { return symbol }
    return custom
  }

  var label: String {
    switch self {
    case .trigger: return String(localized: "開始")
    case .merge: return String(localized: "合流")
    case .collect: return String(localized: "収集")
    case .draft: return "Draft"
    case .subgraph: return "Card in Card"
    case .code: return String(localized: "処理")
    case .invalid: return String(localized: "定義エラー")
    }
  }

  var symbol: String {
    switch self {
    case .trigger: return "play.circle"
    case .merge: return "arrow.triangle.merge"
    case .collect: return "line.3.horizontal.decrease"
    case .draft: return "pencil.and.outline"
    case .subgraph: return "link"
    case .code: return "chevron.left.forwardslash.chevron.right"
    case .invalid: return "xmark.octagon"
    }
  }
}

/// A Card’s kind comes from its _card.json type.
func definitionKind(_ def: JSONValue?) -> CardKind {
  CardKind.named(def?["type"]?.string)
}

func definitionIcon(_ def: JSONValue?) -> String {
  definitionKind(def).displaySymbol(def?["symbol"]?.string)
}

/// What a new Card starts from: a built-in Card or a scaffold. Every Card
/// gets a definition folder of its own (definitions/<id>/).
enum DefinitionTemplate: String, CaseIterable, Identifiable {
  case draft, trigger
  case merge, collect

  var id: String { rawValue }
  var kind: Tsugumi_Host_BuiltinCard {
    switch self {
    case .draft: .draft
    case .trigger: .trigger
    case .merge: .merge
    case .collect: .collect
    }
  }
  var label: String {
    switch self {
    case .draft: String(localized: "Draft")
    case .trigger: String(localized: "トリガー")
    case .merge: String(localized: "合流")
    case .collect: String(localized: "収集")
    }
  }
  var symbol: String {
    (CardKind(rawValue: rawValue) ?? .draft).symbol
  }
  /// The human name used when creating a Card; the core generates its identifier.
  var baseName: String {
    switch self {
    case .trigger: "start"
    default: rawValue
    }
  }
}

struct NoteColor {
  static let all: [(id: String, label: String)] = [
    ("yellow", String(localized: "黄")), ("blue", String(localized: "青")), ("green", String(localized: "緑")),
    ("pink", String(localized: "桃")), ("gray", String(localized: "灰")),
  ]
}

extension ProjectSession {
  // MARK: - Reading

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

  var isEditable: Bool { connected && !runActive }

  /// Source bytes as the draft sees them.
  func sourceText(_ p: String) async throws -> String {
    guard let rpc else { throw RPCError.disconnected }
    return String(decoding: try await rpc.readFile(path: p, atRev: rev), as: UTF8.self)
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

  // MARK: - Saving edits

  var hasUnsavedEdits: Bool {
    dirty || draftFinishTask != nil || inlineDraft.map { $0.content != $0.initialContent } == true
  }

  var dirty: Bool { submittedOperations > 0 }
  var syncState: SyncState {
    if !connected { return .offline }
    if let e = saveError { return .failed(e) }
    return dirty ? .saving : .saved
  }

  /// Applies an edit and saves it at once. One call is one step of undo. The
  /// change is computed when its turn comes, from the document the earlier
  /// actions left: a quick second edit of the same value is not a conflict.
  func edit(_ change: @escaping (ProjectSession) -> Void) {
    let task = submitOperation(.projectedits, body: { self.mutation(change) })
    Task { @MainActor in
      do { _ = try await task.value }
      catch { notice = .error(error.localizedDescription) }
    }
  }

  func jsonEdit(_ file: String, old: JSONValue?, new: JSONValue?) -> Tsugumi_Host_ProjectEditT {
    let value = Tsugumi_Host_ProjectJSONEditT()
    value.filePath = file
    value.oldValue = Tsugumi_Host_ProjectValueT(); value.oldValue.present = old != nil; value.oldValue.json = old?.serialized()
    value.newValue = Tsugumi_Host_ProjectValueT(); value.newValue.present = new != nil; value.newValue.json = new?.serialized()
    let edit = Tsugumi_Host_ProjectEditT()
    edit.value = Tsugumi_Host_ProjectEditValueUnion(value, type: .projectjsonedit)
    return edit
  }

  private func editJSON(_ file: String, old: JSONValue?, new: JSONValue?) {
    guard old != new else { return }
    let edit = jsonEdit(file, old: old, new: new)
    if commandEdits != nil { commandEdits!.append(edit) }
    else { queueFields { [edit] } }
  }

  /// Edits of a Card's notes: its README.md (as a JSON string) and _comments.json.
  func notesEdits(_ dir: String, old: JSONValue?, new: JSONValue?) -> [Tsugumi_Host_ProjectEditT] {
    let was = Documents.splitCardNotes(old), now = Documents.splitCardNotes(new)
    var edits: [Tsugumi_Host_ProjectEditT] = []
    if was.readme != now.readme {
      edits.append(jsonEdit(dir + "README.md", old: was.readme.map { .string($0) }, new: now.readme.map { .string($0) }))
    }
    if was.comments != now.comments { edits.append(jsonEdit(dir + "_comments.json", old: was.comments, new: now.comments)) }
    return edits
  }

  private func editNotes(_ dir: String, old: JSONValue?, new: JSONValue?) {
    let edits = notesEdits(dir, old: old, new: new)
    guard !edits.isEmpty else { return }
    if commandEdits != nil { commandEdits!.append(contentsOf: edits) }
    else { queueFields { edits } }
  }

  func appendEdits(_ edits: [Tsugumi_Host_ProjectEditT]) {
    precondition(commandEdits != nil)
    commandEdits!.append(contentsOf: edits)
  }

  private func mutation(_ change: (ProjectSession) -> Void) -> Tsugumi_Host_ProjectEditsT {
    precondition(commandEdits == nil)
    commandEdits = []
    defer { commandEdits = nil }
    change(self)
    let body = Tsugumi_Host_ProjectEditsT()
    body.edits = commandEdits!.map(Optional.some)
    return body
  }

  func applyMutation(_ change: (ProjectSession) -> Void) async throws -> UInt64 {
    let body = mutation(change)
    return try await operate(.projectedits, body: body).rev ?? rev
  }

  func setProjectField(_ name: String, _ value: JSONValue?, scope: String = "") {
    guard let before = scope.isEmpty ? project : external(scope)?.project else { return }
    var after = before
    after[name] = value
    editJSON(scope + "tsugumi.json", old: before, new: after)
  }

  func replaceDocuments(_ revision: UInt64, _ documents: [(String, JSONValue?)]) async throws -> UInt64 {
    let body = Tsugumi_Host_ProjectReplaceDocumentsT()
    body.expectedRev = revision
    body.documents = documents.map { path, value in
      let document = Tsugumi_Host_ProjectDocumentT()
      document.path = path; document.present = value != nil; document.json = value?.serialized()
      return document
    }
    return try await operate(.projectreplacedocuments, body: body).rev ?? rev
  }

  func undo() async { await revert(undo: true) }
  func redo() async { await revert(undo: false) }

  private func revert(undo: Bool) async {
    let task = submitOperation(.projectedits, body: {
      (undo ? self.undoStack : self.redoStack).last?.operation ?? Tsugumi_Host_ProjectEditsT()
    }, record: false, applied: { result in
      let inverse = try self.operationInverse(result)
      if undo { self.undoStack.removeLast() } else { self.redoStack.removeLast() }
      if !inverse.edits.isEmpty {
        let entry = UndoEntry(operation: inverse)
        if undo { self.redoStack.append(entry) } else { self.undoStack.append(entry) }
      }
    })
    do { _ = try await task.value }
    catch {
      saveError = error.localizedDescription
      notice = .error(error.localizedDescription)
    }
  }

  func discardDraft() { inlineDraft = nil }

  /// One human action completes when its reply has entered the ordered document.
  @discardableResult
  func operate(_ type: Tsugumi_Host_ProjectOperationBody, body: NativeObject, record: Bool = true) async throws -> Tsugumi_RPC_SaveResultT {
    try await submitOperation(type, body: { body }, record: record).value
  }

  /// Synchronous setters enter the same queue before returning to the canvas.
  private func submitOperation(_ type: Tsugumi_Host_ProjectOperationBody, body: @escaping () throws -> NativeObject, record: Bool = true, applied: ((Tsugumi_RPC_SaveResultT) throws -> Void)? = nil) -> Task<Tsugumi_RPC_SaveResultT, Error> {
    let previous = operationTask
    submittedOperations += 1
    let task = Task { @MainActor in
      defer { submittedOperations -= 1 }
      _ = try? await previous?.value
      guard connected, let projectId else { throw RPCError.disconnected }
      let connection = client
      let request = Tsugumi_Host_ProjectOperateRequestT()
      request.projectId = projectId
      request.opId = UUID().uuidString.lowercased()
      let payload = try body()
      if let edits = payload as? Tsugumi_Host_ProjectEditsT, edits.edits.isEmpty {
        let result = Tsugumi_RPC_SaveResultT(); result.rev = rev
        return result
      }
      request.body = Tsugumi_Host_ProjectOperationBodyUnion(payload, type: type)
      let result = try await operateProject(request)
      guard connected, self.client === connection else { throw RPCError.disconnected }
      if let delta = result.delta { applyDelta(delta) }
      try await documentRevisions.applied(result.rev ?? rev)
      let inverse = record ? try operationInverse(result) : Tsugumi_Host_ProjectEditsT()
      if record && !inverse.edits.isEmpty {
        let entry = UndoEntry(operation: inverse)
        undoStack.append(entry)
        if undoStack.count > 500 { undoStack.removeFirst() }
        redoStack = []
      }
      try applied?(result)
      saveError = nil
      return result
    }
    operationTask = task
    // A later action may already own operationTask when this one finishes.
    // Keeping the completed tail is harmless and preserves submission order.
    return task
  }

  private func operationInverse(_ result: Tsugumi_RPC_SaveResultT) throws -> Tsugumi_Host_ProjectEditsT {
    guard !result.operationData.isEmpty else { throw RPCError.protocolViolation("Missing operation changes") }
    var buffer = ByteBuffer(bytes: result.operationData)
    let root: Tsugumi_Host_ProjectEdits = try getCheckedRoot(byteBuffer: &buffer)
    return root.unpack()
  }

  func fieldEdit(_ file: String, _ selector: [JSONValue], old: JSONValue?, new: JSONValue?) -> Tsugumi_Host_ProjectEditT {
    let field = Tsugumi_Host_ProjectFieldEditT()
    field.filePath = file
    field.selector = selector.map { step in
      let value = Tsugumi_Host_ProjectSelectorT()
      if let name = step.string { value.field = name }
      else { value.match = Tsugumi_Host_StructuredValueT.fromDocument(step) }
      return value
    }
    field.oldValue = Tsugumi_Host_ProjectValueT()
    field.oldValue.present = old != nil; field.oldValue.json = old?.serialized()
    field.newValue = Tsugumi_Host_ProjectValueT()
    field.newValue.present = new != nil; field.newValue.json = new?.serialized()
    let edit = Tsugumi_Host_ProjectEditT()
    edit.value = Tsugumi_Host_ProjectEditValueUnion(field, type: .projectfieldedit)
    return edit
  }

  func operateFields(_ edits: [Tsugumi_Host_ProjectEditT]) async throws {
    if edits.isEmpty { return }
    let body = Tsugumi_Host_ProjectEditsT()
    body.edits = edits.map(Optional.some)
    try await operate(.projectedits, body: body)
  }

  func enqueueOperation(_ type: Tsugumi_Host_ProjectOperationBody, body: NativeObject) -> Task<Void, Never> {
    let task = submitOperation(type, body: { body })
    return Task { @MainActor in
      do { _ = try await task.value }
      catch { notice = .error(error.localizedDescription) }
    }
  }

  func queueFields(_ edits: @escaping () throws -> [Tsugumi_Host_ProjectEditT]) {
    let task = submitOperation(.projectedits, body: {
      let body = Tsugumi_Host_ProjectEditsT()
      body.edits = try edits().map(Optional.some)
      return body
    })
    Task { @MainActor in
      do { _ = try await task.value }
      catch { notice = .error(error.localizedDescription) }
    }
  }

  /// Wait for submitted actions. Rejected editor text remains with its editor.
  func save() async { _ = try? await operationTask?.value }

  func answerReloadApproval(_ allow: Bool, selected: Set<String>) async {
    let request = reloadApproval
    reloadApproval = nil
    if allow, let request { await reloadExternal(approved: request.permissions.filter { selected.contains($0) }, baseRev: request.baseRev) }
  }

  func reloadExternal(approved: [String] = [], baseRev: UInt64? = nil) async {
    guard client != nil, !reloadingExternal else { return }
    let base = baseRev ?? rev
    reloadingExternal = true
    defer { reloadingExternal = false }
    do {
      let body = Tsugumi_Host_ProjectReloadT()
      body.expectedRev = base; body.approvedPermissions = approved
      try await operate(.projectreload, body: body, record: false)
      saveError = nil
    } catch let failure as RPCFailure where failure.kind == .approvalRequired && !failure.permissions.isEmpty {
      reloadApproval = ReloadApproval(baseRev: base, permissions: Array(Set(approved + failure.permissions)).sorted())
      saveError = nil
    } catch {
      saveError = error.localizedDescription
      notice = .error(error.localizedDescription)
    }
  }

  /// Mutates a scope's canvas in the draft (inside a Card in Card: its external's).
  func updateGraph(_ scope: [String], _ fn: (inout JSONValue) -> Void) {
    guard let prefix = projectPrefix(scope), let before = prefix.isEmpty ? project : externals[prefix]?.project else { return }
    var after = before, canvas = before["canvas"] ?? .object([])
    fn(&canvas); after["canvas"] = canvas
    editJSON(prefix + "tsugumi.json", old: before, new: after)
  }

  func updateLayout(of scope: [String], _ fn: (inout JSONValue) -> Void) {
    guard let prefix = projectPrefix(scope) else { return }
    let before = layout(of: scope); var after = before
    fn(&after); editJSON(prefix + "layout.bin", old: before, new: after)
  }

  /// Sets a Card's definition files in the draft (nil removes them).
  func setCardDefinition(_ k: CardKey, _ d: DefinitionDraft?) {
    guard let dir = definitionDir(k), let d else { return }
    let before = cardDefinitionDraft(k)
    editJSON(dir + "_card.json", old: before?.card, new: d.card)
    editNotes(dir, old: before?.meta, new: d.meta)
  }

  func setPosition(_ k: CardKey, _ pt: CGPoint) {
    let lk = layoutKey(k)
    updateLayout(of: Array(path(k).dropLast())) { l in
      var cards = l["cards"] ?? .object([])
      var entry = cards[lk] ?? .object([])
      entry["x"] = .real((pt.x * 10).rounded() / 10)
      entry["y"] = .real((pt.y * 10).rounded() / 10)
      cards[lk] = entry
      l["cards"] = cards
    }
  }

  // MARK: - A Draft written on the canvas

  /// Starts writing a Draft's content on its Card.
  func startDraftEdit(_ k: CardKey, revision existing: RevisionEdit? = nil) async {
    if existing == nil, let current = inlineDraft {
      guard current.card != k else { return }
      _ = await finishDraftEdit()
      guard inlineDraft == nil else { return }
    }
    let content = cardMeta(k)?["content"]?.string ?? ""
    let revision = existing ?? RevisionEdit()
    revision.reload(rev)
    inlineDraft = InlineDraft(card: k, content: content, initialContent: content,
                              initialReadme: Documents.splitCardNotes(cardMeta(k)).readme, revision: revision)
  }

  /// Keeps what was written. A name the Card cannot take stays as it was, with
  /// a notice. The Card's permanent key when its name changed.
  func finishDraftEdit(overwrite: Bool = false) async -> CardKey? {
    if let task = draftFinishTask { return await task.value }
    guard inlineDraft != nil else { return nil }
    let task = Task { @MainActor in
      var renamed: CardKey?
      repeat {
        let result = await self.finishDraftEditOnce(overwrite: overwrite)
        renamed = result ?? renamed
        guard let current = self.inlineDraft else { break }
        if current.revision.conflictRev != nil || current.revision.error != nil { break }
      } while true
      self.draftFinishTask = nil
      return renamed
    }
    draftFinishTask = task
    return await task.value
  }

  private func finishDraftEditOnce(overwrite: Bool) async -> CardKey? {
    // Local canvas edits may still be saving when typing starts. Their deltas
    // advance this editor's base; another client's deltas never do.
    await save()
    guard let e = inlineDraft else { return nil }
    guard instance(e.card) != nil, e.content != e.initialContent else { inlineDraft = nil; return nil }
    guard let dir = definitionDir(e.card) else { return nil }
    // The README.md as it was when writing began (or as the conflict found it).
    let before = e.revision.jsonBase(dir + "README.md", initial: e.initialReadme.map { .string($0) }, overwrite: overwrite)?.string
    guard let before, let readme = Documents.parseReadme(before) else { return nil }
    let after = Documents.printReadme(title: readme.title, description: readme.description, body: e.content)
    let ok = await e.revision.apply(self) { s in
      s.appendEdits([s.jsonEdit(dir + "README.md", old: .string(before), new: .string(after))])
    }
    if ok, inlineDraft?.revision === e.revision {
      if inlineDraft?.content == e.content { inlineDraft = nil }
      else { inlineDraft?.initialContent = e.content; inlineDraft?.initialReadme = after }
    }
    return nil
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

  func reserveReference(_ kind: String, scope: String = "") async throws -> String {
    let project = projectId
    var occupied: [String] = []
    if kind == "comment" { occupied = comments(scope).map(\.id) }
    else {
      var queue: [[String]] = [[]]
      while !queue.isEmpty {
        let at = queue.removeFirst()
        occupied += (layout(of: at)[kind == "note" ? "notes" : "groups"]?.array ?? []).compactMap { $0["id"]?.string }
        queue += childScopes(of: at)
      }
    }
    if let referenceIdProvider { return try await referenceIdProvider(kind, scope, occupied) }
    guard let project else { throw RPCError.disconnected }
    let reply = try await CoreHostClient.shared.call("IdentifierReserveRequest", ["project_id": project, "kind": kind, "scope": scope, "occupied": occupied])
    guard projectId == project, connected, let id = reply["id"] as? String else { throw RPCError.disconnected }
    return id
  }

  func notes(in scope: [String]) -> [JSONValue] {
    (layout(of: scope)["notes"]?.array ?? []).filter { ($0["scope"]?.string ?? "") == "" }
  }

  func addNote(in scope: [String], at p: CGPoint) async throws -> String {
    let id = try await reserveReference("note")
    try await operateLayoutEntity(scope, "notes", id, old: nil, new: .object([
      ("id", .string(id)), ("scope", .string("")), ("text", .string(String(localized: "メモ"))), ("color", .string("yellow")),
      ("x", .real(p.x)), ("y", .real(p.y)), ("width", .real(240)), ("height", .real(120)),
    ]))
    return id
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

  func noteRect(_ n: JSONValue) -> CGRect {
    CGRect(x: n["x"]?.double ?? 0, y: n["y"]?.double ?? 0, width: n["width"]?.double ?? 240, height: n["height"]?.double ?? 120)
  }

  func groups(in scope: [String]) -> [JSONValue] {
    (layout(of: scope)["groups"]?.array ?? []).filter { ($0["scope"]?.string ?? "") == "" }
  }

  func addGroup(_ keys: Set<CardKey>, in scope: [String], name: String = String(localized: "グループ")) async throws -> String {
    let id = try await reserveReference("group")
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

  /// Deletes the selected Cards and notes as one edit.
  func deleteSelection(cards: Set<CardKey>, notes: Set<String>, in scope: [String]) {
    selectionOperation(.delete, cards: cards, notes: notes, in: scope)
  }

  /// Where a scope's boundary ports are drawn (inside a Card in Card).
  func boundaryPosition(_ scope: [String], _ side: String) -> CGPoint? {
    guard let v = layout(of: scope)["boundary"]?[side], let x = v["x"]?.double, let y = v["y"]?.double else { return nil }
    return CGPoint(x: x, y: y)
  }

  func setBoundaryPosition(_ scope: [String], _ side: String, _ p: CGPoint) {
    guard let prefix = projectPrefix(scope) else { return }
    queueFields { [self] in [fieldEdit(prefix + "layout.bin", [.string("boundary"), .string(side)], old: layout(of: scope)["boundary"]?[side],
                         new: .object([("x", .real((p.x * 10).rounded() / 10)), ("y", .real((p.y * 10).rounded() / 10)) ]))] }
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

  // MARK: - Definitions

  func removeDefinition(_ id: String) {
    selectionOperation(.deletedefinitions, cards: [key([id])], in: [])
  }

  func deleteRunCategory(_ runId: String, _ category: Tsugumi_RPC_RunRecordCategory) async throws {
    guard connected, let projectId else { throw RPCError.disconnected }
    let request = Tsugumi_Host_RunCategoryDeleteRequestT()
    request.projectId = projectId
    request.runId = runId
    request.category = category
    request.opId = UUID().uuidString.lowercased()
    let _: Tsugumi_RPC_RunCategoryDeleteResultT = try await CoreHostClient.shared.hostCall(.runcategorydeleterequest, request)
  }

  func deleteRunHistory(endedBefore: Date?) async throws -> Tsugumi_RPC_RunHistoryDeleteResultT {
    guard let rpc else { throw RPCError.disconnected }
    return try await rpc.deleteHistory(opId: UUID(), endedBefore: endedBefore)
  }
}
