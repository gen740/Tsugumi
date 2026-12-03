import type { Notification } from './sessionConnection'
import { SessionVersions } from './sessionVersions'
import { fileProject } from '../../shared/gen/document-values'
import { readViewState, writeViewState } from '../../shared/clientViewState'
import { H } from '../wire/hostLayout'
import { LiveView } from './liveViews'
import { onServerEvent } from '../api'
import { onHostEvent } from '../wire/host'
import { environmentProgress, environmentState } from '../wire/environment'
import { clone, obj } from '../../shared/json'
import { D, R, LiveDisplayUpdate, RPCFailure, s, segs, uuid } from '../wire/rpc'
import { type CardKey, key, path } from './documentValues'
import { L } from '../i18n'

// One open project: shared by every view showing it. Owns the RPC
// connection, the confirmed document (from tsugumid), the local draft with
// undo/redo, run progress, displays and logs. Every edit is saved at once:
// the draft holds only what is on its way to the core, or what could not be
// saved (a run in progress, a lost connection).
//
// Its parts are layers, each extending the one before: SessionConnection,
// SessionDocument, SessionEditing, SessionOperations, SessionViews,
// SessionRuns, SessionCanvas and SessionVersions. This class ties them
// together: it applies the opened snapshot and the notifications, and keeps
// the view state saved with ViewSave.
export class ProjectSession extends SessionVersions {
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
        const { session, card, name, type, mode, width, height, flags, x, y } = e.value as R.ViewOpenedT
        const view = new LiveView(s(session), key(segs(card)), s(name), type, mode, width, height, flags, x, y)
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
        if (deleted.category === R.RunRecordCategory.Values && s(deleted.runId) === this.currentRunId) {
          this.runValuesRevision++
          for (const state of this.cardStates.values()) {
            state.recordedInputs?.clear()
            state.recordedOutputs?.clear()
          }
        }
        this.recordingRevision++
        this.changed()
        break
      }
      case R.NotificationPayload.RunHistoryDeleted: {
        const removed = new Set((e.value as R.RunHistoryDeletedT).runIds.map(s))
        if (this.currentRunId && removed.has(this.currentRunId)) this.runStatus = undefined
        for (const [session, view] of [...this.liveViews])
          if (view.pictureRun && removed.has(view.pictureRun)) this.liveViews.close(session)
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
}
