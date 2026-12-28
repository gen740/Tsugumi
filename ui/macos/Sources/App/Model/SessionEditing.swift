import TsugumiAgentClient
import AppKit
import FlatBuffers
import Foundation
import TsugumiRPC

/// What a Card is, for choosing what the canvas and the editor offer.
/// `invalid`: its _card.json has no type or one this build does not know.
enum CardKind: String {
  case trigger, checkpoint, merge, collect, draft, subgraph, code, invalid

  /// The _card.json "type" names.
  static let types: [CardKind] = [.trigger, .checkpoint, .merge, .collect, .draft, .subgraph, .code]

  /// A kind by its _card.json "type" name. Anything else is `invalid`: the
  /// Card shows as a definition error, with no ports and no run.
  static func named(_ name: String?) -> CardKind {
    types.first { $0.rawValue == name } ?? .invalid
  }

  /// A version's Card type (VersionCanvasCard.kind); unspecified for a
  /// definition the daemon cannot read is `invalid`.
  static func named(_ type: Tsugumi_Document_CardType) -> CardKind {
    switch type {
    case .code: return .code
    case .draft: return .draft
    case .trigger: return .trigger
    case .merge: return .merge
    case .collect: return .collect
    case .subgraph: return .subgraph
    case .checkpoint: return .checkpoint
    default: return .invalid
    }
  }

  func displaySymbol(_ custom: String?) -> String {
    guard self != .invalid, let custom, !custom.isEmpty, custom != "none" else { return symbol }
    return custom
  }

  var label: String {
    switch self {
    case .trigger: return String(localized: "開始")
    case .checkpoint: return String(localized: "チェックポイント")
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
    case .checkpoint: return "flag"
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
  case merge, collect, checkpoint

  var id: String { rawValue }
  var kind: Tsugumi_Host_BuiltinCard {
    switch self {
    case .draft: .draft
    case .trigger: .trigger
    case .merge: .merge
    case .collect: .collect
    case .checkpoint: .checkpoint
    }
  }
  var label: String {
    switch self {
    case .draft: String(localized: "Draft")
    case .trigger: String(localized: "トリガー")
    case .merge: String(localized: "合流")
    case .collect: String(localized: "収集")
    case .checkpoint: String(localized: "チェックポイント")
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

/// Editing a ProjectSession: every edit is one hostd project operation, saved
/// at once and answered with the delta it made; the inverse of each is kept
/// for undo/redo. Also the Draft written on the canvas and reloading changes
/// made outside.
extension ProjectSession {
  // MARK: - Saving edits

  var hasUnsavedEdits: Bool {
    dirty || draftFinishTask != nil || inlineDraft.map { $0.content != $0.initialContent } == true
  }

  var dirty: Bool { !pendingOperations.isEmpty }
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

  func hostDeclarations(_ field: String, scope: String) -> [JSONValue] {
    let document = scope.isEmpty ? project : external(scope)?.project
    return document?[field]?.array ?? []
  }

  func updateHostDeclaration(_ field: String, scope: String, name: String, value: JSONValue?) async throws {
    _ = try await applyMutation { model in
      var rows = model.hostDeclarations(field, scope: scope)
      if let value {
        if let index = rows.firstIndex(where: { $0["name"]?.string == name }) {
          rows[index] = value
        } else {
          rows.append(value)
        }
      } else {
        rows.removeAll { $0["name"]?.string == name }
      }
      model.setProjectField(field, rows.isEmpty ? nil : .array(rows), scope: scope)
    }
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
    let previous = pendingOperations.last
    let task = Task { @MainActor in
      defer { pendingOperations.removeFirst() }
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
    pendingOperations.append(task)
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
      // The generated init() sets `match` to an empty StructuredValue, so a
      // field step clears it: a step carries exactly one of the two.
      let value = Tsugumi_Host_ProjectSelectorT()
      if let name = step.string { value.field = name; value.match = nil }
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
  func save() async { _ = try? await pendingOperations.last?.value }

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
    // The README.md as it was when writing began (or as the conflict found it).
    guard let dir = definitionDir(e.card),
          let before = e.revision.jsonBase(dir + "README.md", initial: e.initialReadme.map { .string($0) }, overwrite: overwrite)?.string,
          let readme = Documents.parseReadme(before) else {
      e.revision.error = String(localized: "Draft を保存できません。Card の README.md を確認してください。")
      return nil
    }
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
}
