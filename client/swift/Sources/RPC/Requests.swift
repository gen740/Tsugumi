import FlatBuffers
import Foundation

/// Typed wrappers for the core requests. Every mutating call takes an op_id
/// chosen by the caller so it can be re-sent or checked with OperationGet.
public extension RPCClient {
  func open(viewId: UUID?) async throws -> Tsugumi_RPC_OpenResultT {
    let r = Tsugumi_RPC_ProjectOpenRequestT()
    r.viewId = viewId?.uuidString.lowercased()
    return try await call(.projectopenrequest, r)
  }

  func inspect() async throws -> Tsugumi_RPC_ProjectSnapshotT {
    try await call(.projectinspectrequest, Tsugumi_RPC_ProjectInspectRequestT())
  }

  /// A valid stem for the core allocator ([a-z][a-z0-9_]{0,63}), the same rule
  /// as the Web UI's cardStem. The allocator reserves the final id.
  static func cardStem(_ name: String) -> String {
    var stem = ""
    for byte in name.utf8 {
      let c = byte >= 65 && byte <= 90 ? byte + 32 : byte
      let letter = c >= 97 && c <= 122
      if letter || (!stem.isEmpty && ((c >= 48 && c <= 57) || c == 95)) {
        stem.append(Character(UnicodeScalar(c)))
      } else if !stem.isEmpty && !stem.hasSuffix("_") {
        stem += "_"
      }
      if stem.count == 64 { break }
    }
    return stem.isEmpty ? "card" : stem
  }

  func cardId(name: String, projectPath: String = "") async throws -> Tsugumi_RPC_CardIdResultT {
    let r = Tsugumi_RPC_CardIdRequestT()
    r.stem = Self.cardStem(name)
    r.projectPath = projectPath
    return try await call(.cardidrequest, r)
  }

  func save(baseRev: UInt64, opId: UUID, origin: String, changes: [Tsugumi_RPC_DocumentChangeT], checkPermissions: Bool = false, approvedPermissions: [String] = []) async throws -> Tsugumi_RPC_SaveResultT {
    let r = Tsugumi_RPC_ProjectSaveRequestT()
    r.baseRev = baseRev
    r.opId = opId.uuidString.lowercased()
    r.origin = origin
    r.changes = changes
    r.checkPermissions = checkPermissions
    r.approvedPermissions = approvedPermissions
    return try await call(.projectsaverequest, r)
  }





  /// Reads a whole file in chunks at the selected revision or hash.
  func readFile(path: String, atRev: UInt64?, ifHash: String? = nil) async throws -> Data {
    try await readPages { offset in
      let r = Tsugumi_RPC_ProjectFileReadRequestT()
      r.path = path
      r.atRev = atRev
      r.ifHash = ifHash
      r.offset = offset
      r.limitBytes = 1 << 20
      return try await call(.projectfilereadrequest, r)
    }
  }

  private func readPages(_ read: (UInt64) async throws -> Tsugumi_RPC_FileContentT) async throws -> Data {
    var out = Data()
    var size: UInt64?
    while true {
      try Task.checkCancellation()
      let offset = UInt64(out.count)
      let page = try await read(offset)
      let next = offset + UInt64(page.bytes.count)
      guard let total = page.sizeBytes, size == nil || size == total, page.offset == offset,
            page.nextOffset == next, next <= total, page.eof == (next == total),
            next == total || next > offset else {
        throw RPCError.protocolViolation("invalid file page")
      }
      if size == nil {
        size = total
        // Bound the initial allocation even for a very large remote member.
        if next < total { out.reserveCapacity(Int(min(total, 64 << 20))) }
      }
      out.append(contentsOf: page.bytes)
      if next == total { return out }
    }
  }

  func experimentPlan(rev: UInt64, trigger: String) async throws -> Tsugumi_RPC_RunPlanResultT {
    let r = Tsugumi_RPC_RunPlanRequestT()
    r.atRev = rev
    r.card = cardPath([trigger])
    r.previewReuse = true
    return try await call(.runplanrequest, r)
  }

  func run(baseRev: UInt64, opId: UUID, card: [String], propagate: Bool, reuseRecorded: Bool? = nil) async throws -> Tsugumi_RPC_RunAcceptedT {
    let r = Tsugumi_RPC_RunRequestT()
    r.baseRev = baseRev
    r.opId = opId.uuidString.lowercased()
    r.origin = "ui"
    r.card = cardPath(card)
    r.reuseRecorded = reuseRecorded
    r.propagate = propagate
    return try await call(.runrequest, r)
  }

