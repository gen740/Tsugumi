import { get } from '../../shared/json'
import { SessionViews } from './sessionViews'
import { type CardRunState, executionActivityText, stageRecords, type TimelineEntry } from './cardRunState'
import { H } from '../wire/hostLayout'
import { api } from '../api'
import { hostCall } from '../wire/host'
import { D, R, RPCClient, RPCError, RPCFailure, s, segs, sOpt, uuid, rpcErrorText } from '../wire/rpc'
import { StageProgress } from './canvasKit'
import { type CardKey, key } from './documentValues'
import { buildDiagnosticText, failureText, notStartedText } from './workerSelection'
import { L } from '../i18n'
import { stageProgressOf } from './stagePipeline'
import { announceCheckpoint, type Checkpoint, checkpointOf } from './checkpoints'

const ACTIVE = [D.RunState.queued, D.RunState.preparing, D.RunState.running, D.RunState.cancelling]

// Runs of a ProjectSession: starting and stopping them, and the state each
// Card shows from run notifications (invocations, execution-list batches,
// the timeline), with the core's clock. Also the run records and caches.
export abstract class SessionRuns extends SessionViews {
  get reuseWorkflowOutputs(): boolean { return get(this.project, 'reuseWorkflowOutputs') === true }
  set reuseWorkflowOutputs(value: boolean) {
    this.edit(s => s.setProjectField('reuseWorkflowOutputs', value))
  }
  private stopRunId?: string
  stopError?: string
  get stopRequested() { return this.stopRunId !== undefined }
  get canStopRun() {
    return this.runActive && !this.stopRequested && this.runStatus?.state !== D.RunState.cancelling
  }
  /** Every Card of the run that is under way only waits (for a worker slot or its Nix store). */
  get runOnlyWaits() {
    const live = [...this.cardStates.values()].filter((s) => s.state === D.CardState.running || s.state === D.CardState.preparing)
    return live.length > 0 && live.every((s) => executionActivityText(s)?.waiting === true)
  }
  private _runStatus?: R.RunStatusT
  get runStatus() { return this._runStatus }
  set runStatus(status: R.RunStatusT | undefined) {
    const previousId = this.currentRunId
    this._runStatus = status
    if (previousId !== this.currentRunId) {
      this.runBatches = new Map()
      this.cardStates = new Map()
      this.timeline = []
      this.timelineByCard.clear()
      this.checkpoints = []
    }
    if (previousId !== this.currentRunId || !this.runActive || status?.state === D.RunState.cancelling)
      this.stopError = undefined
    if (this.stopRunId !== this.currentRunId || !this.runActive || status?.state === D.RunState.cancelling)
      this.stopRunId = undefined
  }
  cardStates = new Map<CardKey, CardRunState>()
  lastFinished = 0
  remoteHistoryRevision = 0
  recordingRevision = 0
  protected runValuesRevision = 0
  batchHistoryRevision = 0
  private runBatches = new Map<CardKey, R.RunBatchT>()
  timeline: TimelineEntry[] = []
  private readonly timelineByCard = new Map<CardKey, Map<bigint, TimelineEntry>>()
  /** The checkpoints the current run reached, in the order reached. */
  checkpoints: Checkpoint[] = []
  /** Browser clock minus core clock (ms): the smallest difference seen. */
  coreClockOffset?: number
  protected readonly logListeners = new Set<(notice?: R.LogAvailableT) => void>()

  subscribeLogs(listener: (notice?: R.LogAvailableT) => void) {
    this.logListeners.add(listener)
    return () => { this.logListeners.delete(listener) }
  }

  /** The core clock now (ms since 1970), for elapsed times of a running run. */
  coreNow(): number {
    return Date.now() - (this.coreClockOffset ?? 0)
  }

  private sampleClock(coreMs: bigint | number | null | undefined) {
    if (coreMs === null || coreMs === undefined) return
    const d = Date.now() - Number(coreMs)
    if (this.coreClockOffset === undefined || d < this.coreClockOffset) this.coreClockOffset = d
  }

  get runActive(): boolean {
    const st = this.runStatus?.state
    return st !== undefined && ACTIVE.includes(st)
  }

  get currentRunId(): string | undefined {
    return sOpt(this.runStatus?.runId)
  }

  executionBatch(card: CardKey): R.RunBatchT | undefined {
    const batch = this.runBatches.get(card)
    if (!batch || !this.currentRunId || this.runStatus?.executionRev !== this.executionRev || this.dirty) return
    return batch
  }

