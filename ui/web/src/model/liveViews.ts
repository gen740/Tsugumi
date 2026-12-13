import type { ViewInput } from '../dawn/workerProtocol'
import { ViewType } from '../../shared/gen/tsugumi/data/view-type'
import type { CardKey } from './documentValues'

export const ViewMode = { panel: 0, window: 1, fullscreen: 2 } as const

/** Delivery transfers ownership of the byte buffer to the single listener. */
export type ViewMessage = { bytes: Uint8Array<ArrayBuffer>; complete?: () => void; at?: number }

export interface LiveViewRenderer {
  setRecipient(card: string, registered: boolean): void
  sendInput(event: ViewInput): Promise<void>
  snapshot(forRunPicture?: boolean): Promise<Uint8Array<ArrayBuffer>>
  dispose(): void
}

export class LiveView {
  private receive?: (message: ViewMessage) => void
  private readonly pending: ViewMessage[] = []
  private readonly recipients = new Set<string>()
  private closed = false
  private renderer?: LiveViewRenderer
  /** A PNG object URL once the view's run ended: the view's last state, no longer live. */
  picture?: string
  /** The run whose record holds the picture; set for pictures of a run. */
  pictureRun?: string
  /** The picture came from the run's record, not from this page's live view. */
  recorded = false

  constructor(
    readonly session: string, readonly card: CardKey, readonly name: string,
    /** unspecified for a run's recorded picture, which nothing renders live. */
    readonly type: ViewType, readonly mode: number, readonly width: number, readonly height: number,
    readonly flags = 0,
    /** WINDOW with PLACE: fractions 0..1 of the page. */
    readonly x = 0, readonly y = 0,
  ) {}

  /** A WINDOW the Card opened without a title bar or frame. */
  get undecorated() { return this.mode === ViewMode.window && (this.flags & 4) !== 0 }
  /** A WINDOW the Card placed at x, y. */
  get placed() { return this.mode === ViewMode.window && (this.flags & 8) !== 0 }

  setRecipient(card: string, registered: boolean) {
    if (this.closed) return
    if (registered) this.recipients.add(card)
    else this.recipients.delete(card)
    this.renderer?.setRecipient(card, registered)
  }

  attachRenderer(renderer: LiveViewRenderer): () => void {
    if (this.closed) {
      renderer.dispose()
      return () => {}
    }
    this.renderer?.dispose()
    this.renderer = renderer
    for (const card of this.recipients) renderer.setRecipient(card, true)
    return () => {
      if (this.renderer !== renderer) return
      this.renderer = undefined
      renderer.dispose()
    }
  }

  async sendInput(event: ViewInput): Promise<void> {
    if (!this.renderer) throw new Error('This view has no active Dawn renderer')
    await this.renderer.sendInput(event)
  }

  async snapshot(forRunPicture = false): Promise<Uint8Array<ArrayBuffer>> {
    if (!this.renderer) throw new Error('This view has no active Dawn renderer')
    return await this.renderer.snapshot(forRunPicture)
  }

  /** The run ended: the view stops and shows `png` in its place. */
  freeze(png: Uint8Array<ArrayBuffer>, run?: string) {
    this.close()
    this.picture = URL.createObjectURL(new Blob([png], { type: 'image/png' }))
    this.pictureRun = run
  }

  // The relay bounds the outstanding messages by credit. Keep the first
  // messages until the presentation mounts, including while a popup is blocked.
  listen(receive: (message: ViewMessage) => void): () => void {
    if (this.closed) return () => {}
    this.receive = receive
    for (const message of this.pending.splice(0)) receive(message)
    return () => {
      if (this.receive === receive) this.receive = message => message.complete?.()
    }
  }

  deliver(message: ViewMessage) {
    if (this.closed) {
      message.complete?.()
      return
    }
    const received = { ...message, at: performance.timeOrigin + performance.now() }
    if (this.receive) this.receive(received)
    else this.pending.push(received)
  }

  get live() { return !this.closed }

  close() {
    this.closed = true
    this.renderer?.dispose()
    this.renderer = undefined
    this.recipients.clear()
    this.receive = undefined
    for (const message of this.pending.splice(0)) message.complete?.()
  }
}

export class LiveViews extends Map<string, LiveView> {
  open(view: LiveView) {
    if (!this.has(view.session)) this.set(view.session, view)
  }

  close(session: string) {
    const view = this.get(session)
    if (!view) return false
    this.delete(session)
    view.close()
    if (view.picture) URL.revokeObjectURL(view.picture)
    return true
  }

  removePictures(match: (view: LiveView) => boolean) {
    for (const view of this.values()) if (view.picture && match(view)) this.close(view.session)
  }

  reset() {
    for (const session of this.keys()) this.close(session)
  }
}