  func cancel(runId: String) async throws -> Tsugumi_RPC_RunStatusT {
    let r = Tsugumi_RPC_RunCancelRequestT()
    r.runId = runId
    return try await call(.runcancelrequest, r)
  }

  func runStatus(runId: String? = nil) async throws -> Tsugumi_RPC_RunStatusT {
    let r = Tsugumi_RPC_RunStatusRequestT()
    r.runId = runId
    return try await call(.runstatusrequest, r)
  }

  func history(card: [String]? = nil, artifactsOnly: Bool = false, cursor: String? = nil, limit: UInt32 = 50) async throws -> Tsugumi_RPC_RunPageT {
    let r = Tsugumi_RPC_RunHistoryRequestT()
    r.card = card.map { cardPath($0) }
    r.artifactsOnly = artifactsOnly
    r.cursor = cursor
    r.limit = limit
    return try await call(.runhistoryrequest, r)
  }

  func invocations(runId: String, card: [String], cursor: String? = nil) async throws -> Tsugumi_RPC_InvocationPageT {
    let r = Tsugumi_RPC_RunInvocationsRequestT()
    r.runId = runId
    r.card = cardPath(card)
    r.cursor = cursor
    r.limit = 500
    return try await call(.runinvocationsrequest, r)
  }

  func record(runId: String, card: [String], invocation: UInt64? = nil, followLatest: Bool = false) async throws -> Tsugumi_RPC_RecordResultT {
    let r = Tsugumi_RPC_RunRecordRequestT()
    r.runId = runId
    r.card = cardPath(card)
    r.invocation = invocation
    r.followLatest = followLatest
    return try await call(.runrecordrequest, r)
  }

  func logRange(runId: String, card: [String]?, invocation: UInt64?, stream: Tsugumi_Data_LogStream,
                offset: UInt64 = 0, tail: Bool = false, limit: UInt32 = 65536,
                before: UInt64? = nil,
                terminal: Bool = false, terminalSince: UInt64? = nil, live: Bool = false) async throws -> Tsugumi_RPC_LogSliceT {
    let r = Tsugumi_RPC_LogRangeRequestT()
    r.runId = runId
    r.card = card.map { cardPath($0) }
    r.invocation = invocation
    r.stream = stream
    r.offset = tail || before != nil ? nil : offset
    r.before = before
    r.terminal = terminal
    r.terminalSince = terminalSince
    r.live = live
    r.tail = tail
    r.limitBytes = limit
    return try await call(.lograngerequest, r)
  }

  func artifacts(runId: String, card: [String]? = nil) async throws -> [Tsugumi_RPC_ArtifactInfoT] {
    var out: [Tsugumi_RPC_ArtifactInfoT] = []
    var cursor: String?
    repeat {
      let r = Tsugumi_RPC_ArtifactListRequestT()
      r.runId = runId
      r.card = card.map { cardPath($0) }
      r.cursor = cursor
      r.limit = 500
      let page: Tsugumi_RPC_ArtifactPageT = try await call(.artifactlistrequest, r)
      out += page.artifacts.compactMap { $0 }
      cursor = page.nextCursor
    } while cursor != nil
    return out
  }

  /// Looks artifacts up by uuid, whichever run made them; unknown ids are left out.
  func artifacts(ids: [String]) async throws -> [Tsugumi_RPC_ArtifactInfoT] {
    guard !ids.isEmpty else { return [] }
    var out: [Tsugumi_RPC_ArtifactInfoT] = []
    for start in stride(from: 0, to: ids.count, by: 500) {
      let r = Tsugumi_RPC_ArtifactListRequestT()
      r.artifactIds = Array(ids[start..<min(start + 500, ids.count)])
      let page: Tsugumi_RPC_ArtifactPageT = try await call(.artifactlistrequest, r)
      out += page.artifacts.compactMap { $0 }
    }
    return out
  }

