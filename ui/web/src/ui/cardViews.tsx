import { rpcErrorText } from '../wire/rpc'
import { ViewType } from '../../shared/gen/tsugumi/data/view-type'
// Card views in in-page windows. Every view of a project stays in one place in
// this document: docking it as a panel, detaching it into a window, filling
// the page or minimizing it only changes its position, size and visibility, so
// an html view's frame and a dawn view's Worker keep running untouched. The
// page never closes a view; its Card does. When the view's run ends, its
// picture takes its place, not interactive, until a new run opens the view.
import { useCallback, useEffect, useRef, useState } from 'react'
import { L } from '../i18n'
import { ViewMode, type LiveView } from '../model/liveViews'
import { Observable, useObserve } from '../model/observable'
import { type ProjectSession } from '../model/session'
import { raiseWindow, topWindow } from '../model/windowOrder'
import { DawnViewCanvas, type ReadDawnView } from './dawnViewCanvas'
import { announceCheckpoint } from '../model/checkpoints'
import { edgeResized, insideRects, NotificationBudget, placedRect, sizedRect, type ViewRequest } from '../model/viewRequests'
import { HtmlViewFrame, type ReadHtmlView, type SendHtmlView } from './htmlViewFrame'
import { Icon } from './icons'

/** Where a view window is: docked over the canvas, floating, or filling the page. */
type ViewPlacement = 'panel' | 'window' | 'page'
type Rect = { x: number; y: number; width: number; height: number }

const titleHeight = 30
const defaultSize = { width: 760, height: 510 }

export class ViewFrame {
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
    const width = Math.min(view.width || defaultSize.width, page.width - 24)
    const height = Math.min((view.height || defaultSize.height) + chrome, page.height - 24)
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

