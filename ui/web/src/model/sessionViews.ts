import { SessionOperations } from './sessionOperations'
import { errorMessage } from '../errorMessage'
import { H } from '../wire/hostLayout'
import { LiveView, LiveViews } from './liveViews'
import { onHostOpen, sharedHost, type HostConnection } from '../wire/host'
import { decodeViewInput } from '../wire/hostViews'
import { cardPath, R, RPCClient, s, segs } from '../wire/rpc'
import { ViewType } from '../../shared/gen/tsugumi/data/view-type'
import { key, path } from './documentValues'

// The Card views of a ProjectSession: live views reported to hostd as this
// page presents them, view actions hostd sends here, and the pictures runs
// kept of their views shown in the views' places.
export abstract class SessionViews extends SessionOperations {
  abstract get currentRunId(): string | undefined

  readonly liveViews = new LiveViews()

  protected offHostOpen = onHostOpen(host => {
    for (const view of this.liveViews.values()) if (view.live) this.reportLiveView(view, false, host)
  })

  protected reportLiveView(view: LiveView, closed: boolean, host?: HostConnection) {
    const project = this.projectId
    if (!project) return
    void (async () => {
      const owner = host ?? await sharedHost()
      if (!closed && this.liveViews.get(view.session) !== view) return
      const window = new H.ViewWindowT(view.session, cardPath(path(view.card)), view.name,
        view.type, view.mode, view.width, view.height, view.flags, view.x, view.y)
      await owner.call(H.RequestPayload.ViewPresentationRequest,
        new H.ViewPresentationRequestT(project, window, closed), H.ReplyPayload.Acknowledgement)
      if (!closed && this.liveViews.get(view.session) !== view) {
        await owner.call(H.RequestPayload.ViewPresentationRequest,
          new H.ViewPresentationRequestT(project, window, true), H.ReplyPayload.Acknowledgement)
      }
    })().catch(() => {})
  }

  protected resetLiveViews() {
    for (const view of this.liveViews.values()) if (view.live) this.reportLiveView(view, true)
    this.liveViews.reset()
  }

  /** The run whose view pictures stand in the views' places. */
  pictureRun?: string

  /** Shows the pictures `runId` kept of its views in their places, instead of
   *  any other run's. Live views stay; a live view of the same Card and name
   *  hides its picture. */
  async showRunPictures(runId: string | undefined) {
    const c = this.client
    this.pictureRun = runId
    for (const [session, view] of [...this.liveViews]) if (view.picture && view.pictureRun !== runId) this.liveViews.close(session)
    this.changed()
    if (!c || !runId) return
    const pictures = await c.runViewPictures(runId).catch(() => [] as R.RunViewPictureT[])
    for (const picture of pictures) await this.addRecordedPicture(c, runId, picture)
  }

  protected async addRecordedPicture(c: RPCClient, runId: string, picture: R.RunViewPictureT) {
    const session = s(picture.session)
    if (this.pictureRun !== runId || this.liveViews.has(session)) return
    const card = key(segs(picture.card))
    const name = s(picture.name)
    // A live view of the same view replaces its picture.
    if ([...this.liveViews.values()].some(view => view.live && view.card === card && view.name === name)) return
    const png = await c.readRunViewPicture(runId, session).catch(() => undefined)
    if (!png || this.client !== c || this.pictureRun !== runId || this.liveViews.has(session)) return
    const view = new LiveView(session, card, name, ViewType.unspecified, picture.mode, picture.width, picture.height)
    view.recorded = true
    view.freeze(png, runId)
    this.liveViews.open(view)
    this.changed()
  }

  /** The run ended: take the view's picture before it stops, show it in the
   *  view's place, and send it for the run's record when the run keeps one. */
  protected async freezeLiveView(session: string, record: boolean, subscription: string) {
    const view = this.liveViews.get(session)
    if (!view || !view.live) return
    const run = this.currentRunId
    this.reportLiveView(view, true)
    // An html view's page cannot be captured reliably: it has no picture here.
    const png = view.type === ViewType.dawn ? await view.snapshot(true).catch(() => undefined) : undefined
    if (this.liveViews.get(session) !== view) return
    if (!png) {
      this.liveViews.close(session)
      this.changed()
      // Another UI may still record a picture of it.
      return
    }
    view.freeze(png, run)
    this.pictureRun = run
    this.changed()
    if (record) void this.client?.sendViewPicture(subscription, session, png).catch(() => {})
  }

  protected async handleViewAction(event: H.ViewActionDispatchT, host: HostConnection) {
    if (this.closed || !this.connected || s(event.projectId) !== this.projectId) return
    const session = s(event.session)
    const view = this.liveViews.get(session)
    if (!view?.live) return
    const result = new H.ViewActionCompleteRequestT(s(event.request), session)
    try {
      if (event.actionType === H.ViewAction.ViewSnapshot) {
        result.png = Array.from(await view.snapshot())
      } else {
        const input = decodeViewInput(event.action)
        if (!input) throw new Error('Invalid Card view input')
        await view.sendInput(input)
      }
    } catch (error) {
      result.error = errorMessage(error)
    }
    await host.call(H.RequestPayload.ViewActionCompleteRequest, result, H.ReplyPayload.Acknowledgement).catch(() => {})
  }

  protected removeLiveView(session: string): boolean {
    const view = this.liveViews.get(session)
    if (!view) return false
    this.liveViews.close(session)
    this.reportLiveView(view, true)
    this.changed()
    return true
  }
}