  func readArtifact(id: String, member: String?, openAnyway: Bool = false) async throws -> Data {
    var hash: String?
    return try await readPages { offset in
      let r = Tsugumi_RPC_ArtifactReadRequestT()
      r.artifactId = id
      r.openAnyway = openAnyway
      r.member = member
      r.offset = offset
      let c: Tsugumi_RPC_FileContentT = try await call(.artifactreadrequest, r)
      if let hash, hash != c.hash {
        throw RPCFailure(kind: .integrityError, diagnostic: String(localized: "読み込み中に成果物が変更されました。"))
      }
      hash = c.hash
      return c
    }
  }

  /// One page of the view file pinned to the open session.
  func readCardView(session: UUID, offset: UInt64) async throws -> Tsugumi_RPC_FileContentT {
    let r = Tsugumi_RPC_CardViewReadRequestT()
    r.session = session.uuidString.lowercased()
    r.offset = offset
    r.limitBytes = 1 << 20
    return try await call(.cardviewreadrequest, r)
  }

  func sendView(session: UUID, to: String, bytes: Data) async throws {
    let r = Tsugumi_RPC_ViewSendRequestT()
    r.session = session.uuidString.lowercased()
    r.to = to
    r.bytes = Array(bytes)
    let _: Tsugumi_RPC_AckT = try await call(.viewsendrequest, r)
  }

  /// The picture of a view whose run ended, for the run's record.
  func sendViewPicture(subscription: String, session: UUID, png: Data) async throws {
    let r = Tsugumi_RPC_ViewPictureRequestT()
    r.subscriptionId = subscription
    r.session = session.uuidString.lowercased()
    r.png = Array(png)
    let _: Tsugumi_RPC_AckT = try await call(.viewpicturerequest, r)
  }

  /// The checkpoints a run reached, in the order reached.
  func checkpoints(runId: String) async throws -> [Tsugumi_RPC_CheckpointReachedT] {
    let r = Tsugumi_RPC_RunCheckpointsRequestT()
    r.runId = runId
    let reply: Tsugumi_RPC_RunCheckpointsT = try await call(.runcheckpointsrequest, r)
    return reply.checkpoints.compactMap { $0 }
  }

  /// The pictures a run kept of its views.
  func runViewPictures(runId: String) async throws -> [Tsugumi_RPC_RunViewPictureT] {
    let r = Tsugumi_RPC_RunViewPicturesRequestT()
    r.runId = runId
    let reply: Tsugumi_RPC_RunViewPicturesT = try await call(.runviewpicturesrequest, r)
    return reply.pictures.compactMap { $0 }
  }

  func readRunViewPicture(runId: String, session: String) async throws -> Data {
    let r = Tsugumi_RPC_RunViewPictureReadRequestT()
    r.runId = runId
    r.session = session
    let content: Tsugumi_RPC_RunViewPictureContentT = try await call(.runviewpicturereadrequest, r)
    return Data(content.png)
  }

  func returnViewCredit(subscription: String, session: UUID, bytes: UInt32, creditId: UInt64) async throws {
    let r = Tsugumi_RPC_ViewCreditRequestT()
    r.subscriptionId = subscription
    r.session = session.uuidString.lowercased()
    r.bytes = bytes
    r.creditId = creditId
    let _: Tsugumi_RPC_AckT = try await call(.viewcreditrequest, r)
  }

  func saveView(viewId: UUID, baseRev: UInt64, view: [UInt8]) async throws -> Tsugumi_RPC_ViewSaveResultT {
    let r = Tsugumi_RPC_ViewSaveRequestT()
    r.viewId = viewId.uuidString.lowercased()
    r.baseViewRev = baseRev
    r.view = view
    return try await call(.viewsaverequest, r)
  }

  func cardDependencies(card: [String], atRev: UInt64? = nil) async throws -> Tsugumi_RPC_CardDependenciesResultT {
    let r = Tsugumi_RPC_CardDependenciesRequestT()
    r.card = cardPath(card)
    r.atRev = atRev
    return try await call(.carddependenciesrequest, r)
  }

  func evaluateNix(card: [String], expression: String, build: Bool = false, atRev: UInt64? = nil) async throws -> Tsugumi_RPC_EvaluateNixResultT {
    let r = Tsugumi_RPC_EvaluateNixRequestT()
    r.card = cardPath(card)
    r.expression = expression
    r.build = build
    r.atRev = atRev
    return try await call(.evaluatenixrequest, r)
  }

