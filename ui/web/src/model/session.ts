import { SessionRuns } from './sessionRuns'
import { type Notification } from './sessionConnection'
import { fileProject } from '../../shared/gen/document-values'
import { cardState, executionActivityText, livenessText, remoteExecutionLabel } from './cardRunState'
import { cardIcon, definitionKind } from './cardDefinition'
import { cardComments } from './cardComments'
import { JUNCTION_INPUTS, junctionPlace, type JunctionPlace } from './junctions'
import { readViewState, writeViewState } from '../../shared/clientViewState'
import { H, sceneRequest } from '../wire/hostLayout'
import { VersionCommentT } from '../../shared/gen/tsugumi/rpc/version-comment'
import { LiveView } from './liveViews'
import { onServerEvent } from '../api'
import { onHostEvent } from '../wire/host'
import { environmentProgress, environmentState } from '../wire/environment'
import { arr, clone, dbl, get, isObj, J, obj, real, str } from '../../shared/json'
import { D, R, LiveDisplayUpdate, RPCError, RPCFailure, s, segs, uuid, rpcErrorText } from '../wire/rpc'
import { CardGeometry, CardNodeData, orderedPorts, PortData, Pt, snapToGrid } from './canvasKit'
import type { LayoutBar, LayoutScene } from '../../shared/layoutScene'
import { type CardKey, key, path, portTypeName } from './documentValues'
import { prefs } from './prefs'
import { runMark } from './runMark'
import { cardPermissions } from './permissions'
import { L } from '../i18n'

// One open project: shared by every view showing it. Owns the RPC
// connection, the confirmed document (from tsugumid), the local draft with
// undo/redo, run progress, displays and logs. Every edit is saved at once:
// the draft holds only what is on its way to the core, or what could not be
// saved (a run in progress, a lost connection).
export class ProjectSession extends SessionRuns {
  readonly viewId: string
  readonly origin: string
  private subscription?: string
  private lastSeq = 0n

  // View state saved with ViewSave: the active tab's scope and selection.
  initialScope: string[] = []
  initialSelection = new Set<CardKey>()
  cameras = new Map<CardKey, { x: number; y: number; zoom: number }>()
  private viewRev = 0n
  private viewSaveTimer?: ReturnType<typeof setTimeout>

  /** How many notifications the UI has taken in. */
  notificationCount = 0
  private offEvents: () => void
  private offHost: () => void

  constructor(readonly dir: string, readonly key: string, readonly folderName: string) {
    super()
    // A stable view id per project and browser keeps camera/selection across launches.
    const k = `tsugumi.view.${key}`
    let v: string | null = null
    try {
      v = localStorage.getItem(k)
    } catch {}
    if (!v) {
      v = uuid()
      try {
        localStorage.setItem(k, v)
      } catch {}
    }
    this.viewId = v
    this.origin = `ui:${v}`
    this.offEvents = onServerEvent((e) => {
      if (e.type === 'settingsChanged') void this.refreshProjectTrust().catch(() => {})
    })
    this.offHost = onHostEvent((event, host) => {
      if (event.valueType === H.EventPayload.ViewActionDispatch) {
        void this.handleViewAction(event.value as H.ViewActionDispatchT, host)
        return
      }
      if (this.closed || this.connected) return
      if (event.valueType === H.EventPayload.EnvironmentState) {
        const state = event.value as H.EnvironmentStateT
        if (s(state.project) !== this.dir) return
        this.environmentKey = s(state.key)
        this.environment = environmentState(state)
      } else if (event.valueType === H.EventPayload.EnvironmentProgress) {
        const progress = event.value as H.EnvironmentProgressT
        if (s(progress.project) !== this.dir && s(progress.key) !== this.environmentKey) return
        this.environment = environmentProgress(progress)
      } else return
      this.changed()
    })
  }

