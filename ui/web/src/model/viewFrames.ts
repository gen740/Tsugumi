import type { Rect } from './canvasKit'
import { ViewMode, type LiveView } from './liveViews'
import { Observable } from './observable'
import { NotificationBudget, placedRect } from './viewRequests'
import { raiseWindow, topWindow } from './windowOrder'

/** Where a view window is: on the canvas, floating, or filling the page. */
export type ViewPlacement = 'panel' | 'window' | 'page'

const titleHeight = 30
const defaultSize = { width: 760, height: 510 }

export class ViewFrame {
  panel?: Rect
  minimized = false
  z = raiseWindow()
  /** The floating rectangle, kept while the view is docked or fills the page. */
  rect: Rect

  /** The view's drag regions (its logical pixels): a pointer down there moves the window. */
  dragRegions: Rect[] = []
  /** At most 3 notifications in 30 seconds for this view. */
  readonly budget = new NotificationBudget()

  constructor(public placement: ViewPlacement, view: LiveView, index: number,
    page = { x: 0, y: 0, width: window.innerWidth, height: window.innerHeight }) {
    const chrome = view.undecorated ? 0 : titleHeight
    if (view.placed) {
      this.rect = placedRect({ width: view.width || defaultSize.width, height: (view.height || defaultSize.height) + chrome },
        view.x, view.y, page)
      return
    }
    const width = Math.min(view.width || defaultSize.width, Math.max(1, page.width - 24))
    const height = Math.min((view.height || defaultSize.height) + chrome, Math.max(1, page.height - 24))
    const offset = (index % 6) * 24
    this.rect = {
      x: Math.max(12, (page.width - width) / 2 + offset),
      y: Math.max(12, (page.height - height) / 2 + offset),
      width, height,
    }
  }
}

/** A floating window's title line, gone when the Card asked for none. */
export const windowChrome = (view: LiveView, placement: ViewPlacement) =>
  view.undecorated && placement === 'window' ? 0 : titleHeight

/** The presentation of every open view; the views themselves live in their project. */
class ViewFrames extends Observable {
  private readonly frames = new WeakMap<LiveView, ViewFrame>()

  frame(view: LiveView, index: number): ViewFrame {
    let frame = this.frames.get(view)
    if (!frame) {
      const placement = view.mode === ViewMode.window ? 'window' : view.mode === ViewMode.fullscreen ? 'page' : 'panel'
      frame = new ViewFrame(placement, view, index)
      // A run's pictures shown on opening the project or choosing the run
      // wait in the strip, except panels.
      if (view.recorded && placement !== 'panel') frame.minimized = true
      this.frames.set(view, frame)
    }
    return frame
  }

  update(frame: ViewFrame, change: Partial<Pick<ViewFrame, 'placement' | 'minimized' | 'rect' | 'panel' | 'dragRegions'>>) {
    if (change.placement && change.placement !== 'panel') frame.panel = undefined
    Object.assign(frame, change)
    if (change.minimized === false || change.placement) frame.z = raiseWindow()
    this.changed()
  }

  focus(frame: ViewFrame) {
    if (topWindow() === frame.z) return
    frame.z = raiseWindow()
    this.changed()
  }
}

export const viewFrames = new ViewFrames()