  /// Each Card's latest invocation of a run.
  func latestInvocations(runId: String) async throws -> Tsugumi_RPC_InvocationPageT {
    let r = Tsugumi_RPC_RunLatestInvocationsRequestT()
    r.runId = runId
    return try await call(.runlatestinvocationsrequest, r)
  }

  /// Deletes the project's build caches; documents and history are kept.
  func clearCache(opId: UUID) async throws -> Tsugumi_RPC_ProjectCacheClearResultT {
    let r = Tsugumi_RPC_ProjectCacheClearRequestT()
    r.opId = opId.uuidString.lowercased()
    return try await call(.projectcacheclearrequest, r)
  }

  func cacheUsage() async throws -> Tsugumi_RPC_ProjectCacheUsageResultT {
    return try await call(.projectcacheusagerequest, Tsugumi_RPC_ProjectCacheUsageRequestT())
  }

  /// Deletes finished runs (all, or those that ended before the date) with
  /// their files, in the VM and in the project's copy.
  func deleteHistory(opId: UUID, endedBefore: Date?) async throws -> Tsugumi_RPC_RunHistoryDeleteResultT {
    let r = Tsugumi_RPC_RunHistoryDeleteRequestT()
    r.opId = opId.uuidString.lowercased()
    r.endedBefore = endedBefore.map { Int64($0.timeIntervalSince1970 * 1000) }
    return try await call(.runhistorydeleterequest, r)
  }

  // MARK: Versions (git)

  /// The project's versions, newest first, with branches, tags, runs and changed Cards.


  /// A version's own Cards and wires, for a minimap.
  func versionCanvas(commit: String) async throws -> Tsugumi_RPC_VersionCanvasT {
    let r = Tsugumi_RPC_VersionCanvasRequestT()
    r.commit = commit
    return try await call(.versioncanvasrequest, r)
  }

  /// Names the current version (a commit of what is saved and an annotated tag).
  func versionMark(opId: UUID, origin: String, name: String, message: String) async throws -> Tsugumi_RPC_VersionResultT {
    let r = Tsugumi_RPC_VersionMarkRequestT()
    r.opId = opId.uuidString.lowercased()
    r.origin = origin
    r.name = name
    r.message = message
    return try await call(.versionmarkrequest, r)
  }

  /// Starts from a version: the project's files become those of `commit`.
  func versionCheckout(baseRev: UInt64, opId: UUID, origin: String, commit: String) async throws -> Tsugumi_RPC_SaveResultT {
    let r = Tsugumi_RPC_VersionCheckoutRequestT()
    r.baseRev = baseRev
    r.opId = opId.uuidString.lowercased()
    r.origin = origin
    r.commit = commit
    return try await call(.versioncheckoutrequest, r)
  }

  /// The types of an _outputs.fbs text as the core compiles them (bfbs); with
  /// a port and a type, also the text with that port changed. Saves nothing.
  func outputTypes(text: String, port: String? = nil, typeName: String? = nil) async throws -> Tsugumi_RPC_OutputTypesResultT {
    let r = Tsugumi_RPC_OutputTypesRequestT()
    r.text = text
    r.port = port
    r.typeName = typeName
    return try await call(.outputtypesrequest, r)
  }
}

/// DocumentChange builders.
public enum Change {
  public static func setLayout(_ bytes: [UInt8]) -> Tsugumi_RPC_DocumentChangeT {
    let v = Tsugumi_RPC_SetLayoutT()
    v.layout = bytes
    return wrap(v, .setlayout)
  }

  public static func putDefinition(id: String, card: Tsugumi_Document_CardT, readme: String? = nil, comments: Tsugumi_Document_CommentsT? = nil, keepNotes: Bool = false) -> Tsugumi_RPC_DocumentChangeT {
    let v = Tsugumi_RPC_PutDefinitionT()
    v.id = id
    v.card = card
    v.readme = readme
    v.comments = comments
    v.keepReadme = keepNotes
    v.keepComments = keepNotes
    return wrap(v, .putdefinition)
  }

  private static func wrap(_ v: NativeObject, _ t: Tsugumi_RPC_DocumentChangeValue) -> Tsugumi_RPC_DocumentChangeT {
    let c = Tsugumi_RPC_DocumentChangeT()
    c.value = Tsugumi_RPC_DocumentChangeValueUnion(v, type: t)
    return c
  }
}