  protected applyOpen(opened: R.OpenResultT) {
    this.apply(opened.snapshot!)
    this.subscription = s(opened.subscriptionId)
    this.lastSeq = opened.seq ?? 1n
    if (opened.movedState) this.notice = L('古い保存データを「{0}」に退避しました。不要になったら削除できます。', s(opened.movedState))
  }

  /** The project was left: no more connections, whatever is under way. */
  close() {
    this.closed = true
    this.connecting?.abort()
    this.offEvents?.()
    this.offHost?.()
    this.offHostOpen()
    clearTimeout(this.viewSaveTimer)
    const c = this.client
    this.client = undefined
    c?.close()
    this.connected = false
    this.resetLiveViews()
  }

  dispose() {
    this.offEvents()
    this.offHost()
    this.offHostOpen()
    this.client?.close()
    this.resetLiveViews()
  }

  protected handle(e: Notification) {
    this.notificationCount++
    if (e.subscriptionId !== this.subscription) return // stale subscription
    if (e.seq !== this.lastSeq + 1n) {
      // A gap means we cannot trust our state: open again.
      this.reconnect()
      return
    }
    this.lastSeq = e.seq
    switch (e.type) {
      case R.NotificationPayload.DocPatched: {
        const d = (e.value as R.DocPatchedT).delta
        if (d) this.applyDelta(d)
        break
      }
      case R.NotificationPayload.ViewOpened: {
        const { session, card, name, type, mode, width, height, flags } = e.value as R.ViewOpenedT
        const view = new LiveView(s(session), key(segs(card)), s(name), s(type), mode, width, height, flags)
        for (const picture of this.liveViews.pictures(view.card, view.name)) this.liveViews.close(picture.session)
        this.liveViews.open(view)
        this.reportLiveView(view, false)
        break
      }
      case R.NotificationPayload.ViewRecipientChanged: {
        const { session, path, registered } = e.value as R.ViewRecipientChangedT
        this.liveViews.get(s(session))?.setRecipient(s(path), registered)
        break
      }
      case R.NotificationPayload.ViewClosed: {
        const closed = e.value as R.ViewClosedT
        if (closed.freeze) void this.freezeLiveView(s(closed.session), closed.record, e.subscriptionId)
        else this.removeLiveView(s(closed.session))
        break
      }
      case R.NotificationPayload.ViewPictureRecorded: {
        const recorded = e.value as R.ViewPictureRecordedT
        const run = s(recorded.runId), session = s(recorded.session)
        const client = this.client
        // A view this page could not capture gets the picture another UI took.
        if (client && run === this.currentRunId && !this.liveViews.has(session)) {
          this.pictureRun ??= run
          void client.runViewPictures(run).then(async pictures => {
            const picture = pictures.find(p => s(p.session) === session)
            if (picture) await this.addRecordedPicture(client, run, picture)
          }).catch(() => {})
        }
        break
      }
      case R.NotificationPayload.DisplayUpdated: {
        const { session, bytes, creditId } = e.value as LiveDisplayUpdate
        const client = this.client
        const complete = creditId === undefined ? undefined : () => {
          void client?.viewCredit(e.subscriptionId, session, bytes.length, creditId).catch(() => {})
        }
        const view = this.liveViews.get(session)
        if (view) view.deliver({ bytes, complete })
        else complete?.()
        break
      }
      case R.NotificationPayload.VersionRunRecorded:
        this.versionGraphRevision++
        break
      case R.NotificationPayload.RunEvent:
        this.applyRunEvent(e.value as R.RunEventT)
        break
      case R.NotificationPayload.RunCategoryDeleteResult: {
        const deleted = e.value as R.RunCategoryDeleteResultT
        if (deleted.category === R.RunRecordCategory.Views)
          for (const [session, view] of [...this.liveViews])
            if (view.picture && view.pictureRun === s(deleted.runId)) this.liveViews.close(session)
        this.recordingRevision++
        this.changed()
        break
      }
      case R.NotificationPayload.LogAvailable:
        for (const listener of this.logListeners) listener(e.value as R.LogAvailableT)
        break
    }
  }

