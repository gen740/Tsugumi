import Foundation
import TsugumiAgentClient
import TsugumiRPC

/// Runs of a ProjectSession: starting and stopping them, and the state each
/// Card shows from run notifications (invocations, execution-list batches,
/// the timeline), with the core's clock. Also the run records and caches.
extension ProjectSession {
  var stopRequested: Bool { stopRunId != nil }
  var canStopRun: Bool { runActive && !stopRequested && runStatus?.state != .cancelling }
  /// Every Card of the run that is under way only waits (for a worker slot or its Nix store).
  var runOnlyWaits: Bool {
    let live = cardStates.values.filter { $0.state == .running || $0.state == .preparing }
    return !live.isEmpty && live.allSatisfy { ExecutionActivityText($0)?.waiting == true }
  }

  var runActive: Bool {
    guard let s = runStatus?.state else { return false }
    return [.queued, .preparing, .running, .cancelling].contains(s)
  }
  var currentRunId: String? { runStatus?.runId }

  /// The core clock now (ms since 1970), for elapsed times of a running run.
  func coreNow() -> Int64 { Int64(Date().timeIntervalSince1970 * 1000) - (coreClockOffset ?? 0) }
  private func sampleClock(_ coreMs: Int64?) {
    guard let coreMs else { return }
    let d = Int64(Date().timeIntervalSince1970 * 1000) - coreMs
    if coreClockOffset == nil || d < coreClockOffset! { coreClockOffset = d }
  }

  func subscribeLogs(_ listener: @escaping (Tsugumi_RPC_LogAvailableT?) -> Void) -> () -> Void {
    let id = UUID()
    logListeners[id] = listener
    return { [weak self] in self?.logListeners.removeValue(forKey: id) }
  }

  func refreshCacheUsage() async {
    guard let rpc else { return }
    do {
      let request = Tsugumi_Host_HostRuntimeRequestT(); request.action = .command; request.command = .cacheUsage
      let _: Tsugumi_Host_HostRuntimeT = try await CoreHostClient.shared.hostCall(.hostruntimerequest, request)
      let usage = try await rpc.cacheUsage()
      cacheUsage = usage
    } catch { /* A failed measurement never interrupts execution. */ }
  }

  /// What a Card's invocation says about the Card, from a notification or from the run's record.
  private func noteInvocation(_ inv: Tsugumi_RPC_InvocationSummaryT, includeRecordings: Bool = true) {
    let k = key(inv.card.path)
    let prev = cardStates[k]
    let n = inv.invocation ?? 0
    if prev == nil || prev!.invocation <= n {
      var next = CardRunState(state: inv.state, invocation: n, failure: inv.failure?.plainText)
      if inv.failure?.kind == .nixFailed { next.buildDiagnostic = inv.failure?.diagnosticText ?? "" }
      next.notStarted = inv.failure?.notStartedText
      next.executionState = inv.executionState
      next.reusedRun = inv.reusedRun
      if includeRecordings {
        next.recordedInputs = Set(inv.recordedInputs.compactMap { $0 })
        next.recordedOutputs = Set(inv.recordedOutputs.compactMap { $0 })
      }
      next.executionService = inv.executionService
      next.executionActivity = inv.executionActivity
      next.executionActivityDetail = inv.executionActivityDetail
      next.executionLastActivity = inv.executionLastActivity
      next.cpuMs = inv.cpuMs
      next.lastOutputAt = inv.lastOutputAt
      if (inv.state == .running || inv.state == .preparing) && inv.transferDirection != .none_ && inv.transferDone < inv.transferTotal {
        next.transfer = String(localized: "ファイル転送: \(inv.transferName ?? "") (\(inv.transferDone)/\(inv.transferTotal) bytes)")
      }
      // Each notification carries the invocation's stages so far.
      next.stages = inv.stages.compactMap { $0 }.compactMap { t in
        Stage(phase: t.phase).map { StageRecord(stage: $0, outcome: t.outcome, start: t.start, end: t.end) }
      }
      next.cached = inv.buildCached == true
      next.sent = Set(inv.outputsSent.compactMap { $0 })
      next.sentInRun = (prev?.sentInRun ?? []).union(next.sent)
      next.startedAt = inv.startedAt
      next.endedAt = inv.endedAt
      if preparingCards[k] != nil { preparingCards[k] = nil }
      cardStates[k] = next
    }
  }

  private func noteBatch(_ batch: Tsugumi_RPC_RunBatchT) {
    let card = key(batch.card.path)
    if let current = runBatches[card] {
      guard batch.activation > current.activation ||
        (batch.activation == current.activation && (!current.complete || batch.complete)) else { return }
    }
    runBatches[card] = batch
  }