  update(frame: ViewFrame, change: Partial<Pick<ViewFrame, 'placement' | 'minimized' | 'rect' | 'dragRegions'>>) {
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

/** The canvas area that panels dock to; the page when there is none. */
function useDockArea(): Rect {
  const measure = () => {
    const area = document.querySelector('.workbench-canvas')?.getBoundingClientRect()
    return area ? { x: area.left, y: area.top, width: area.width, height: area.height }
      : { x: 0, y: 0, width: window.innerWidth, height: window.innerHeight }
  }
  const [area, setArea] = useState(measure)
  useEffect(() => {
    const refresh = () => setArea((previous: Rect) => {
      const next = measure()
      return Object.entries(next).every(([key, value]) => previous[key as keyof Rect] === value) ? previous : next
    })
    const observer = new ResizeObserver(refresh)
    let canvas: Element | null | undefined
    const watch = () => {
      const current = document.querySelector('.workbench-canvas')
      if (current === canvas) return
      canvas = current
      observer.disconnect()
      observer.observe(document.body)
      if (canvas) observer.observe(canvas)
      refresh()
    }
    // The canvas area comes and goes with the project page.
    const mutations = new MutationObserver(watch)
    mutations.observe(document.body, { childList: true, subtree: true })
    window.addEventListener('resize', refresh)
    watch()
    return () => {
      observer.disconnect()
      mutations.disconnect()
      window.removeEventListener('resize', refresh)
    }
  }, [])
  return area
}

/** Panels share the right side of the canvas, one above another. */
function panelRect(area: Rect, index: number, count: number): Rect {
  const inset = 8
  const width = Math.min(area.width - 2 * inset, Math.max(320, Math.round(area.width * 0.42)))
  const height = (area.height - inset * (count + 1)) / count
  return { x: area.x + area.width - width - inset, y: area.y + inset + index * (height + inset), width, height }
}

export function ProjectCardViews({ session }: { session: ProjectSession }) {
  useObserve(session, viewFrames)
  const area = useDockArea()
  const views = [...session.liveViews.values()]
  const frames = views.map((view, index) => viewFrames.frame(view, index))
  const panels = views.filter((_, index) => frames[index].placement === 'panel' && !frames[index].minimized)

  // Focus inside an html view's frame never reaches this document as a click.
  useEffect(() => {
    const blur = () => setTimeout(() => {
      const active = document.activeElement
      const session = active instanceof HTMLIFrameElement ? active.closest<HTMLElement>('[data-view-window]')?.dataset.viewWindow : undefined
      const index = views.findIndex(view => view.session === session)
      if (index >= 0) viewFrames.focus(frames[index])
    })
    window.addEventListener('blur', blur)
    return () => window.removeEventListener('blur', blur)
  })

  const minimized = views.filter((_, index) => frames[index].minimized)
  return <>
    {views.map((view, index) => {
      const frame = frames[index]
      const panel = panels.indexOf(view)
      return <CardViewWindow key={view.session} view={view} frame={frame} project={session}
        dock={panel >= 0 ? panelRect(area, panel, panels.length) : undefined} />
    })}
    {minimized.length > 0 && <nav className="view-dock" aria-label={L('最小化したビュー')}>
      {minimized.map(view => <button key={view.session} type="button" className="view-dock-item"
        title={L('元に戻す')} onClick={() => viewFrames.update(viewFrames.frame(view, 0), { minimized: false })}>
        {viewTitle(session, view)}
      </button>)}
    </nav>}
  </>
}

const viewTitle = (project: ProjectSession, view: LiveView) => `${project.displayName(view.card)} · ${view.name}`

function CardViewWindow({ view, frame, project, dock }: { view: LiveView; frame: ViewFrame; project: ProjectSession; dock?: Rect }) {
  const element = useRef<HTMLElement>(null)
  const [fullscreen, setFullscreen] = useState(false)
  const [error, setError] = useState('')
  const title = viewTitle(project, view)

  useEffect(() => {
    const refresh = () => setFullscreen(!!element.current && document.fullscreenElement === element.current)
    document.addEventListener('fullscreenchange', refresh)
    return () => document.removeEventListener('fullscreenchange', refresh)
  }, [])

  const place = (placement: ViewPlacement) => {
    if (fullscreen) void document.exitFullscreen().catch(() => {})
    viewFrames.update(frame, { placement })
  }
  const minimize = () => {
    if (fullscreen) void document.exitFullscreen().catch(() => {})
    if (element.current?.contains(document.activeElement)) (document.activeElement as HTMLElement).blur?.()
    viewFrames.update(frame, { minimized: true })
  }
  const enterFullscreen = () => {
    setError('')
    const target = element.current
    if (!target?.requestFullscreen) {
      setError(L('このブラウザーではフルスクリーンを利用できません。'))
      return
    }
    void target.requestFullscreen().catch(cause => setError(rpcErrorText(cause)))
  }

  /** Moves the window, or resizes it from the edges `edges` (n, s, e, w). */
  const drag = (event: React.PointerEvent, edges = '') => {
    if (event.button !== 0 || frame.placement !== 'window') return
    event.preventDefault()
    const x0 = event.clientX, y0 = event.clientY
    const start = frame.rect
    const move = (m: PointerEvent) => {
      const dx = m.clientX - x0, dy = m.clientY - y0
      viewFrames.update(frame, { rect: edges
        ? edgeResized(start, edges, dx, dy)
        : {
          ...start,
          x: Math.max(80 - start.width, Math.min(window.innerWidth - 80, start.x + dx)),
          y: Math.max(0, Math.min(window.innerHeight - Math.max(chrome, 24), start.y + dy)),
        } })
    }
    const up = () => {
      window.removeEventListener('pointermove', move)
      window.removeEventListener('pointerup', up)
      document.body.classList.remove('dragging-window')
    }
    document.body.classList.add('dragging-window')
    window.addEventListener('pointermove', move)
    window.addEventListener('pointerup', up)
  }

  const chrome = windowChrome(view, frame.placement)
  const undecorated = chrome === 0
  // What the view asks of its window.
  const request = (asked: ViewRequest): boolean => {
    switch (asked.kind) {
      case 'drag':
        viewFrames.update(frame, { dragRegions: asked.rects })
        return true
      case 'size': {
        if (frame.placement !== 'window' || view.mode !== ViewMode.window) return false
        const page = { x: 0, y: 0, width: window.innerWidth, height: window.innerHeight }
        viewFrames.update(frame, { rect: sizedRect(frame.rect, asked, chrome, page) })
        return true
      }
      case 'copy':
        void navigator.clipboard?.writeText(asked.text).catch(() => {})
        return true
      case 'notify': {
        // Dawn views are held to the budget in their worker already.
        if (view.type === ViewType.html && !frame.budget.allow()) return false
        const client = project.rpc, rev = project.rev
        announceCheckpoint({
          checkpoint: { run: project.currentRunId ?? '', card: view.card, invocation: 0n, reachedAt: Date.now(),
            title: asked.title, body: asked.body, sound: asked.sound },
          dir: project.dir, project: project.scopeName([]), cardName: project.displayName(view.card),
          readProjectFile: client ? p => client.readFile(p, rev) : undefined, view: view.session,
        })
        return true
      }
    }
  }
  // Esc minimizes an undecorated window (it has no minimize button showing),
  // unless the browser holds the pointer for the view.
  const escape = (event: React.KeyboardEvent) => {
    if (undecorated && event.key === 'Escape' && !document.pointerLockElement) minimize()
  }
  const startDrag = (event: React.PointerEvent) => {
    const body = (event.currentTarget as HTMLElement).getBoundingClientRect()
    if (insideRects(frame.dragRegions, event.clientX - body.left, event.clientY - body.top)) drag(event)
  }
  const rect = frame.placement === 'window' ? frame.rect : frame.placement === 'panel' ? dock ?? frame.rect : undefined
  const front = topWindow() === frame.z
  const button = (label: string, icon: string, action: () => void) =>
    <button type="button" className="view-window-button" aria-label={label} title={label}
      onPointerDown={event => event.stopPropagation()} onClick={action}><Icon name={icon} size={12} /></button>

  return <section ref={element} data-view-window={view.session} role="dialog" aria-label={title}
    aria-hidden={frame.minimized || undefined}
    className={`float-window view-window view-window-${frame.placement}${front ? ' front' : ''}${frame.minimized ? ' minimized' : ''}${undecorated ? ' undecorated' : ''}`}
    style={{ zIndex: frame.z, ...(rect && { left: rect.x, top: rect.y, width: rect.width, height: rect.height }) }}
    onPointerDownCapture={() => viewFrames.focus(frame)} onFocusCapture={() => viewFrames.focus(frame)}
    onKeyDownCapture={escape}>
    {undecorated && <button type="button" className="view-window-corner-minimize" aria-label={L('最小化')} title={L('最小化（Esc）')}
      onPointerDown={event => event.stopPropagation()} onClick={minimize}><Icon name="minus" size={8} /></button>}
    {!undecorated && <header className="float-title" onPointerDown={event => drag(event)}
      onDoubleClick={() => frame.placement !== 'panel' && place(frame.placement === 'page' ? 'window' : 'page')}>
      {/* Only a Card closes its view: this page can minimize it, never end it. */}
      <div className="traffic">
        <button type="button" className="traffic-minimize" aria-label={L('最小化')} title={L('最小化')}
          onPointerDown={event => event.stopPropagation()} onClick={minimize}><Icon name="minus" size={8} /></button>
      </div>
      <span className="float-title-text">{title}</span>
      {view.picture && <span className="caption view-window-picture">{L('実行終了時の画像')}</span>}
      <div className="view-window-buttons">
        {frame.placement === 'panel' && button(L('ウィンドウで表示'), 'square.on.square', () => place('window'))}
        {frame.placement === 'window' && button(L('パネルで表示'), 'sidebar.right', () => place('panel'))}
        {frame.placement === 'window' && button(L('ページ全体に表示'), 'arrow.up.left.and.arrow.down.right', () => place('page'))}
        {frame.placement === 'page' && button(L('ウィンドウで表示'), 'arrow.down.right.and.arrow.up.left', () => place('window'))}
        {frame.placement === 'page' && !fullscreen && button(L('フルスクリーンにする'), 'viewfinder', enterFullscreen)}
      </div>
    </header>}
    {error && <p className="caption view-window-error" role="alert">{error}</p>}
    <div className="float-body">
      <CardViewContent view={view} project={project} hidden={frame.minimized} request={request} />
      {/* Hit-tested here, so a drag starts even while the view is busy. */}
      {frame.placement === 'window' && frame.dragRegions.map((r, i) => <div key={i} className="view-drag-region"
        style={{ left: r.x, top: r.y, width: r.width, height: r.height }} onPointerDown={startDrag} />)}
    </div>
    {frame.placement === 'window' && !undecorated && <div className="float-resize" onPointerDown={event => drag(event, 'se')} />}
    {frame.placement === 'window' && undecorated && ['n', 's', 'e', 'w', 'ne', 'nw', 'se', 'sw'].map(edges =>
      <div key={edges} className={`view-edge view-edge-${edges}`} onPointerDown={event => drag(event, edges)} />)}
  </section>
}

function CardViewContent({ view, project, hidden, request }: {
  view: LiveView; project: ProjectSession; hidden: boolean; request?: (request: ViewRequest) => boolean
}) {
  const client = project.rpc
  const read: ReadHtmlView = useCallback(async (target, signal) => {
    if (!client) throw new Error(L('接続していません'))
    return await client.readCardView(target.session, signal)
  }, [client])
  const readBytes: ReadDawnView = useCallback(async (target, signal) => {
    if (!client) throw new Error(L('接続していません'))
    return await client.readCardViewBytes(target.session, signal)
  }, [client])
  const send: SendHtmlView = useCallback(async (target, bytes, to) => {
    if (!client) throw new Error(L('接続していません'))
    return await client.sendView(target.session, to, bytes)
  }, [client])
  return <CardViewSurface view={view} read={read} readBytes={readBytes} send={send} hidden={hidden} request={request} />
}

export function CardViewSurface({ view, read, readBytes, send, hidden = false, request }: {
  view: LiveView; read: ReadHtmlView; readBytes: ReadDawnView; send: SendHtmlView; hidden?: boolean
  request?: (request: ViewRequest) => boolean
}) {
  useEffect(() => {
    if (view.type !== ViewType.html && view.type !== ViewType.dawn)
      return view.listen(message => message.complete?.())
  }, [view])
  if (view.picture)
    return <section className="card-view card-view-picture">
      <img src={view.picture} alt={L('{0} の実行終了時の画像', view.name)} draggable={false} />
    </section>
  return <section className="card-view">
    {view.type === ViewType.html ? <HtmlViewFrame view={view} read={read} send={send} request={request} />
      : view.type === ViewType.dawn ? <DawnViewCanvas view={view} read={readBytes} send={send} hidden={hidden} request={request} />
      : <p className="caption" role="alert">{L('未対応のビュー形式: {0}', ViewType[view.type] ?? String(view.type))}</p>}
  </section>
}