  // The state the Canvas shows is presentation: each UI derives it from run
  // notifications (execution-list batches) rather than asking hostd.
  canvasCardState(card: CardKey): D.CardState | undefined {
    const batch = this.executionBatch(card)
    if (batch?.executionList) {
      if (this.runStatus?.state === D.RunState.cancelled && (!batch.complete || batch.failed)) return D.CardState.cancelled
      return batch.complete ? (batch.failed ? D.CardState.failed : D.CardState.succeeded) : D.CardState.running
    }
    return this.cardStates.get(card)?.state
  }

  executionWire(card: CardKey, port: string, output = true): { executionList: boolean; count?: number } {
    const inner = output && this.kind(card) === 'subgraph' ? this.boundaryEndpoint(card, port, true) : undefined
    if (inner) return this.executionWire(...inner)
    const batch = output ? this.executionBatch(card) : undefined
    const emitted = batch?.outputs.find((item) => s(item.port) === port)
    if (emitted) return { executionList: emitted.executionList, count: emitted.executionList ? emitted.count : undefined }
    return { executionList: batch?.executionList === true && this.kind(card) !== 'collect' }
  }

  get isEditable(): boolean {
    return this.connected && !this.runActive
  }

  /** What a Card's invocation says about the Card, from a notification or from the run's record. */
  private noteInvocation(inv: R.InvocationSummaryT, includeRecordings = true, stages = stageRecords(inv.stages)) {
    const k = key(segs(inv.card))
    const prev = this.cardStates.get(k)
    const n = inv.invocation ?? 0n
    if (!prev || prev.invocation <= n) {
      const sent = new Set(inv.outputsSent.map((x) => s(x)))
      this.cardStates.set(k, {
        state: inv.state, invocation: n, phase: inv.stages.at(-1)?.phase ?? D.Phase.unspecified, failure: failureText(inv.failure),
        buildDiagnostic: buildDiagnosticText(inv.failure),
        notStarted: notStartedText(inv.failure),
        executionState: inv.executionState,
        reusedRun: sOpt(inv.reusedRun), executionService: sOpt(inv.executionService), executionActivity: inv.executionActivity,
        executionActivityDetail: sOpt(inv.executionActivityDetail), executionLastActivity: inv.executionLastActivity,
        cpuMs: inv.cpuMs !== null ? Number(inv.cpuMs) : undefined, lastOutputAt: inv.lastOutputAt !== null ? Number(inv.lastOutputAt) : undefined,
        transfer: (inv.state === D.CardState.running || inv.state === D.CardState.preparing) && inv.transferDirection !== D.TransferDirection.none && inv.transferDone < inv.transferTotal
          ? L('ファイル転送: {0} ({1}/{2} bytes)', s(inv.transferName), String(inv.transferDone), String(inv.transferTotal)) : undefined,
        // Each notification carries the invocation's stages so far.
        stages, cached: !!inv.buildCached,
        recordedInputs: new Set(includeRecordings ? inv.recordedInputs.map(s) : []),
        recordedOutputs: new Set(includeRecordings ? inv.recordedOutputs.map(s) : []),
        sent, sentInRun: new Set([...(prev?.sentInRun ?? []), ...sent]),
        startedAt: inv.startedAt !== null ? Number(inv.startedAt) : undefined, endedAt: inv.endedAt !== null ? Number(inv.endedAt) : undefined,
        readyAt: inv.readyAt !== null ? Number(inv.readyAt) : undefined,
      })
    }
    return k
  }

  private noteBatch(batch: R.RunBatchT) {
    const card = key(segs(batch.card))
    const current = this.runBatches.get(card)
    if (current && (batch.activation < current.activation ||
      (batch.activation === current.activation && current.complete && !batch.complete))) return
    this.runBatches.set(card, batch)
  }

  /** The Cards of the last run, for a project just opened: their notifications were sent before it was. */
  protected async restoreCardStates(c: RPCClient) {
    const run = sOpt(this.runStatus?.runId)
    if (!run) return
    const revision = this.runValuesRevision
    const page = await c.latestInvocations(run).catch(() => undefined)
    // A run started meanwhile has its own states.
    if (!page || sOpt(this.runStatus?.runId) !== run) return
    // A Values deletion received while the snapshot was in flight supersedes its port list.
    for (const inv of page.records) this.noteInvocation(inv, revision === this.runValuesRevision)
    for (const batch of page.batches) this.noteBatch(batch)
    let reached: R.CheckpointReachedT[] = []
    try {
      reached = await c.checkpoints(run)
    } catch {
      // A run's checkpoints are shown when they can be read.
    }
    if (sOpt(this.runStatus?.runId) !== run) return
    this.checkpoints = reached.map((point) => checkpointOf(run, point))
    this.changed()
    if (!this.runActive) await this.showRunPictures(run)
  }

