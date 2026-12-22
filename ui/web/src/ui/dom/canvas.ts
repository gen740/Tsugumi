import { get, real, str, type J } from '../../../shared/json'
import { L } from '../../i18n'
import { agentAppearance } from '../../model/agentAppearance'
import { app } from '../../model/app'
import { canvasFor, midPoint, rectBetween, type Scene, type SceneDrag } from '../../model/canvas'
import { CardGeometry, NEW_PORT, type Pt, type Rect, snapToGrid, type Stage } from '../../model/canvasKit'
import { type DefinitionTemplate, NOTE_COLORS } from '../../model/cardDefinition'
import { type CardKey, path } from '../../model/documentValues'
import type { JunctionPlace } from '../../model/junctions'
import { measureNote, noteRect } from '../../model/noteGeometry'
import { panelRects } from '../../model/viewPanels'
import { CANVAS_ONLY, prefs, type ShortcutAction, tip } from '../../model/prefs'
import type { ProjectSession } from '../../model/session'
import { viewFrames } from '../../model/viewFrames'
import type { Workspace, WorkflowTab } from '../../model/workspace'
import { DEFINITION_DRAG, EXTERNAL_DEFINITION_DRAG, EXTERNAL_DRAG, openCard, openWorkflowWindow, runAll, showLog } from '../actions'
import { type MenuItem, newCardItems, type TemplatePlacement } from '../menu'
import { boundaryBar, groupFrame, noteColor, noteFontSize, place, stickyNote, tint } from './annotations'
import { CanvasCard } from './card'
import { gridStyle } from './cardVisuals'
import { detailsBubble, hoverContent, type HoverTarget } from './details'
import { cardSearch } from './find'
import { attr, html, lineIcon, svg, text } from './elements'
import { drive as follow } from './gestures'
import { WireLayer } from './wires'

const sameTarget = (a?: HoverTarget, b?: HoverTarget) =>
  a === b || (!!a && !!b && a.kind === b.kind && (a.kind === 'card' ? a.k === (b as { k: CardKey }).k : a.i === (b as { i: number }).i))

const isTyping = (t: EventTarget | null) => !!(t as HTMLElement | null)?.closest?.('input, textarea, select, [contenteditable="true"]')

// ---- Menus ------------------------------------------------------------------------------

/** Right-click menu of a Card. */
export function cardMenu(workspace: Workspace, session: ProjectSession, tab: WorkflowTab, k: CardKey, onGroup?: () => void): MenuItem[] {
  const kind = session.kind(k)
  const targets = tab.selection.has(k) ? new Set(tab.selection) : new Set([k])
  const cannotRun = !session.connected || session.runActive || kind === 'invalid'
  const editable = session.isEditable
  return [
    ...(kind === 'subgraph' ? [
      { label: L('開く'), action: () => tab.enter(path(k)) },
      { label: L('新しいタブで開く'), action: () => workspace.openTab(path(k)) },
      { label: L('別ウインドウで開く'), action: () => openWorkflowWindow(session, path(k)) },
      'divider' as const,
    ] : []),
    kind === 'draft' && { label: L('名前と内容を書く'), disabled: !editable, action: () => canvasFor(session, tab).writeDraft(k) },
    { label: L('設定…'), action: () => app.openWindow(session, { kind: 'card', card: k }) },
    { label: L('コメント…'), action: () => app.openWindow(session, { kind: 'card', card: k, category: 'notes' }) },
    { label: L('実行履歴…'), action: () => app.openWindow(session, { kind: 'executions', card: k }) },
    { label: L('成果物…'), action: () => app.openWindow(session, { kind: 'artifacts', card: k }) },
    { label: L('ログを表示'), action: () => showLog(workspace, k) },
    ...[...(session.liveViews?.values() ?? [])].filter(view => view.card === k).flatMap(view => {
      const frame = viewFrames.frame(view, 0)
      if (frame.placement !== 'panel') return []
      return [{ label: frame.minimized ? L('表示「{0}」を広げる', view.name) : L('表示「{0}」を折りたたむ', view.name),
        action: () => viewFrames.update(frame, { minimized: !frame.minimized }) }]
    }),
    { label: L('Skill を実行'), submenu: app.chat(session).skills.filter(s => s.scoped).map(s => ({ label: `$${s.name} (${s.scope?.join(', ') ?? ''})`, disabled: app.chat(session).busy, action: () => {
      workspace.set('showChat', true)
      app.chat(session).send(`$${s.name}`, [...targets], s.name)
    } })) },
    {
      label: L('チャットに参照を追加'), action: () => {
        for (const t of [...targets].sort()) app.chat(session).addReference({ kind: 'card', card: t })
        workspace.set('showChat', true)
      },
    },
    session.kind(k) === 'trigger' && !k.includes('/') && { label: L('記録済みの入出力を再利用して実行'), disabled: cannotRun, action: () => runAll(session, true) },
    'divider',
    { label: L('複製'), disabled: !editable, action: () => void session.duplicate(targets, tab.scope).then((s) => tab.setSelection(s)) },
    [...targets].some((t) => session.hasPortOrder(t)) && {
      label: L('ポートの並びを元に戻す'), disabled: !editable, action: () => session.resetPortOrder(targets),
    },
    // An output feeding several inputs: its wires can branch at one point (display only).
    ...session.junctionOutputs(k).map((port) => session.junction(k, port)
      ? { label: L('「{0}」の分岐点を外す', port), disabled: !editable, action: () => session.setJunction(k, port, undefined) }
      : { label: L('「{0}」の分岐点を置く（見た目だけ）', port), disabled: !editable, action: () => session.addJunction(k, port) }),
    {
      label: L('グループ化（見た目だけ）'), action: () => {
        if (!tab.selection.has(k)) tab.setSelection([k])
        if (onGroup) onGroup()
        else canvasFor(session, tab).groupSelection()
      },
    },
    {
      label: L('Card in Card にまとめる（新しい external プロジェクト）'), disabled: !editable,
      action: () => void session.makeSubgraph(targets, tab.scope).then((nk) => nk && tab.setSelection([nk])),
    },
    'divider',
    { label: L('入力を切断'), disabled: !editable, action: () => session.disconnect(k, true, tab.scope) },
    { label: L('出力を切断'), disabled: !editable, action: () => session.disconnect(k, false, tab.scope) },
    {
      label: L('削除'), destructive: true, disabled: !editable, action: () => {
        session.deleteCards(targets, tab.scope)
        tab.setSelection([...tab.selection].filter((x) => !targets.has(x)))
      },
    },
  ]
}


