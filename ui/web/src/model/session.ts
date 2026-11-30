import { SessionCanvas } from './sessionCanvas'
import { type Notification } from './sessionConnection'
import { fileProject } from '../../shared/gen/document-values'
import { readViewState, writeViewState } from '../../shared/clientViewState'
import { H } from '../wire/hostLayout'
import { VersionCommentT } from '../../shared/gen/tsugumi/rpc/version-comment'
import { LiveView } from './liveViews'
import { onServerEvent } from '../api'
import { onHostEvent } from '../wire/host'
import { environmentProgress, environmentState } from '../wire/environment'
import { clone, obj } from '../../shared/json'
import { D, R, LiveDisplayUpdate, RPCError, RPCFailure, s, segs, uuid, rpcErrorText } from '../wire/rpc'
import { type CardKey, key, path } from './documentValues'
import { L } from '../i18n'

// One open project: shared by every view showing it. Owns the RPC
// connection, the confirmed document (from tsugumid), the local draft with
// undo/redo, run progress, displays and logs. Every edit is saved at once:
// the draft holds only what is on its way to the core, or what could not be
// saved (a run in progress, a lost connection).
export class ProjectSession extends SessionCanvas {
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
}