  private apply(snap: R.ProjectSnapshotT) {
    this.versionGraphRevision++
    this.executionServices = snap.executionServices
    this.rev = snap.rev ?? 0n
    this.documentRevisions.reset(this.rev)
    this.executionRev = snap.executionRev ?? 0n
    this.confirmedProject = snap.project ? fileProject(snap.project) : obj()
    this.confirmedLayoutBytes = Uint8Array.from(snap.layout)
    this.confirmedDefinitions = new Map()
    this.confirmedDefinitionMeta = new Map()
    this.readDefinitions(snap.definitions)
    this.sources = new Map()
    this.sourceDocuments.clear()
    this.externals.clear()
    this.derivedLayouts.clear()
    this.layoutTasks.clear()
    this.applySources(snap.sources, [])
    this.confirmedLayout = this.layoutAt('')
    this.refreshDerivedLayout()
    this.applyResolution(snap.resolution, snap.diagnostics)
    this.runStatus = snap.run ?? undefined
    this.viewRev = snap.viewRev ?? 0n
    const view = readViewState(snap.view)
    if (view) {
      this.initialScope = view.scope
      for (const cam of view.cameras) this.cameras.set(key(cam.scope), { x: cam.x, y: cam.y, zoom: cam.zoom })
      this.initialSelection = new Set(view.selected_cards.map(key))
    }
    this.project = clone(this.confirmedProject)
    this.layout = clone(this.confirmedLayout)
    this.documentRevisions.drain(delta => this.applyOrderedDelta(delta))
  }

  saveViewSoon(scope: string[], selection: Set<CardKey>) {
    clearTimeout(this.viewSaveTimer)
    this.viewSaveTimer = setTimeout(async () => {
      const client = this.client
      if (!client) return
      const v = writeViewState({ scope,
        cameras: [...this.cameras].map(([k, c]) => ({ scope: path(k), ...c })),
        selected_cards: [...selection].sort().map(path),
      })
      try {
        const r = await client.saveView(this.viewId, this.viewRev, v)
        this.viewRev = r.viewRev ?? this.viewRev
      } catch (e) {
        if (e instanceof RPCFailure && e.kind === D.FailureKind.revision_conflict) this.viewRev = e.currentRev ?? this.viewRev
      }
    }, 600)
  }