  func executionBatch(_ card: CardKey) -> Tsugumi_RPC_RunBatchT? {
    guard let batch = runBatches[card], currentRunId != nil, runStatus?.executionRev == executionRev, !dirty else { return nil }
    return batch
  }

  // The state the Canvas shows is presentation: each UI derives it from run
  // notifications (execution-list batches) rather than asking hostd.
  func canvasCardState(_ card: CardKey) -> Tsugumi_Data_CardState? {
    if let batch = executionBatch(card), batch.executionList {
      if runStatus?.state == .cancelled, !batch.complete || batch.failed { return .cancelled }
      return batch.complete ? (batch.failed ? .failed : .succeeded) : .running
    }
    return cardStates[card]?.state
  }

  func executionWire(_ card: CardKey, _ port: String, output: Bool = true) -> (executionList: Bool, count: UInt32?) {
    if output, kind(card) == .subgraph, let inner = boundaryEndpoint(card, port: port, output: true) {
      return executionWire(inner.0, inner.1)
    }
    let batch = output ? executionBatch(card) : nil
    if let emitted = batch?.outputs.compactMap({ $0 }).first(where: { $0.port == port }) {
      return (emitted.executionList, emitted.executionList ? emitted.count : nil)
    }
    return (batch?.executionList == true && kind(card) != .collect, nil)
  }

  /// The Cards of the last run, for a project just opened: their notifications were sent before it was.
  func restoreCardStates(_ c: RPCClient) async {
    let prior = cardStates, valuesRevision = runValuesRevision
    guard let run = runStatus?.runId, let page = try? await c.latestInvocations(runId: run),
      runStatus?.runId == run  // a run started meanwhile has its own states
    else { return }
    for inv in page.records.compactMap({ $0 }) {
      let card = key(inv.card.path)
      // A live update for the same invocation can arrive while the snapshot is in flight.
      if let current = cardStates[card], current != prior[card], current.invocation >= (inv.invocation ?? 0) { continue }
      noteInvocation(inv, includeRecordings: valuesRevision == runValuesRevision)
    }
    for batch in page.batches.compactMap({ $0 }) { noteBatch(batch) }
    if let reached = try? await c.checkpoints(runId: run), runStatus?.runId == run {
      checkpoints = reached.map { Checkpoint(run: run, $0) }
    }
    if !runActive { await showRunPictures(run) }
  }

  func applyRunEvent(_ e: Tsugumi_RPC_RunEventT) {
    guard let v = e.value else { return }
    switch v.type {
    case .runacceptedevent:
      for bird in presences { bird.running() }
      if let s = (v.value as? Tsugumi_RPC_RunAcceptedEventT)?.status, currentRunId != s.runId {
        runStatus = s
        sampleClock(s.acceptedAt)
      }
    case .runstatuschanged:
      if let s = (v.value as? Tsugumi_RPC_RunStatusChangedT)?.status, s.runId == runStatus?.runId || runStatus == nil {
        runStatus = s
      }
    case .runcardchanged:
      if let inv = (v.value as? Tsugumi_RPC_RunCardChangedT)?.invocation {
        if inv.batchActivation != nil { batchHistoryRevision += 1 }
        if inv.executionState != .unspecified {
          remoteHistoryRevision += 1
          for listener in logListeners.values { listener(nil) }
        }
        // Recovery also publishes events for runs already in history.
        guard e.runId == currentRunId else { break }
        noteInvocation(inv)
        sampleClock(inv.endedAt ?? (inv.state == .running ? inv.stages.last??.start : nil))
        recordTimeline(key(inv.card.path), inv)
      }
    case .runbatchchanged:
      if let batch = (v.value as? Tsugumi_RPC_RunBatchChangedT)?.batch {
        batchHistoryRevision += 1
        if e.runId == currentRunId { noteBatch(batch) }
      }
    case .runcheckpointreached:
      if let point = (v.value as? Tsugumi_RPC_RunCheckpointReachedT)?.checkpoint {
        let reached = Checkpoint(run: e.runId, point)
        if reached.run == currentRunId { checkpoints.append(reached) }
        let client = rpc, rev = rev
        let notice = CheckpointNotice(
          checkpoint: reached, project: identity.url, projectName: scopeName([]), cardName: displayName(reached.card),
          read: client.map { c in { path in try await c.readFile(path: path, atRev: rev) } })
        Task { await CheckpointNotifier.shared.post(notice) }
      }
    case .runfinished:
      if let s = (v.value as? Tsugumi_RPC_RunFinishedT)?.summary.status { runStatus = s }
      lastFinished = Date()
    default:
      break
    }
  }