  protected applyRunEvent(e: R.RunEventT) {
    switch (e.valueType) {
      case R.RunEventValue.RunAcceptedEvent: {
        this.presence.finish()
        const st = (e.value as R.RunAcceptedEventT).status
        if (st && this.currentRunId !== s(st.runId)) {
          this.runStatus = st
          this.sampleClock(st.acceptedAt)
        }
        break
      }
      case R.RunEventValue.RunStatusChanged: {
        const st = (e.value as R.RunStatusChangedT).status
        if (st && (!this.runStatus || s(st.runId) === s(this.runStatus.runId))) this.runStatus = st
        break
      }
      case R.RunEventValue.RunCardChanged: {
        const inv = (e.value as R.RunCardChangedT).invocation
        if (!inv) break
        if (inv.batchActivation != null) this.batchHistoryRevision++
        if (inv.executionState !== D.RemoteExecutionState.unspecified) {
          this.remoteHistoryRevision++
          for (const listener of this.logListeners) listener()
        }
        // Recovery also publishes events for runs already in history.
        if (s(e.runId) !== this.currentRunId) break
        const stages = stageRecords(inv.stages)
        const card = this.noteInvocation(inv, true, stages)
        const lastStart = inv.stages.length ? inv.stages[inv.stages.length - 1].start : null
        this.sampleClock(inv.endedAt ?? (inv.state === D.CardState.running ? lastStart : null))
        this.recordTimeline(card, inv, stages)
        break
      }
      case R.RunEventValue.RunBatchChanged: {
        const batch = (e.value as R.RunBatchChangedT).batch
        if (batch) {
          this.batchHistoryRevision++
          if (s(e.runId) === this.currentRunId) this.noteBatch(batch)
        }
        break
      }
      case R.RunEventValue.RunCheckpointReached: {
        const point = (e.value as R.RunCheckpointReachedT).checkpoint
        if (!point) break
        const reached = checkpointOf(s(e.runId), point)
        if (reached.run === this.currentRunId) this.checkpoints = [...this.checkpoints, reached]
        const client = this.client, rev = this.rev
        announceCheckpoint({
          checkpoint: reached, dir: this.dir, project: this.scopeName([]), cardName: this.displayName(reached.card),
          readProjectFile: client ? (p) => client.readFile(p, rev) : undefined,
        })
        break
      }
      case R.RunEventValue.RunFinished: {
        const st = (e.value as R.RunFinishedT).summary?.status
        if (st) this.runStatus = st
        this.lastFinished = Date.now()
        break
      }
    }
  }

  private recordTimeline(k: CardKey, inv: R.InvocationSummaryT, stages: TimelineEntry['stages']) {
    const n = inv.invocation ?? 0n
    const st = inv.startedAt !== null ? Number(inv.startedAt) : undefined
    const en = inv.endedAt !== null ? Number(inv.endedAt) : undefined
    let entries = this.timelineByCard.get(k)
    if (!entries) this.timelineByCard.set(k, entries = new Map())
    const entry = entries.get(n)
    if (entry) {
      entry.state = inv.state
      if (st !== undefined) entry.startedAt = st
      if (en !== undefined) entry.endedAt = en
      if (stages.length) entry.stages = stages
    } else {
      const next = { card: k, invocation: n, state: inv.state, startedAt: st, endedAt: en, stages }
      entries.set(n, next)
      this.timeline.push(next)
    }
  }

  hostPathPrompt?: { scope: string; name: string }