  /** True once the arranged layout is applied. */
  async arrange(scope: string[]): Promise<boolean> {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined) return false
    try {
      await this.operate(H.ProjectOperationBody.ProjectLayout, new H.ProjectLayoutT(prefix.replace(/\/$/, ''), H.ProjectLayoutAction.Arrange, sceneRequest(this.layoutScene(scope))))
      return true
    } catch (error) {
      this.cardEditFailed(error)
      return false
    }
  }

  /** What the canvas draws in a scope, for tsugumi-hostd to lay out. Sizes and port
   *  positions are those of `CardGeometry`, and Cards are where they are drawn. */
  layoutScene(scope: string[]): LayoutScene {
    const ids = this.cards(scope).map((c) => str(get(c, 'id'))).filter((x): x is string => !!x)
    const cards = ids.map((id) => {
      const k = key([...scope, id]), g = this.geometry(k)
      const ports = (names: string[], output: boolean) => names.map((name) => ({ name, ...g.port(name, output) }))
      return { id, ...this.placedPosition(k), ...g.size, reorderable: ['code', 'subgraph'].includes(this.kind(k)),
        // Unnamed visual anchors locate Draft wires without declaring Card ports.
        inputs: ports(this.kind(k) === 'draft' ? [''] : g.inputs, false), outputs: ports(this.kind(k) === 'draft' ? [''] : g.outputs, true) }
    })
    const wires = this.connections(scope).flatMap((c) => {
      const from = str(get(c, 'from', 'card')), to = str(get(c, 'to', 'card'))
      const fromPort = str(get(c, 'from', 'port')) ?? '', toPort = str(get(c, 'to', 'port')) ?? ''
      return from && to ? [{ from, fromPort, to, toPort }] : []
    })
    const notes = this.notes(scope).flatMap((n) => {
      const id = str(get(n, 'id'))
      return id ? [{ id, x: dbl(get(n, 'x')) ?? 0, y: dbl(get(n, 'y')) ?? 0, width: dbl(get(n, 'width')) ?? 240, height: dbl(get(n, 'height')) ?? 120 }] : []
    })
    const bar = (side: string): LayoutBar | undefined => {
      if (!scope.length) return undefined
      const list = get(this.boundary(key(scope)), side)
      return {
        ends: isObj(list) ? list.entries().flatMap(([name, v]) => {
          const card = str(get(v, 'card')), port = str(get(v, 'port'))
          return card && port ? [{ name, card, port }] : []
        }) : [],
        at: this.boundaryPosition(scope, side),
      }
    }
    return { grid: prefs.gridSize, snap: prefs.showGrid, cards, wires, notes, inputs: bar('inputs'), outputs: bar('outputs') }
  }

  /** The project's versions as last read (tsugumid/runtime/src/versions.cc). */
  versionComments = new Map<string, VersionCommentT[]>()
  versionGraphRevision = 0
  versionGraph?: R.VersionGraphT
  /** Why the last read of it failed. */
  versionGraphError?: string
  /** Made or copied by this page: it becomes a repository when it connects. */
  makeRepositoryOnConnect = false

  async refreshVersions() {
    if (!this.client || !this.projectId) return
    const revision = this.versionGraphRevision
    try {
      const graph = await this.projectHost.graph(this.projectId)
      if (revision !== this.versionGraphRevision) return
      this.versionGraph = graph
      this.versionGraphError = undefined
    } catch (e) {
      if (revision !== this.versionGraphRevision) return
      this.versionGraphError = rpcErrorText(e)
    }
    this.changed()
  }

  /** A version's Cards and wires (a commit never changes: read once). */
  versionCanvases = new Map<string, H.VersionCanvasT>()
  versionNoteBusy = new Set<string>()
  versionNoteErrors = new Map<string, string>()
  versionNotes = new Map<string, string>()
  private versionNoteRequests = new Map<string, string>()

  async loadVersionCanvas(commit: string) {
    if (!this.client || this.versionCanvases.has(commit)) return
    try {
      this.versionCanvases.set(commit, await this.layoutHost.versionCanvas(await this.client.versionCanvas(commit)))
      this.changed()
    } catch {}
  }

  async loadVersionComments(commit: string) {
    if (!this.projectId || this.versionComments.has(commit)) return
    this.versionComments.set(commit, await this.projectHost.comments(this.projectId, commit))
    this.changed()
  }

  /** Read a version's change record from hostd; no model is called. */
  async loadVersionNote(commit: string) {
    if (!this.client || !this.projectId) return
    const request = uuid()
    this.versionNoteRequests.set(commit, request)
    this.versionNoteBusy.add(commit)
    this.versionNoteErrors.delete(commit)
    this.changed()
    try {
      await this.loadVersionComments(commit)
      const text = await this.projectHost.note(this.projectId, commit)
      if (this.versionNoteRequests.get(commit) === request) this.versionNotes.set(commit, text)
    } catch (e) {
      if (this.versionNoteRequests.get(commit) === request) this.versionNoteErrors.set(commit, String((e as Error)?.message ?? e))
    } finally {
      if (this.versionNoteRequests.get(commit) === request) {
        this.versionNoteBusy.delete(commit)
        this.versionNoteRequests.delete(commit)
      }
      this.changed()
    }
  }

  async makeRepository() {
    if (!this.client) throw new RPCError('disconnected', L('接続していません'))
    await this.client.versionInit(uuid(), 'ui')
    await this.refreshVersions()
  }

  /** Names what is saved now as a version (a commit and an annotated tag). */
  async markVersion(name: string, message: string) {
    if (!this.client) throw new RPCError('disconnected', L('接続していません'))
    if (this.dirty) await this.save()
    if (this.dirty) throw new Error(L('未保存の変更があります。保存してから選んでください。'))
    await this.client.versionMark(uuid(), 'ui', name, message)
    await this.refreshVersions()
  }

  /** Starts from `commit`: the documents become that version's; a change and
   *  run from there opens a branch, and nothing later is lost. */
  async startFrom(commit: string) {
    if (!this.client) throw new RPCError('disconnected', L('接続していません'))
    if (this.dirty) throw new Error(L('未保存の変更があります。保存してから選んでください。'))
    await this.client.versionCheckout(this.rev, uuid(), 'ui', commit)
    await this.refreshVersions()
  }

  /** Ports for drawing: resolved ports when available, else declared inputs. */
  ports(k: CardKey): { inputs: string[]; outputs: string[] } {
    const d = this.portData(k)
    return { inputs: d.inputs.map((p) => p.name), outputs: d.outputs.map((p) => p.name) }
  }

  portData(k: CardKey, definition?: J): { inputs: PortData[]; outputs: PortData[] } {
    const def = definition ?? this.cardDefinition(k)
    const r = this.resolution.get(k)
    if (definitionKind(def) === 'collect') return {
      inputs: [{ name: 'in', typeName: portTypeName(r?.inputs.find((p) => p.name === 'in')) }],
      outputs: [{ name: 'out', typeName: portTypeName(r?.outputs.find((p) => p.name === 'out')) }],
    }
    const kind = definitionKind(def)
    const draft = kind === 'draft'
    if (draft || kind === 'invalid') return { inputs: [], outputs: [] }
    if (definition === undefined && r && !draft) {
      return {
        inputs: r.inputs.map((p) => ({ name: p.name, typeName: portTypeName(p) })),
        outputs: r.outputs.map((p) => ({ name: p.name, typeName: portTypeName(p) })),
      }
    }
    // Not resolved yet (unsaved) or a working copy: declared ports.
    const ins = (arr(get(def, 'inputs')) ?? []).flatMap((i) => {
      const n = str(get(i, 'name'))
      return n ? [{ name: n, typeName: portTypeName(r?.inputs.find((p) => p.name === n)) }] : []
    })
    const outs: PortData[] = (r?.outputs ?? []).map((p) => ({ name: p.name, typeName: portTypeName(p) }))
    return { inputs: ins, outputs: outs }
  }

  cardDescription(k: CardKey): string | undefined {
    return str(get(this.cardMeta(k), 'description')) || undefined
  }

  /** What a Card says about itself on hover: a Draft's summary and content. */
  cardDetails(k: CardKey): string[] {
    const desc = this.cardDescription(k)
    const content = this.kind(k) === 'draft' ? str(get(this.cardMeta(k), 'content')) : undefined
    return [desc, content, ...this.openComments(k).map((c) => L('{0}: {1}', c.author === 'agent' ? L('コメント（Agent）') : L('コメント'), c.text))].filter((x): x is string => !!x)
  }

  /** Whether a Card does not run because it needs a Draft's output. */
  waitsOnDraft(k: CardKey): boolean {
    return this.draftWaiting(path(k).slice(0, -1)).has(path(k).pop() ?? k)
  }

  /** Card ids of a scope that do not run because of a Draft. */
  draftWaiting(scope: string[]): Set<string> {
    const ids = this.cards(scope).map((c) => str(get(c, 'id'))).filter((x): x is string => !!x)
    const waits = new Set(ids.filter((id) => this.kind(key([...scope, id])) === 'draft'))
    if (!waits.size) return waits
    const conns = this.connections(scope)
    let changed = true
    while (changed) {
      changed = false
      for (const id of ids) {
        if (waits.has(id)) continue
        const sources = conns.filter((c) => str(get(c, 'to', 'card')) === id)
          .map((c) => str(get(c, 'from', 'card')) ?? '')
        const blocked = this.kind(key([...scope, id])) === 'merge'
          ? sources.length > 0 && sources.every((f) => waits.has(f))
          : sources.some((f) => waits.has(f))
        if (blocked) {
          waits.add(id)
          changed = true
        }
      }
    }
    return waits
  }

  nodeData(k: CardKey, opts: { definition?: J; meta?: J; outputs?: PortData[] } = {}): CardNodeData {
    const kind = opts.definition === undefined ? this.kind(k) : definitionKind(opts.definition)
    const state = this.cardStates.get(k)
    const batch = this.executionBatch(k)
    const executionList = batch?.executionList === true
    const empty = executionList && batch.complete && !batch.failed && batch.invocationCount === 0
    const diags = this.resolution.get(k)?.diagnostics ?? []
    const ports = this.portData(k, opts.definition)
    const def = opts.definition ?? this.cardDefinition(k)
    const m = opts.meta ?? this.cardMeta(k)
    let summary = str(get(m, 'description'))
    // What a Draft shows on its Card is what it says it will do; a Card whose
    // definition cannot be read, what the core says about it.
    if (kind === 'draft') summary = str(get(m, 'content')) || summary
    if (kind === 'invalid') summary = diags.find((x) => x.error)?.message ?? L('Card の定義を読めません')
    const title = str(get(m, 'title'))
    const editing = kind === 'draft' && this.inlineDraft?.card === k
    const pending = state?.executionState === D.RemoteExecutionState.queued || state?.executionState === D.RemoteExecutionState.disconnected ||
      state?.executionState === D.RemoteExecutionState.cancelling ? remoteExecutionLabel(state.executionState) : undefined
    return {
      title: title?.trim() ? title : this.displayName(k), kind, runMark: state || batch ? runMark(this.runStatus) : undefined, symbol: cardIcon(kind, str(get(def, 'symbol'))), summary: summary || undefined,
      inputs: this.visualPorts(k, ports.inputs, false), outputs: this.visualPorts(k, opts.outputs ?? ports.outputs, true),
      result: !state && kind !== 'draft' && this.waitsOnDraft(k) ? L('Draft のため実行しない') : undefined,
      activity: state?.transfer ?? executionActivityText(state)?.short ?? pending,
      state: kind === 'subgraph' ? this.compositeState(k) : this.canvasCardState(k), stage: empty ? undefined : this.stageProgress(k), executionList,
      invocation: empty ? 0n : state?.invocation ?? 0n, runContinues: this.runActive,
      failure: state && (state.state === D.CardState.failed || state.state === D.CardState.blocked) ? state.failure ?? cardState(state.state).label : undefined,
      notStarted: state?.state === D.CardState.failed ? state.notStarted : undefined,
      // The core's clock, on this machine's.
      endedAt: state?.endedAt !== undefined ? state.endedAt + (this.coreClockOffset ?? 0) : undefined,
      seconds: state?.endedAt !== undefined && state.startedAt !== undefined ? Math.max(0, state.endedAt - state.startedAt) / 1000 : undefined,
      errors: diags.filter((x) => x.error).map((x) => x.message), warnings: diags.filter((x) => !x.error).map((x) => x.message),
      permissions: cardPermissions(def),
      draftEditing: editing, openComments: cardComments(m).filter((c) => !c.resolved).length,
      liveness: state ? livenessText(state, () => this.coreNow()) : undefined,
      activityDetail: executionActivityText(state)?.text,
      worker: state?.executionService ? (state.executionService === 'local' ? L('プロジェクトの実行環境') : state.executionService) : undefined,
      portGrid: prefs.showGrid ? prefs.gridSize : undefined,
    }
  }

  /** Where a Card is drawn: with the grid on, one saved off the grid (placed
   *  before the grid was on, or under another spacing) is shown on the nearest
   *  line, so its ports are on the grid too. Nothing is saved until it is moved. */
  placedPosition(k: CardKey): Pt {
    const p = this.position(k)
    return prefs.showGrid ? { x: snapToGrid(p.x, prefs.gridSize), y: snapToGrid(p.y, prefs.gridSize) } : p
  }

  // Shown ports and their order (the layout's inputOrder / outputOrder) are
  // presentation: each UI works them out itself rather than asking hostd.
  private visualPorts(k: CardKey, ports: PortData[], output: boolean): PortData[] {
    if (!['code', 'draft', 'subgraph'].includes(this.kind(k))) return ports
    const saved = arr(get(this.layoutOf(path(k).slice(0, -1)), 'cards', this.layoutKey(k), output ? 'outputOrder' : 'inputOrder')) ?? []
    return orderedPorts(ports, saved.flatMap(v => typeof v === 'string' ? [v] : []))
  }

  /** Keep the layout while reducing crossings (LayoutUntangle); one undo restores every port. */
  async untangle(scope: string[]) {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined) return
    try { await this.operate(H.ProjectOperationBody.ProjectLayout, new H.ProjectLayoutT(prefix.replace(/\/$/, ''), H.ProjectLayoutAction.Untangle, sceneRequest(this.layoutScene(scope)))) }
    catch (error) { this.cardEditFailed(error) }
  }

  async moveSelection(scope: string[], cards: Set<CardKey>, notes: Set<string>, dx: number, dy: number, snap = 0): Promise<void> {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined) return
    const local = (keys: Set<CardKey>) => [...keys].map(k => this.layoutKey(k)).sort()
    try {
      await this.operate(H.ProjectOperationBody.ProjectMove, new H.ProjectMoveT(prefix.replace(/\/$/, ''), local(cards), [...notes].sort(), dx, dy, snap, sceneRequest(this.layoutScene(scope))))
    } catch (e) { this.cardEditFailed(e) }
  }

  /** Whether the canvas shows this Card's ports in an order of its own. */
  hasPortOrder(k: CardKey): boolean {
    const entry = get(this.layoutOf(path(k).slice(0, -1)), 'cards', this.layoutKey(k))
    return !!(arr(get(entry, 'inputOrder'))?.length || arr(get(entry, 'outputOrder'))?.length)
  }

  /** Back to the declared order of the ports, in one undo step. */
  async resetPortOrder(keys: Iterable<CardKey>) {
    const targets = [...keys].filter(k => this.hasPortOrder(k))
    if (!targets.length) return
    const edits: H.ProjectEditT[] = []
    for (const k of targets) {
      const scope = path(k).slice(0, -1), prefix = this.projectPrefix(scope)
      if (prefix === undefined) continue
      const entry = get(this.layoutOf(scope), 'cards', this.layoutKey(k))
      for (const field of ['inputOrder', 'outputOrder']) {
        const value = get(entry, field)
        if (value !== undefined) edits.push(this.fieldEdit(`${prefix}layout.bin`, ['cards', this.layoutKey(k), field], value, undefined))
      }
    }
    try { await this.operateFields(edits) } catch (error) { this.cardEditFailed(error) }
  }

  /** The inputs an output of a Card is connected to, each once. */
  fanout(k: CardKey, port: string): number {
    const scope = path(k).slice(0, -1), id = path(k).at(-1)
    const seen = new Set<string>()
    for (const c of this.connections(scope))
      if (str(get(c, 'from', 'card')) === id && str(get(c, 'from', 'port')) === port)
        seen.add(`${str(get(c, 'to', 'card')) ?? ''}\0${str(get(c, 'to', 'port')) ?? ''}`)
    return seen.size
  }

  private savedJunction(k: CardKey, port: string): J | undefined {
    return (arr(get(this.layoutOf(path(k).slice(0, -1)), 'cards', this.layoutKey(k), 'junctions')) ?? [])
      .find(j => str(get(j, 'port')) === port)
  }

  /** Where an output's wires split (world units), when it has a junction and enough inputs for one. */
  junction(k: CardKey, port: string): { x: number; y: number } | undefined {
    if (this.fanout(k, port) < JUNCTION_INPUTS) return undefined
    const j = this.savedJunction(k, port)
    const x = dbl(get(j, 'x')), y = dbl(get(j, 'y'))
    return x !== undefined && y !== undefined ? { x, y } : undefined
  }

  /** The junctions drawn in a scope: of the outputs with enough inputs. */
  junctions(scope: string[]): JunctionPlace[] {
    const inputs = new Map<string, { from: string; port: string; to: Set<string> }>()
    for (const c of this.connections(scope)) {
      const from = str(get(c, 'from', 'card')), port = str(get(c, 'from', 'port'))
      if (from === undefined || port === undefined) continue
      const id = `${from}\0${port}`
      const entry = inputs.get(id) ?? { from, port, to: new Set<string>() }
      entry.to.add(`${str(get(c, 'to', 'card')) ?? ''}\0${str(get(c, 'to', 'port')) ?? ''}`)
      inputs.set(id, entry)
    }
    const out: JunctionPlace[] = []
    for (const { from, port, to } of inputs.values()) {
      if (to.size < JUNCTION_INPUTS) continue
      const card = key([...scope, from]), j = this.savedJunction(card, port)
      const x = dbl(get(j, 'x')), y = dbl(get(j, 'y'))
      if (x !== undefined && y !== undefined) out.push({ card, port, at: { x, y } })
    }
    return out
  }

  /** The outputs of a Card whose wires can branch at a junction. */
  junctionOutputs(k: CardKey): string[] {
    return this.geometry(k).outputs.filter(p => this.fanout(k, p) >= JUNCTION_INPUTS)
  }

  /** Puts an output's junction where Arrange would (hostd's layout::junctions, `junctionPlace`). */
  addJunction(k: CardKey, port: string) {
    const scope = path(k).slice(0, -1), id = path(k).at(-1)
    const world = (c: CardKey, name: string, output: boolean) => {
      const o = this.placedPosition(c), p = this.geometry(c).port(name, output)
      return { x: o.x + p.x, y: o.y + p.y }
    }
    const source = world(k, port, true)
    const inputs = this.connections(scope).flatMap(c => {
      const to = str(get(c, 'to', 'card')), tp = str(get(c, 'to', 'port'))
      if (str(get(c, 'from', 'card')) !== id || str(get(c, 'from', 'port')) !== port || to === undefined || tp === undefined) return []
      const tk = key([...scope, to])
      return this.instance(tk) ? [world(tk, tp, false)] : []
    })
    if (!inputs.length) return
    const cards = this.cards(scope).flatMap(c => {
      const cid = str(get(c, 'id'))
      if (cid === undefined) return []
      const ck = key([...scope, cid])
      return [{ ...this.placedPosition(ck), ...this.geometry(ck).size }]
    })
    this.setJunction(k, port, junctionPlace(source, inputs, cards,
      prefs.gridSize > 0 ? prefs.gridSize : 20, prefs.showGrid))
  }

  /** Moves an output's junction, or removes it (undefined), in one undo step. */
  setJunction(k: CardKey, port: string, p: { x: number; y: number } | undefined) {
    const scope = path(k).slice(0, -1), prefix = this.projectPrefix(scope)
    if (prefix === undefined) return
    void this.operateFields(() => {
      const old = this.savedJunction(k, port)
      const value = p && obj([['port', port], ['x', real(Math.round(p.x * 10) / 10)], ['y', real(Math.round(p.y * 10) / 10)]])
      if (old === undefined && value === undefined) return []
      return [this.fieldEdit(`${prefix}layout.bin`, ['cards', this.layoutKey(k), 'junctions', obj([['port', port]])], old, value)]
    }).catch(e => this.cardEditFailed(e))
  }

  geometry(k: CardKey): CardGeometry {
    return new CardGeometry(this.nodeData(k))
  }
}