interface NoteContent { id: string; body: HTMLElement; content: string }
export interface CanvasOverlay {
  scene: Scene
  batches: CardKey[]
  notes: NoteContent[]
}
interface CanvasOptions {
  workspace: Workspace
  session: ProjectSession
  tab: WorkflowTab
  menu: (e: MouseEvent, items: MenuItem[]) => void
  template: (where: TemplatePlacement) => void
  overlay?: (overlay: CanvasOverlay) => void
}

/** Own the scene, input and scheduling for one workflow tab. The host
 *  supplies menus and optional rich content such as Markdown and chat. */
export function mountCanvas(root: HTMLElement, options: CanvasOptions) {
  const { workspace, session, tab, menu: showMenu, template: setTemplatePlacement } = options
  const cv = canvasFor(session, tab)
  const owner = new AbortController()
  const { signal } = owner
  const bg = html('div', 'cv-bg')
  const behind = html('div', 'cv-world')
  const links = svg('svg', { class: 'cv-panel-link', 'aria-hidden': 'true' })
  const groups = html('div')
  behind.append(groups)
  const wires = new WireLayer()
  const world = html('div', 'cv-world')
  const boundary = html('div'), junctions = html('div'), cards = html('div'), notes = html('div')
  world.append(boundary, junctions, cards, notes)
  const pendingLayer = svg('svg', { class: 'cv-wires', width: '100%', height: '100%', 'aria-hidden': 'true' })
  const rubber = svg('path', { fill: 'none', stroke: 'var(--accent)', 'stroke-width': 2, 'stroke-dasharray': '6 4' })
  pendingLayer.append(rubber)
  const marqueeEl = html('div', 'cv-marquee')
  const cut = html('div', 'cv-cut')
  const remove = html('button', 'btn btn-prominent btn-small')
  remove.type = 'button'
  remove.append(lineIcon('scissors', 12), L('切断'))
  cut.append(remove)
  const layers = [bg, links, behind, wires.el, world, pendingLayer, marqueeEl, cut]
  root.prepend(...layers)
  root.classList.add('cv-canvas')
  root.tabIndex = 0
  root.setAttribute('aria-label', 'Canvas')

  const nodes = new Map<CardKey, CanvasCard>()
  const sticky = new Map<string, ReturnType<typeof stickyNote>>()
  const noteBodies = new Map<Element, J>()
  const noteObserver = new ResizeObserver(entries => {
    for (const { target } of entries) {
      const note = noteBodies.get(target)
      if (note && measureNote(note, (target as HTMLElement).offsetHeight + 22)) invalidate()
    }
  })
  let scene: Scene
  let scope = tab.scope
  let cam = cv.camera, z = cam.zoom
  let cardDrag: SceneDrag['cards'], boundaryDrag: SceneDrag['boundary'], junctionDrag: SceneDrag['junction']
  let pending: { from: [CardKey, string]; fromOutput: boolean; point: Pt } | undefined
  let marquee: Rect | undefined, noteDrag: { id: string; dx: number; dy: number } | undefined
  let panning = false, spaceHeld = false
  let hover: HoverTarget | undefined, wanted: HoverTarget | undefined, hoverTimer: ReturnType<typeof setTimeout> | undefined
  let pointer = { x: 0, y: 0 }, hoverAt = pointer
  let dirty = true, frame: number | undefined
  function schedule() {
    if (frame === undefined && !signal.aborted) frame = requestAnimationFrame(draw)
  }
  function invalidate() { dirty = true; schedule() }
  const interacting = () => !!(cardDrag || pending || marquee || panning || boundaryDrag || noteDrag || junctionDrag)
  const setSpaceHeld = (held: boolean) => { if (spaceHeld !== held) { spaceHeld = held; schedule() } }
  const setPanning = (value: boolean) => { panning = value; schedule() }
  const setPending = (value: typeof pending) => { pending = value; schedule() }
  const setMarquee = (value: typeof marquee) => { marquee = value; schedule() }
  const setNoteDrag = (value: typeof noteDrag) => { noteDrag = value; schedule() }
  const setCardDrag = (value: typeof cardDrag) => { cardDrag = value; invalidate() }
  const setJunctionDrag = (value: typeof junctionDrag) => { junctionDrag = value; invalidate() }
  const setBoundaryDrag = (value: typeof boundaryDrag) => { boundaryDrag = value; invalidate() }
  const drive = (
    e: PointerEvent, threshold: number, move: (e: PointerEvent) => void, end: (e: PointerEvent, moved: boolean) => void,
  ) =>
    follow(e, threshold, move, (ev, moved) => {
      if (ev.type === 'pointercancel') {
        cardDrag = boundaryDrag = junctionDrag = pending = noteDrag = marquee = undefined
        panning = false
        invalidate()
      } else end(ev, moved)
    }, signal)
  const screen = (p: Pt) => cv.screen(p)
  const local = (e: MouseEvent) => {
    const r = root.getBoundingClientRect()
    return { x: e.clientX - r.left, y: e.clientY - r.top }
  }
  const focus = () => root.focus({ preventScroll: true })

  const onWheel = (e: WheelEvent) => {
    if ((e.target as HTMLElement).closest('.cv-find, .cv-draft-edit, .cv-bubble-host.takes')) return
    e.preventDefault()
    clearHover()
    const r = root.getBoundingClientRect()
    const p = { x: e.clientX - r.left, y: e.clientY - r.top }
    const wd = (e as WheelEvent & { wheelDeltaY?: number }).wheelDeltaY
    // A mouse wheel steps by lines: Firefox says so (deltaMode), Chrome gives 120 per
    // line. Chrome gives a trackpad's pixels as 3 × deltaY, which is a multiple of 120
    // when the trackpad moves by 40 px: that one is not a wheel.
    const mouse = e.deltaMode !== 0 || (typeof wd === 'number' && wd !== 0 && Math.abs(wd) % 120 === 0 && wd !== -3 * e.deltaY && e.deltaX === 0)
    // As on the Mac, a wheel zooms by the same steps with ⌘ or without.
    if (mouse) cv.zoomBy(Math.max(0.5, 1 + (e.deltaMode === 1 ? -e.deltaY : (wd ?? -e.deltaY) / 120) * 0.08), p)
    else if (e.ctrlKey || e.metaKey) cv.zoomBy(Math.exp(-e.deltaY * 0.01), p)
    else {
      const c = cv.camera
      cv.setCamera({ ...c, x: c.x - e.deltaX, y: c.y - e.deltaY })
    }
  }

  // ---- Hover details ----

  const search = cardSearch(root, session, tab, cv)
  search.input.oninput = () => {
    cv.set('findText', search.input.value)
    search.update(scene.cardKeys, false)
  }
  const bubble = html('div', 'cv-bubble-host')
  bubble.onpointerdown = bubble.ondblclick = e => e.stopPropagation()
  let displayed: HoverTarget | undefined
  let width = 0, height = 0
  function showDetails(target: HoverTarget | undefined, at: Pt, refresh: boolean) {
    if (!target) {
      if (displayed) {
        bubble.remove()
        bubble.replaceChildren()
        displayed = undefined
      }
      return
    }
    if (refresh || !sameTarget(displayed, target)) {
      displayed = target
      const content = hoverContent(session, scope, target, workspace)
      bubble.classList.toggle('takes', !!content.openLog)
      bubble.replaceChildren(detailsBubble(content))
      if (!bubble.parentNode) root.append(bubble)
      width = bubble.offsetWidth
      height = bubble.offsetHeight
    }
    const position = (p: number, size: number, limit: number) => {
      const origin = p + 14 + size > limit - 6 ? p - 14 - size : p + 14
      return Math.max(6, Math.min(origin, limit - size - 6)) + 'px'
    }
    bubble.style.left = position(at.x, width, cv.size.width)
    bubble.style.top = position(at.y, height, cv.size.height)
  }

  const clearHover = () => {
    clearTimeout(hoverTimer)
    wanted = undefined
    if (hover) { hover = undefined; schedule() }
  }

  const track = (p: Pt) => {
    pointer = p
    if (interacting()) return clearHover()
    // On the way to details that take the pointer, and inside them, they stay.
    if (bubble.parentNode && bubble.classList.contains('takes')) {
      const at = bubble.getBoundingClientRect(), r = root.getBoundingClientRect()
      if (p.x + r.left >= at.left - 14 && p.x + r.left <= at.right + 14 &&
          p.y + r.top >= at.top - 14 && p.y + r.top <= at.bottom + 14) return
    }
    const w = cv.world(p)
    let target: HoverTarget | undefined
    const k = scene.cardAt(w)
    // A Draft being written has its details in front of it.
    if (k) target = k === session.inlineDraft?.card ? undefined : { kind: 'card', k }
    else {
      // About 8 points on screen either side of the line, at any zoom.
      const i = scene.wireAt(w, 8 / z)
      if (i !== undefined) target = { kind: 'wire', i }
    }
    if (cv.details !== undefined && !(target?.kind === 'card' && target.k === cv.details)) cv.set('details', undefined)
    if (sameTarget(target, wanted)) {
      if (hover) { hoverAt = p; schedule() }
      return
    }
    clearTimeout(hoverTimer)
    wanted = target
    if (hover) { hover = undefined; schedule() }
    if (!target) return
    // A short wait, so moving across the canvas does not flash details.
    hoverTimer = setTimeout(() => {
      hoverAt = pointer
      hover = target
      schedule()
    }, 450)
  }

  // ---- Actions ----

  const select = (k: CardKey, toggle: boolean) => {
    if (toggle) {
      const n = new Set(tab.selection)
      if (n.has(k)) n.delete(k)
      else n.add(k)
      tab.selectedConnection = undefined
      // Adding to the selection keeps what a marquee caught.
      tab.setSelection(n, tab.selectedNotes)
    } else {
      tab.selectedConnection = undefined
      tab.setSelection([k])
    }
  }

  const backgroundTap = (p: Pt) => {
    // A click near a wire selects it (the path as drawn); elsewhere clears the selection.
    const i = scene.wireAt(cv.world(p), Math.max(5, 7 / z))
    if (i !== undefined) {
      tab.selectedConnection = i
      tab.setSelection([])
      return
    }
    tab.selectedConnection = undefined
    tab.setSelection([])
  }

  /** The port under a point (screen), within a finger's width. */
  const nearestPort = (p: Pt, output: boolean, except: CardKey): [CardKey, string] | undefined => {
    const w = cv.world(p)
    let best: [CardKey, string] | undefined, bestD = Infinity
    for (const k of scene.cardKeys) {
      if (k === except) continue
      const g = scene.geometry(k)
      for (const port of output ? g.outputs : g.inputs) {
        const pt = scene.portWorld(k, port, output)
        const d = Math.hypot(pt.x - w.x, pt.y - w.y)
        if (d < 18 / z + 6 && d < bestD) {
          best = [k, port]
          bestD = d
        }
      }
    }
    return best
  }

  /** A dropped wire attaches anywhere on a Draft Card. */
  const wireTarget = (p: Pt, output: boolean, except: CardKey): [CardKey, string] | undefined => {
    const near = nearestPort(p, output, except)
    if (near) return near
    const w = cv.world(p), m = 18 / z + 6
    const k = [...scene.cardKeys].reverse().find((x) => {
      if (x === except || session.kind(x) !== 'draft') return false
      const r = scene.cardRect(x)
      return w.x >= r.x - m && w.x <= r.x + r.width + m && w.y >= r.y - m && w.y <= r.y + r.height + m
    })
    return k ? [k, NEW_PORT] : undefined
  }

  /** Keeps the Draft's name and content under its permanent key. */
  const finishDraftEdit = () => { void session.finishDraftEdit() }

  const addBuiltin = (t: DefinitionTemplate, at?: Pt) => {
    void cv.addBuiltin(t, at).then((k) => { if (k && t === 'draft') cv.writeDraft(k) }).catch((e) => { session.notice = String(e); session.changed() })
  }

  const single = () => (tab.selection.size === 1 ? [...tab.selection][0] : undefined)

  const canvasAction = (a: ShortcutAction) => {
    const k = single()
    switch (a) {
      case 'openSettings': if (k) app.openWindow(session, { kind: 'card', card: k }); break
      case 'openArtifacts': if (k) app.openWindow(session, { kind: 'artifacts', card: k }); break
      case 'openLog': if (k) showLog(workspace, k); break
      case 'addDraft': {
        void cv.addDraft().then((d) => { if (d) cv.writeDraft(d) }).catch((e) => { session.notice = String(e); session.changed() })
        break
      }
      case 'generateDrafts': {
        if (session.dirty || session.runActive) break
        const drafts = scene.cardKeys.filter((x) => session.kind(x) === 'draft')
        const chosen = drafts.filter((x) => tab.selection.has(x))
        workspace.set('showChat', true)
        app.chat(session).generateDrafts(scope, chosen.length ? chosen : drafts)
        break
      }
      default: cv.handle(a)
    }
  }

  /** Esc: cancel what is going on, then clear the selection. */
  const escape = () => {
    if (pending) setPending(undefined)
    else if (cv.findText !== undefined) cv.set('findText', undefined)
    else if (hover || cv.details !== undefined) {
      clearHover()
      cv.set('details', undefined)
    } else cv.escape()
  }

  const onKeyDown = (e: KeyboardEvent) => {
    // Keys typed in a field, or in an editor sheet (a portal of the canvas), are theirs.
    if (isTyping(e.target) || !root.contains(e.target as Node)) return
    if (document.querySelector('.menu-backdrop')) return
    if (e.key === ' ') {
      if ((e.target as Element).closest('button, a')) return
      e.preventDefault()
      if (!spaceHeld) setSpaceHeld(true)
      return
    }
    if (e.key === 'Escape') {
      e.preventDefault()
      return escape()
    }
    if ((e.key === 'Backspace' || e.key === 'Delete') && !e.metaKey && !e.ctrlKey && !e.altKey) {
      e.preventDefault()
      return cv.deleteSelection()
    }
    const a = prefs.action(e, true)
    if (!a || !(CANVAS_ONLY.has(a) || a === 'find' || a === 'showDetails' || a === 'addNote')) return
    e.preventDefault()
    e.stopPropagation()
    canvasAction(a)
  }

  // ---- Pointer gestures ----

  const startPan = (e: PointerEvent, tap?: () => void) => {
    const start = { x: e.clientX, y: e.clientY, cx: cv.camera.x, cy: cv.camera.y }
    clearHover()
    drive(e, 2, (ev) => {
      setPanning(true)
      cv.setCamera({ ...cv.camera, x: start.cx + ev.clientX - start.x, y: start.cy + ev.clientY - start.y }, false)
    }, (_ev, moved) => {
      setPanning(false)
      if (moved) cv.saveView()
      else tap?.()
    })
  }

  // Middle button, or Space + drag: pan anywhere on the canvas.
  const onPointerDownCapture = (e: PointerEvent) => {
    if (e.button === 1 || (e.button === 0 && spaceHeld)) {
      e.preventDefault()
      e.stopPropagation()
      focus()
      startPan(e)
    }
  }

  const onBackgroundDown = (e: PointerEvent) => {
    if (e.button !== 0) return
    focus()
    clearHover()
    const start = local(e)
    if (e.shiftKey) {
      drive(e, 2, (ev) => setMarquee(rectBetween(start, local(ev))), (ev, moved) => {
        setMarquee(undefined)
        if (!moved) return backgroundTap(start)
        tab.selectedConnection = undefined
        const items = scene.itemsIn(rectBetween(cv.world(start), cv.world(local(ev))))
        tab.setSelection(items.cards, items.notes)
      })
      return
    }
    startPan(e, () => backgroundTap(start))
  }

  const onCardDown = (k: CardKey, e: PointerEvent) => {
    if (e.button !== 0) return
    e.stopPropagation()
    focus()
    const start = { x: e.clientX, y: e.clientY }
    const toggle = e.shiftKey || e.metaKey
    let keys: Set<CardKey> | undefined
    drive(e, 3, (ev) => {
      clearHover()
      if (!keys) {
        if (!tab.selection.has(k)) tab.setSelection([k])
        keys = new Set(tab.selection)
      }
      setCardDrag({ keys, dx: (ev.clientX - start.x) / z, dy: (ev.clientY - start.y) / z })
    }, (ev, moved) => {
      setCardDrag(undefined)
      if (!moved || !keys) return select(k, toggle)
      moveSelection((ev.clientX - start.x) / z, (ev.clientY - start.y) / z)
    })
  }

  const moveSelection = (dx: number, dy: number) =>
    cv.moveSelection(tab.selection, tab.selectedNotes, dx, dy, prefs.showGrid ? prefs.gridSize : undefined)

  /** Drags the selection from one of its notes. */
  const dragSelection = (e: PointerEvent) => {
    const start = { x: e.clientX, y: e.clientY }
    drive(e, 3, (ev) => {
      clearHover()
      setCardDrag({ keys: tab.selection, dx: (ev.clientX - start.x) / z, dy: (ev.clientY - start.y) / z })
    }, (ev, moved) => {
      setCardDrag(undefined)
      if (moved) moveSelection((ev.clientX - start.x) / z, (ev.clientY - start.y) / z)
    })
  }

  const onPortDown = (k: CardKey, port: string, output: boolean, e: PointerEvent) => {
    focus()
    if (!session.isEditable) return
    clearHover()
    setPending({ from: [k, port], fromOutput: output, point: local(e) })
    drive(e, 1, (ev) => pending && setPending({ from: [k, port], fromOutput: output, point: local(ev) }), (ev) => {
      if (!pending) return
      setPending(undefined)
      if (!session.isEditable) return
      const other = wireTarget(local(ev), !output, k)
      if (!other) return
      const own: [CardKey, string] = [k, port]
      void (output ? session.connect(own, other, scope) : session.connect(other, own, scope))
        .catch((e) => { session.notice = String(e); session.changed() })
    })
  }

  /** Moves a boundary bar; the wires to its ports follow while dragging. */
  const onBoundaryDown = (input: boolean, origin: Pt, e: PointerEvent) => {
    if (e.button !== 0) return
    e.stopPropagation()
    focus()
    const start = { x: e.clientX, y: e.clientY }
    drive(e, 3, (ev) => {
      clearHover()
      setBoundaryDrag({ input, dx: (ev.clientX - start.x) / z, dy: (ev.clientY - start.y) / z })
    }, (ev, moved) => {
      setBoundaryDrag(undefined)
      if (!moved) return
      let x = origin.x + (ev.clientX - start.x) / z, y = origin.y + (ev.clientY - start.y) / z
      if (prefs.showGrid) {
        x = snapToGrid(x, prefs.gridSize)
        y = snapToGrid(y, prefs.gridSize)
      }
      // Layout only (the external's layout.bin).
      session.setBoundaryPosition(scope, input ? 'inputs' : 'outputs', { x: Math.round(x), y: Math.round(y) })
    })
  }

  /** Moves a junction (layout only); its branches follow while dragging. */
  const onJunctionDown = (j: JunctionPlace, e: PointerEvent) => {
    if (e.button !== 0) return
    e.stopPropagation()
    focus()
    if (!session.isEditable) return
    const start = { x: e.clientX, y: e.clientY }
    drive(e, 2, (ev) => {
      clearHover()
      setJunctionDrag({ card: j.card, port: j.port, dx: (ev.clientX - start.x) / z, dy: (ev.clientY - start.y) / z })
    }, (ev, moved) => {
      setJunctionDrag(undefined)
      if (!moved) return
      const from = session.junction(j.card, j.port) ?? j.at
      const p = { x: from.x + (ev.clientX - start.x) / z, y: from.y + (ev.clientY - start.y) / z }
      // On the grid along the flow, as Arrange puts it: across it the trunk can stay straight.
      if (prefs.showGrid) p.y = snapToGrid(p.y, prefs.gridSize)
      session.setJunction(j.card, j.port, p)
    })
  }

  const onDrop = (e: DragEvent) => {
    const item = e.dataTransfer?.getData('text/plain')
    if (!item || !session.isEditable) return
    e.preventDefault()
    const at = cv.world(local(e))
    if (item.startsWith(EXTERNAL_DEFINITION_DRAG)) {
      const parts = item.slice(EXTERNAL_DEFINITION_DRAG.length).split('\n')
      if (parts.length === 2) void session.placeDefinitionCopy(parts[0], parts[1], scope, at).then((k) => k && tab.setSelection([k]))
    } else if (item.startsWith(EXTERNAL_DRAG)) {
      void session.placeExternalCopy(item.slice(EXTERNAL_DRAG.length), scope, at).then((k) => k && tab.setSelection([k]))
    } else if (item.startsWith(DEFINITION_DRAG)) {
      tab.setSelection([session.placeDefinition(item.slice(DEFINITION_DRAG.length), at)])
    }
  }

  const backgroundMenu = (e: MouseEvent) => {
    const at = cv.world(local(e))
    showMenu(e, [
      { label: L('Card を追加'), disabled: !session.isEditable, submenu: newCardItems((t) => addBuiltin(t, at), () => setTemplatePlacement({ scope: [...scope], at })) },
      { label: L('付箋を追加'), action: () => cv.addNote(at) },
      'divider',
      { label: L('全体表示'), action: () => cv.fitAll() },
      { label: L('整列'), action: () => void cv.arrange() },
      tab.selection.size > 0 && { label: L('選択をグループ化'), disabled: !session.connected, action: () => cv.groupSelection() },
    ])
  }

  function attachCard(k: CardKey, el: HTMLElement) {
    el.onpointerdown = e => {
      if (e.button !== 0) return
      const target = e.target as Element
      if (target.closest('button, .cv-draft-edit')) return
      const port = target.closest<HTMLElement>('.cv-port.connectable')
      if (port) {
        e.stopPropagation()
        onPortDown(k, port.dataset.port!, port.dataset.output === 'true', e)
      } else onCardDown(k, e)
    }
    el.ondblclick = e => {
      if (!(e.target as Element).closest('button, .cv-draft-edit')) openCard(session, k, tab)
    }
    el.onclick = e => {
      const button = (e.target as Element).closest('button')
      if (!button || button.disabled) return
      e.stopPropagation()
      if (button.dataset.stage !== undefined) {
        showLog(workspace, k, Number(button.dataset.stage) as Stage, session.cardStates.get(k)?.invocation, session.currentRunId)
      } else if (button.matches('.cv-comments')) app.openWindow(session, { kind: 'card', card: k, category: 'notes' })
      else if (button.matches('.cv-start-run')) {
        if (session.runActive) void session.cancelRun()
        else runAll(session)
      }
    }
    el.oncontextmenu = e => showMenu(e, [...cardMenu(workspace, session, tab, k, () => cv.groupSelection()),
      { label: L('付箋を追加'), action: () => {
        const r = scene.cardRect(k)
        cv.addNote({ x: r.x + r.width + 20, y: r.y }, path(k).at(-1))
      } }])
  }

  function editDraft(k: CardKey, input: HTMLTextAreaElement) {
    const draft = session.inlineDraft
    if (draft?.card !== k) return
    if (input.value !== draft.content) input.value = draft.content
    if (input.oninput) return
    input.oninput = () => { if (session.inlineDraft?.card === k) session.setDraftEdit({ content: input.value }) }
    input.onblur = () => {
      if (!signal.aborted && session.inlineDraft?.card === k) finishDraftEdit()
    }
    input.onkeydown = e => {
      if (e.isComposing || !(e.key === 'Escape' || (e.key === 'Enter' && (e.metaKey || e.ctrlKey)))) return
      e.preventDefault()
      e.stopPropagation()
      finishDraftEdit()
      focus()
    }
    input.focus({ preventScroll: true })
    input.setSelectionRange(input.value.length, input.value.length)
  }

  function drawCards(refresh: boolean) {
    const margin = 96
    const visible = scene.visibleCards({
      ...cv.world({ x: -margin, y: -margin }),
      width: cv.size.width > 0 ? (cv.size.width + 2 * margin) / z : 0,
      height: cv.size.height > 0 ? (cv.size.height + 2 * margin) / z : 0,
    }, session.inlineDraft?.card)
    const keep = new Set(visible)
    for (const [k, node] of nodes) if (!keep.has(k)) {
      nodes.delete(k)
      node.el.remove()
    }
    const batches: CardKey[] = []
    let next = cards.firstElementChild
    for (const k of visible) {
      const existing = nodes.get(k)
      const node = existing ?? new CanvasCard(k)
      if (!existing) {
        nodes.set(k, node)
        attachCard(k, node.el)
      }
      if (node.el !== next) cards.insertBefore(node.el, next)
      next = node.el.nextElementSibling
      if (session.executionBatch(k)?.executionList) batches.push(k)
      if (existing && !refresh) continue
      const data = scene.data(k)
      const point = scene.origin(k)
      node.el.style.left = point.x + 'px'
      node.el.style.top = point.y + 'px'
      const stop = session.runActive
      const start = data.kind === 'trigger' && !k.includes('/') ? {
        stop, enabled: stop ? session.canStopRun : session.connected,
        help: stop ? tip(L('Workflow の実行を停止（チャットの回答停止とは別の操作です）'), 'stop') : tip(L('ここから Workflow を実行'), 'run'),
      } : undefined
      node.update(data, scene.geometry(k), tab.selection.has(k), session.isEditable, start)
      if (data.draftEditing) editDraft(k, node.el.querySelector('textarea')!)
    }
    return batches
  }

  function drawFrames() {
    groups.replaceChildren()
    for (const g of session.groups(scope)) {
      const id = str(g.get('id'))
      if (!id) continue
      const members = scene.groupMembers(g)
      const el = groupFrame(g, scope, session, scene.groupRect(members))
      el.onpointerdown = e => {
        if (e.button !== 0) return
        focus()
        startPan(e, () => {
          tab.selectedConnection = undefined
          tab.setSelection(members)
        })
      }
      el.ondblclick = () => cv.set('editingGroup', id)
      el.oncontextmenu = e => showMenu(e, [
        { label: L('グループを編集…'), action: () => cv.set('editingGroup', id) },
        { label: L('メンバーを選択'), action: () => tab.setSelection(members) },
        'divider',
        { label: L('グループを解除（Card は残ります）'), action: () => session.ungroup(id) },
      ])
      groups.append(el)
    }
    boundary.replaceChildren()
    const b = scene.boundary
    if (b) for (const [r, ports, input] of [[b.top, b.inputs, true], [b.bottom, b.outputs, false]] as const) {
      const bar = boundaryBar(input, ports, r, session)
      bar.onpointerdown = e => onBoundaryDown(input, r, e)
      boundary.append(bar)
    }
    junctions.replaceChildren()
    for (const j of scene.junctions) {
      const el = html('div', 'cv-junction' + (scene.junctionLit(j) ? ' lit' : ''))
      el.dataset.junction = j.card + '.' + j.port
      el.setAttribute('role', 'img')
      el.setAttribute('aria-label', L('分岐点'))
      el.title = L('分岐点（見た目だけ。ドラッグで動かせます）')
      el.style.left = j.at.x + 'px'
      el.style.top = j.at.y + 'px'
      el.onpointerdown = e => onJunctionDown(j, e)
      el.oncontextmenu = e => showMenu(e, [
        { label: L('分岐点を外す'), disabled: !session.isEditable, action: () => session.setJunction(j.card, j.port, undefined) },
      ])
      junctions.append(el)
    }
    links.replaceChildren()
    for (const [view, panel] of panelRects(scene)) {
      const card = scene.cardRect(view.card)
      links.append(svg('line', { x1: card.x + card.width / 2, y1: card.y + card.height / 2,
        x2: panel.x + panel.width / 2, y2: panel.y + panel.height / 2, 'vector-effect': 'non-scaling-stroke' }))
    }
  }

  function drawNotes() {
    const shown: NoteContent[] = []
    const keep = new Set<string>()
    for (const n of session.notes(scope)) {
      const id = str(get(n, 'id'))
      if (!id) continue
      keep.add(id)
      const r = noteRect(n)
      let note = sticky.get(id)
      if (!note) {
        sticky.set(id, note = stickyNote())
        notes.append(note.el)
      }
      const { el, body, handle } = note
      if (noteBodies.get(body) !== n) {
        // The same Markdown height may now belong to a new layout revision.
        noteObserver.unobserve(body)
        noteBodies.set(body, n)
        noteObserver.observe(body)
      }
      const selected = tab.selectedNotes.has(id)
      const d = noteDrag?.id === id ? { dx: noteDrag.dx / z, dy: noteDrag.dy / z } : selected ? cardDrag : undefined
      place(el, { ...r, x: r.x + (d?.dx ?? 0), y: r.y + (d?.dy ?? 0) })
      const color = noteColor(get(n, 'color'))
      el.classList.toggle('selected', selected)
      Object.assign(el.style, { borderRadius: '6px', borderColor: tint(color, 0.5), background: tint(color, 0.28) })
      body.style.width = Math.max(1, r.width - 22) + 'px'
      body.style.fontSize = noteFontSize(n) + 'px'
      const content = str(get(n, 'text')) ?? ''
      if (!options.overlay) text(body, content)
      shown.push({ id, body, content })
      handle.onpointercancel = () => { handle.style.transform = '' }
      handle.ondblclick = e => e.stopPropagation()
      handle.onpointerdown = e => {
        if (e.button !== 0) return
        e.stopPropagation()
        const sx = e.clientX, sy = e.clientY
        drive(e, 1, ev => {
          handle.style.transform = `translate(${(ev.clientX - sx) / z}px, ${(ev.clientY - sy) / z}px)`
        }, (ev, moved) => {
          handle.style.transform = ''
          if (!moved) return
          session.updateNote(id, v => {
            v.set('width', real(Math.round(Math.max(120, r.width + (ev.clientX - sx) / z))))
            const dy = (ev.clientY - sy) / z
            if (Math.abs(dy) >= 0.5) v.set('height', real(Math.round(Math.max(60, r.height + dy))))
          })
        })
      }
      el.onpointerdown = e => {
        if (e.button !== 0) return
        e.stopPropagation()
        focus()
        if (tab.selectedNotes.has(id)) return dragSelection(e)
        const start = { x: e.clientX, y: e.clientY }
        let first = true
        drive(e, 3, (ev) => {
          if (first) tab.setSelection([])
          first = false
          setNoteDrag({ id, dx: ev.clientX - start.x, dy: ev.clientY - start.y })
        }, (ev, moved) => {
          setNoteDrag(undefined)
          if (!moved) return
          session.updateNote(id, (v) => {
            v.set('x', real(Math.round(r.x + (ev.clientX - start.x) / z)))
            v.set('y', real(Math.round(r.y + (ev.clientY - start.y) / z)))
          })
        })
      }
      el.ondblclick = e => {
        e.stopPropagation()
        cv.set('editingNote', id)
      }
      el.oncontextmenu = e => {
        const current = noteFontSize(n)
        const setFont = (v: number) => {
          const f = Math.max(8, Math.min(48, v))
          session.updateNote(id, (x) => x.set('fontSize', f === 13 ? undefined : real(f)))
        }
        showMenu(e, [
          { label: L('付箋を編集…'), action: () => cv.set('editingNote', id) },
          { label: L('関連する Card'), submenu: [
            { label: L('指定なし'), checked: !str(get(n, 'card')), action: () => session.updateNote(id, v => v.set('card', undefined)) },
            ...scene.cardKeys.map(k => ({ label: session.displayName(k), checked: str(get(n, 'card')) === path(k).at(-1),
              action: () => session.updateNote(id, v => v.set('card', path(k).at(-1))) })),
          ] },
          { label: L('色'), submenu: NOTE_COLORS.map((c) => ({ label: c.label, checked: (str(get(n, 'color')) ?? 'yellow') === c.id, action: () => session.updateNote(id, (x) => x.set('color', c.id)) })) },
          {
            label: L('文字の大きさ'), submenu: [
              { label: L('大きく'), action: () => setFont(current + 2) },
              { label: L('小さく'), action: () => setFont(current - 2) },
              'divider',
              ...[11, 13, 16, 20, 28].map((v) => ({ label: L('{0}{1}', v, v === 13 ? L('（デフォルト）') : ''), checked: current === v, action: () => setFont(v) })),
            ],
          },
          'divider',
          { label: L('付箋を削除'), destructive: true, action: () => session.removeNote(id) },
        ])
      }
    }
    for (const [id, note] of sticky) if (!keep.has(id)) {
      noteObserver.unobserve(note.body)
      noteBodies.delete(note.body)
      note.el.remove()
      sticky.delete(id)
    }
    return shown
  }

  let batches: CardKey[] = []
  let noteContent: NoteContent[] = []
  let editingNote: string | undefined, editingGroup: string | undefined
  let lastNoteDrag: typeof noteDrag
  let lastWidth = -1, lastHeight = -1
  function draw() {
    frame = undefined
    const refresh = dirty
    dirty = false
    if (refresh) {
      if (scope !== tab.scope) clearHover()
      scope = tab.scope
      cv.fitIfNew()
      scene = cv.scene({ cards: cardDrag, boundary: boundaryDrag, junction: junctionDrag })
    }
    const cameraChanged = cam !== cv.camera || lastWidth !== cv.size.width || lastHeight !== cv.size.height
    lastWidth = cv.size.width
    lastHeight = cv.size.height
    const scaled = z !== cv.camera.zoom || !root.hasAttribute('data-canvas-zoom')
    cam = cv.camera
    z = cam.zoom
    root.classList.toggle('cv-grab', spaceHeld || panning)
    attr(root, 'data-canvas-zoom', z)
    const grid = gridStyle(cam, prefs.showGrid, prefs.gridSize)
    Object.assign(bg.style, { backgroundImage: grid.backgroundImage ?? '', backgroundSize: grid.backgroundSize ?? '',
      backgroundPosition: grid.backgroundPosition ?? '' })
    const transform = `translate(${cam.x}px, ${cam.y}px) scale(${z})`
    behind.style.transform = world.style.transform = transform
    links.style.transformOrigin = '0 0'
    links.style.transform = transform
    links.style.overflow = 'visible'
    if (scaled) {
      world.style.setProperty('--port-hit', Math.max(16 / z, 18) + 'px')
      const d = Math.max(6 / z, 8) + 4 / z
      world.style.setProperty('--junction-size', d + 'px')
      world.style.setProperty('--junction-border', 2 / z + 'px')
      world.style.setProperty('--hit', Math.min(0, (d - Math.max(16 / z, 18)) / 2) + 'px')
      world.classList.toggle('hide-labels', 9.5 * z < CardGeometry.minText)
      world.classList.toggle('hide-status', 10 * z < CardGeometry.minText)
    }
    const progress = agentAppearance.animateWork && !prefs.tsugumiStill ? session.presence.progress(Date.now() / 1000) : undefined
    wires.draw(scene, cam, prefs.animateLines, progress)
    if (progress !== undefined) schedule()
    if (refresh) drawFrames()
    if (refresh || cameraChanged) batches = drawCards(refresh)
    const notesChanged = refresh || noteDrag !== lastNoteDrag
    if (notesChanged) {
      noteContent = drawNotes()
      lastNoteDrag = noteDrag
    }
    if (pending && scene.cardKeys.includes(pending.from[0])) {
      const p = screen(scene.portWorld(pending.from[0], pending.from[1], pending.fromOutput))
      attr(rubber, 'd', `M${p.x},${p.y}L${pending.point.x},${pending.point.y}`)
    } else attr(rubber, 'd', undefined)
    marqueeEl.hidden = !marquee
    if (marquee) place(marqueeEl, marquee)
    const i = tab.selectedConnection
    const mid = i !== undefined && midPoint(scene.wires.find(w => w.connection === i)?.pts ?? [])
    cut.hidden = !mid
    if (mid) {
      const m = screen(mid)
      cut.style.left = m.x + 'px'
      cut.style.top = m.y + 'px'
      remove.disabled = !session.isEditable
    }
    const shown = interacting() ? undefined : hover ?? (cv.details !== undefined && session.instance(cv.details)
      ? { kind: 'card' as const, k: cv.details } : undefined)
    let bubbleAt = hoverAt
    if (!hover && shown?.kind === 'card') {
      const r = scene.cardRect(shown.k)
      bubbleAt = screen({ x: r.x + r.width, y: r.y })
    }
    search.update(scene.cardKeys, refresh)
    showDetails(shown, bubbleAt, refresh || cameraChanged)
    const editorsChanged = editingNote !== cv.editingNote || editingGroup !== cv.editingGroup
    if (notesChanged || cameraChanged || editorsChanged) {
      editingNote = cv.editingNote
      editingGroup = cv.editingGroup
      options.overlay?.({ scene, batches, notes: noteContent })
    }
  }

  remove.onclick = () => {
    if (!session.isEditable || tab.selectedConnection === undefined) return
    session.removeConnection(tab.selectedConnection, scope)
    tab.selectedConnection = undefined
    tab.changed()
  }
  bg.onpointerdown = onBackgroundDown
  bg.ondblclick = () => cv.fitAll()
  bg.oncontextmenu = backgroundMenu
  root.addEventListener('keydown', onKeyDown, { signal })
  root.addEventListener('keyup', e => { if (e.key === ' ') setSpaceHeld(false) }, { signal })
  root.addEventListener('focusout', e => {
    if (!root.contains(e.relatedTarget as Node)) setSpaceHeld(false)
  }, { signal })
  root.addEventListener('pointerdown', onPointerDownCapture, { capture: true, signal })
  root.addEventListener('pointermove', e => {
    if (search.el.contains(e.target as Node)) clearHover()
    else track(local(e))
  }, { signal })
  root.addEventListener('pointerleave', clearHover, { signal })
  root.addEventListener('wheel', onWheel, { passive: false, signal })
  root.addEventListener('dragover', e => {
    if (session.isEditable && e.dataTransfer?.types.includes('text/plain')) {
      e.preventDefault()
      e.dataTransfer.dropEffect = 'copy'
    }
  }, { signal })
  root.addEventListener('drop', onDrop, { signal })

  function resize() {
    const { x, y, width, height } = root.getBoundingClientRect()
    cv.viewport = { x, y, width, height }
    cv.size = { width: root.clientWidth, height: root.clientHeight }
    cv.fitIfNew()
    cv.changed()
  }
  const observer = new ResizeObserver(resize)
  observer.observe(root)
  resize()
  const offs = [session, tab, prefs, agentAppearance, viewFrames].map(source => source.subscribe(invalidate))
  offs.push(cv.subscribe(schedule))
  const clock = window.setInterval(() => {
    for (const k of nodes.keys()) if (scene.data(k).endedAt !== undefined) { invalidate(); break }
  }, 30_000)
  draw()
  return () => {
    owner.abort()
    offs.forEach(off => off())
    clearTimeout(hoverTimer)
    clearInterval(clock)
    if (frame !== undefined) cancelAnimationFrame(frame)
    observer.disconnect()
    noteObserver.disconnect()
    search.el.remove()
    bubble.remove()
    layers.forEach(el => el.remove())
    root.classList.remove('cv-grab')
    root.removeAttribute('data-canvas-zoom')
    cv.viewport = undefined
    cv.changed()
  }
}