  async run(card: string[], propagate: boolean, reuseRecorded?: boolean) {
    const client = this.client
    if (!this.connected || !client) throw new RPCError('disconnected', L('接続していません'))
    // The last edit can succeed even if an earlier one failed. Capture all
    // pending edits before waiting for a Draft or yielding to other writers.
    const pending = this.pendingOperations.slice()
    const draft = this.inlineDraft?.revision
    const trigger = card.length === 1 && this.kind(key(card)) === 'trigger'
    let baseRev = this.rev
    if (draft) await this.finishDraftEdit()
    for (const edit of pending) {
      const { rev } = await edit
      if (rev == null) throw new RPCError('protocol', L('変更を保存できないため実行できません。'))
      baseRev = rev
    }
    if (draft?.savedRev != null && draft.savedRev > baseRev) baseRev = draft.savedRev
    if (!this.connected || this.client !== client) throw new RPCError('disconnected', L('接続していません'))
    if (this.dirty || this.inlineDraft) throw new RPCFailure({ kind: D.FailureKind.validation_failed, diagnostic: L('変更を保存できないため実行できません。') })
    if (this.rev !== baseRev || (trigger && (!this.instance(key(card)) || this.kind(key(card)) !== 'trigger'))) {
      throw new RPCFailure({ kind: D.FailureKind.revision_conflict, diagnostic: L('保存中にプロジェクトが変更されました。内容を確認して、もう一度実行してください。') })
    }
    try {
      const accepted = await client.run(baseRev, uuid(), card, propagate, 'ui', reuseRecorded)
      // A fast or empty run may already have reported newer state.
      if (this.currentRunId !== sOpt(accepted.run?.runId)) {
        this.runStatus = accepted.run ?? undefined
      }
      this.changed()
    } catch (e) {
      if (e instanceof RPCFailure && e.kind === D.FailureKind.not_found && e.args.host_path_name && this.projectId) {
        if (e.args.host_path_refresh === 'true') {
          await this.withEnvironmentChange(async () => {})
          this.notice = L('ホストパスを更新しました。もう一度実行してください。')
          this.changed()
          return
        }
        this.hostPathPrompt = { scope: e.args.host_path_scope ?? '', name: e.args.host_path_name }
        this.changed()
      }
      if (e instanceof RPCError && e.code === 'disconnected') this.reconnect() // never re-send blindly
      throw e
    }
  }

  async cancelRun() {
    const id = this.currentRunId
    if (!id || !this.canStopRun) return
    this.stopRunId = id
    this.stopError = undefined
    this.changed()
    try {
      if (!this.client) throw new RPCError('disconnected', L('接続していません'))
      const status = await this.client.cancel(id)
      if (this.stopRunId !== id || sOpt(status.runId) !== id) return
      this.runStatus = status
    } catch (error) {
      if (this.stopRunId !== id) return
      this.stopRunId = undefined
      this.stopError = L('停止を要求できませんでした（{0}）', rpcErrorText(error))
    }
    this.changed()
  }

  /** A new Card must not display the result or run state of a previous owner of its ID. */
  protected forgetResult(k: CardKey) {
    this.cardStates.delete(k)
    this.changed()
  }

  cacheUsage?: R.ProjectCacheUsageResultT

  async refreshCacheUsage() {
    if (this.closed || !this.connected || !this.client) return
    try {
      await api('/api/runtime/cache-usage', {})
      const usage = await this.client.cacheUsage()
      this.cacheUsage = usage
      this.changed()
    } catch { /* A failed measurement never interrupts execution. */ }
  }

  async clearBuildCache(): Promise<R.ProjectCacheClearResultT> {
    if (!this.client) throw new RPCError('disconnected', L('接続していません'))
    return this.client.clearCache(uuid())
  }

  async deleteRunCategory(runId: string, category: R.RunRecordCategory) {
    if (!this.projectId || !this.connected) throw new RPCError('disconnected', L('接続していません'))
    await hostCall<R.RunCategoryDeleteResultT>(H.RequestPayload.RunCategoryDeleteRequest,
      new H.RunCategoryDeleteRequestT(this.projectId, runId, category, uuid()), H.ReplyPayload.RunCategoryDeleteResult)
  }

  async deleteRunHistory(endedBefore: Date | null): Promise<R.RunHistoryDeleteResultT> {
    if (!this.client) throw new RPCError('disconnected', L('接続していません'))
    return this.client.deleteHistory(uuid(), endedBefore ? endedBefore.getTime() : null)
  }

  /** Stages of the latest invocation (undefined before any run of the Card). */
  stageProgress(k: CardKey): StageProgress | undefined {
    const st = this.cardStates.get(k)
    if (!st || st.invocation <= 0n) return undefined
    return stageProgressOf(st, this.kind(k) === 'code')
  }

  // Presentation: each UI combines the inner Cards' states itself, not hostd.
  /** State of a Card in Card from the Cards inside it. */
  compositeState(k: CardKey): D.CardState | undefined {
    const inner = [...new Set([...this.cardStates.keys(), ...this.runBatches.keys()])]
      .filter((kk) => kk.startsWith(k + '/')).flatMap((kk) => {
        const state = this.canvasCardState(kk)
        return state === undefined ? [] : [state]
      })
    if (!inner.length) return undefined
    if (inner.includes(D.CardState.failed)) return D.CardState.failed
    if (inner.includes(D.CardState.cancelled)) return D.CardState.cancelled
    if (inner.some((x) => x === D.CardState.running || x === D.CardState.preparing)) return D.CardState.running
    if (this.runActive && inner.some((x) => x === D.CardState.waiting || x === D.CardState.ready)) return D.CardState.running
    if (inner.includes(D.CardState.blocked)) return D.CardState.blocked
    return D.CardState.succeeded
  }
}