  private func recordTimeline(_ k: CardKey, _ inv: Tsugumi_RPC_InvocationSummaryT) {
    let n = inv.invocation ?? 0
    let stages = TimelineEntry.stages(inv.stages)
    if let i = timelinePositions[k]?[n] {
      var entry = timeline[k]![i]
      entry.state = inv.state
      entry.startedAt = inv.startedAt ?? entry.startedAt
      entry.endedAt = inv.endedAt ?? entry.endedAt
      if !stages.isEmpty { entry.stages = stages }
      timeline[k]![i] = entry
    } else {
      timelinePositions[k, default: [:]][n] = timeline[k]?.count ?? 0
      timeline[k, default: []].append(TimelineEntry(
        card: k, invocation: n, state: inv.state, startedAt: inv.startedAt, endedAt: inv.endedAt, stages: stages))
    }
  }

  /// A Card that took a name another Card had starts without that Card's result and run state.
  func forgetResult(_ k: CardKey) {
    cardStates[k] = nil
  }

  func run(card: [String], propagate: Bool, reuseRecorded: Bool? = nil) async throws {
    guard connected, let client else { throw RPCError.disconnected }
    // A later edit can succeed after an earlier one failed. Check every edit
    // that was pending at the gesture, including a Draft already being saved.
    let pending = pendingOperations
    let draft = inlineDraft?.revision
    let trigger = card.count == 1 && kind(key(card)) == .trigger
    var baseRev = rev
    if draft != nil { _ = await finishDraftEdit() }
    for edit in pending {
      guard let saved = try await edit.value.rev else { throw RPCError.protocolViolation("Missing save revision") }
      baseRev = saved
    }
    if let saved = draft?.savedRev { baseRev = max(baseRev, saved) }
    guard connected, self.client === client else { throw RPCError.disconnected }
    guard !dirty, inlineDraft == nil else {
      throw RPCFailure(kind: .validationFailed, diagnostic: String(localized: "変更を保存できないため実行できません。"))
    }
    guard rev == baseRev, !trigger || (instance(key(card)) != nil && kind(key(card)) == .trigger) else {
      throw RPCFailure(kind: .revisionConflict, diagnostic: String(localized: "保存中にプロジェクトが変更されました。内容を確認して、もう一度実行してください。"))
    }
    let op = UUID()
    do {
      let accepted = try await client.run(baseRev: baseRev, opId: op, card: card, propagate: propagate, reuseRecorded: reuseRecorded)
      // A fast or empty run may already have reported newer state.
      if currentRunId != accepted.run.runId {
        runStatus = accepted.run
      }
    } catch let failure as RPCFailure where failure.kind == .notFound && failure.args["host_path_name"] != nil {
      guard let projectId, let name = failure.args["host_path_name"] else { throw failure }
      if failure.args["host_path_refresh"] == "true" {
        reconnect()
        notice = .info(String(localized: "ホストパスを更新するために再接続しています。接続後にもう一度実行してください。"))
        return
      }
      let scope = failure.args["host_path_scope"] ?? ""
      let declarations = (scope.isEmpty ? project : external(scope)?.project)?["hostPaths"]?.array ?? []
      let description = declarations.first { $0["name"]?.string == name }?["description"]?.string
      guard let folder = await HostPathsSettings.chooseFolder(name, description: description) else { throw failure }
      _ = try await HostPathsSettings.setBinding(project: projectId, scope: scope, name: name, folder: folder)
      reconnect()
      notice = .info(String(localized: "フォルダを割り当てました。もう一度実行してください。"))
    } catch RPCError.disconnected {
      // Never re-send blindly: look the operation up after reconnecting.
      reconnect()
      throw RPCError.disconnected
    }
  }

  func cancelRun() async {
    await cancelRun { [client] id in
      guard let client else { throw RPCError.disconnected }
      return try await client.cancel(runId: id)
    }
  }

  func cancelRun(send: (String) async throws -> Tsugumi_RPC_RunStatusT) async {
    guard canStopRun, let id = currentRunId else { return }
    stopRunId = id
    stopError = nil
    do {
      let status = try await send(id)
      guard stopRunId == id, status.runId == id else { return }
      runStatus = status
    } catch {
      guard stopRunId == id else { return }
      stopRunId = nil
      let reason = error.localizedDescription
      stopError = String(localized: "停止を要求できませんでした（\(reason)）")
    }
  }

  var isEditable: Bool { connected && !runActive }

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
