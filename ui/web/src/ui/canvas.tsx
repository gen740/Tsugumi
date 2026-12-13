import { panelRects } from '../model/viewPanels'
import { viewFrames } from '../model/viewFrames'
import { connectionKey } from '../model/presence'
import { agentAppearance } from '../model/agentAppearance'
import { InlineParamEdit, RevisionEditNotice } from './revisionEdit'
// The canvas of one scope: grid, groups, connections, Cards, sticky notes
// with pan/zoom, selection, wiring and drag & drop.
// Inside a Card in Card, the outer Card's inputs and outputs are drawn as
// bars above and below the inner graph.
import { CSSProperties, Fragment, ReactNode, useCallback, useEffect, useLayoutEffect, useRef, useState } from 'react'
import { app } from '../model/app'
import { HelperBirds } from './helperBirds'
import { WritingPanels } from './writingPanel'
import { Boundary, canvasFor, midPoint, pathToScreen, rectBetween, SceneDrag } from '../model/canvas'
import { CardNodeData, failedStage, markedStages, NEW_PORT, Pt, Rect, snapToGrid, Stage, STAGE_INFO, STAGE_STATUS_LABEL, StageItem } from '../model/canvasKit'
import { measureNote, noteRect } from '../model/noteGeometry'
import { useObserve } from '../model/observable'
import { CANVAS_ONLY, prefs, ShortcutAction, tip } from '../model/prefs'
import { CardKey, key, path, portTypeName } from '../model/documentValues'
import { JunctionPlace } from '../model/junctions'
import { ProjectSession } from '../model/session'
import { definitionIcon, DefinitionTemplate, KIND_LABEL, NOTE_COLORS } from '../model/cardDefinition'
import { runStateStage } from '../model/cardRunState'
import { formatDuration } from '../model/format'
import { Workspace, WorkflowTab } from '../model/workspace'
import { arr, dbl, get, J, JObj, obj, real, str } from '../../shared/json'
import {
  DEFINITION_DRAG, EXTERNAL_DEFINITION_DRAG, EXTERNAL_DRAG, openCard, openWorkflowWindow, runAll, showLog,
} from './actions'
import { BoundaryBarView, CardNodeView, drive, gridStyle, idleText, runText, StageDot, WireLayer } from './cardNode'
import { BatchInvocations } from './batchInvocations'
import { Button, MenuItem, Segmented, Sheet, showMenu, Stepper, TextField, Toggle } from './controls'
import { Icon } from './icons'
import { SECTION_STATUS_LABEL, stageStatusTextColor } from './statusSymbol'
import { Markdown } from './markdown'
import { L } from '../i18n'
import { D } from '../wire/rpc'
import { newCardItems, TemplatePicker, type TemplatePlacement } from './cardTemplates'

const noteColor = (id: J | string | undefined) => {
  const c = typeof id === 'string' ? id : str(id as J | undefined)
  return `var(--note-${c && NOTE_COLORS.some((n) => n.id === c) ? c : 'yellow'})`
}
const tint = (color: string, opacity: number) => `color-mix(in srgb, ${color} ${Math.round(opacity * 100)}%, transparent)`

type HoverTarget = { kind: 'card'; k: CardKey } | { kind: 'wire'; i: number }
const sameTarget = (a?: HoverTarget, b?: HoverTarget) =>
  a === b || (!!a && !!b && a.kind === b.kind && (a.kind === 'card' ? a.k === (b as { k: CardKey }).k : a.i === (b as { i: number }).i))

/** Places a view drawn at screen scale with its top-left corner on whole device pixels. */
function placed(p: Pt, w: number, h: number, extra?: CSSProperties): CSSProperties {
  const px = window.devicePixelRatio || 1
  return { position: 'absolute', left: Math.round(p.x * px) / px, top: Math.round(p.y * px) / px, width: w, height: h, ...extra }
}

const isTyping = (t: EventTarget | null) => !!(t as HTMLElement | null)?.closest?.('input, textarea, select, [contenteditable="true"]')

/** A start Card's button: runs the workflow from it, and stops the run while
 *  one is on. The root start Card's is what ⌘R does, and the guide's "run". */
function startButton(session: ProjectSession, k: CardKey, trigger: boolean) {
  if (!trigger || k.includes('/')) return {}
  const run = L('ここから Workflow を実行')
  const stop = session.runActive
  return {
    rootStart: true,
    start: {
      stop,
      enabled: stop ? session.canStopRun : session.connected,
      help: stop ? tip(L('Workflow の実行を停止（チャットの回答停止とは別の操作です）'), 'stop') : tip(run, 'run'),
    },
    onRun: () => runAll(session),
    onStop: () => void session.cancelRun(),
  }
}

// ---- The canvas ---------------------------------------------------------------------

export function GraphCanvas({ workspace, session, tab }: { workspace: Workspace; session: ProjectSession; tab: WorkflowTab }) {
  const cv = canvasFor(session, tab)
  const noteMeasured = useCallback(() => cv.changed(), [cv])
  useObserve(session, tab, cv, prefs, agentAppearance, viewFrames)
  const root = useRef<HTMLDivElement>(null)
  const [templatePlacement, setTemplatePlacement] = useState<TemplatePlacement>()
  const [cardDrag, setCardDrag] = useState<SceneDrag['cards']>()
  const [boundaryDrag, setBoundaryDrag] = useState<SceneDrag['boundary']>()
  const [junctionDrag, setJunctionDrag] = useState<SceneDrag['junction']>()
  /** A wire being drawn from a port: from an output (to an input), or from an input back to an output. */
  const [pending, setPending] = useState<{ from: [CardKey, string]; fromOutput: boolean; point: Pt }>()
  const [marquee, setMarquee] = useState<Rect>()
  const [panning, setPanning] = useState(false)
  const [noteDrag, setNoteDrag] = useState<{ id: string; dx: number; dy: number }>()
  const [hover, setHover] = useState<HoverTarget>()
  const [hoverAt, setHoverAt] = useState<Pt>({ x: 0, y: 0 })
  const [bubbleSize, setBubbleSize] = useState({ width: 300, height: 120 })
  const [spaceHeld, setSpaceHeld] = useState(false)
  const wanted = useRef<HoverTarget>()
  const hoverTimer = useRef<ReturnType<typeof setTimeout>>()
  const pointer = useRef<Pt>({ x: 0, y: 0 })
  const bubble = useRef<HTMLDivElement>(null)
  /** The details shown take the pointer (they have a link to click). */
  const bubbleTakes = useRef(false)
  const findField = useRef<HTMLInputElement & HTMLTextAreaElement>(null)

  const [, cueFrame] = useState(0)
  const saveStep = session.presence.step
  useEffect(() => {
    if (!saveStep) return
    let id = requestAnimationFrame(function frame() {
      cueFrame(n => n + 1)
      if (session.presence.progress(Date.now() / 1000) !== undefined) id = requestAnimationFrame(frame)
    })
    return () => cancelAnimationFrame(id)
  }, [saveStep, session])
  const saveProgress = agentAppearance.animateWork && !prefs.tsugumiStill ? session.presence.progress(Date.now() / 1000) : undefined
  const scene = cv.scene({ cards: cardDrag, boundary: boundaryDrag, junction: junctionDrag })
  const cam = cv.camera
  const z = cam.zoom
  const scope = tab.scope
  const interacting = !!(cardDrag || pending || marquee || panning || boundaryDrag || noteDrag || junctionDrag)
  const screen = (w: Pt) => cv.screen(w)
  const local = (e: { clientX: number; clientY: number }): Pt => {
    const r = root.current?.getBoundingClientRect()
    return { x: e.clientX - (r?.left ?? 0), y: e.clientY - (r?.top ?? 0) }
  }
  const focus = () => root.current?.focus({ preventScroll: true })

  // Size, and the whole flow for a scope shown for the first time (no saved camera).
  useLayoutEffect(() => {
    const el = root.current
    if (!el) return
    const update = () => {
      const { x, y, width, height } = el.getBoundingClientRect()
      cv.viewport = { x, y, width, height }
      cv.size = { width: el.clientWidth, height: el.clientHeight }
      cv.fitIfNew()
      cv.changed()
    }
    const o = new ResizeObserver(update)
    o.observe(el)
    update()
    return () => {
      o.disconnect()
      cv.viewport = undefined
      cv.changed()
    }
  }, [cv])
  useEffect(() => cv.fitIfNew(), [cv, scene.cardKeys.length, scope.join('/')])

  // Wheel: zoom around the pointer (mouse wheel, pinch, ⌘-scroll); trackpad scroll pans.
  useEffect(() => {
    const el = root.current
    if (!el) return
    const onWheel = (e: WheelEvent) => {
      if ((e.target as HTMLElement).closest('.cv-find, .cv-draft-edit')) return
      e.preventDefault()
      clearHover()
      const r = el.getBoundingClientRect()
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
    el.addEventListener('wheel', onWheel, { passive: false })
    return () => el.removeEventListener('wheel', onWheel)
  }, [cv])

  useEffect(() => {
    if (cv.findText !== undefined) findField.current?.focus()
  }, [cv.findRequest, cv.findText === undefined])

  useLayoutEffect(() => {
    const r = bubble.current?.getBoundingClientRect()
    if (r && (Math.abs(r.width - bubbleSize.width) > 0.5 || Math.abs(r.height - bubbleSize.height) > 0.5)) setBubbleSize({ width: r.width, height: r.height })
  })

  // ---- Hover details ----

  const clearHover = () => {
    clearTimeout(hoverTimer.current)
    wanted.current = undefined
    setHover(undefined)
  }

  const track = (p: Pt) => {
    pointer.current = p
    if (interacting) return clearHover()
    // On the way to details that take the pointer, and inside them, they stay.
    if (hover && bubbleTakes.current) {
      const at = bubblePosition(hoverAt, bubbleSize, cv.size) as { left: number; top: number }
      if (p.x >= at.left - 14 && p.x <= at.left + bubbleSize.width + 14 && p.y >= at.top - 14 && p.y <= at.top + bubbleSize.height + 14) return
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
    if (sameTarget(target, wanted.current)) {
      if (hover) setHoverAt(p)
      return
    }
    clearTimeout(hoverTimer.current)
    wanted.current = target
    if (hover) setHover(undefined)
    if (!target) return
    // A short wait, so moving across the canvas does not flash details.
    hoverTimer.current = setTimeout(() => {
      setHoverAt(pointer.current)
      setHover(target)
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

  const onKeyDown = (e: React.KeyboardEvent) => {
    // Keys typed in a field, or in an editor sheet (a portal of the canvas), are theirs.
    if (isTyping(e.target) || !root.current?.contains(e.target as Node)) return
    if (document.querySelector('.menu-backdrop')) return
    if (e.key === ' ') {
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
    const a = prefs.action(e.nativeEvent, true)
    if (!a || !(CANVAS_ONLY.has(a) || a === 'find' || a === 'showDetails' || a === 'addNote')) return
    e.preventDefault()
    e.stopPropagation()
    canvasAction(a)
  }

  // ---- Pointer gestures ----

  const startPan = (e: React.PointerEvent) => {
    const start = { x: e.clientX, y: e.clientY, cx: cam.x, cy: cam.y }
    clearHover()
    drive(e, 2, (ev) => {
      setPanning(true)
      cv.setCamera({ ...cv.camera, x: start.cx + ev.clientX - start.x, y: start.cy + ev.clientY - start.y }, false)
    }, (_ev, moved) => {
      setPanning(false)
      if (moved) cv.saveView()
    })
  }

  // Middle button, or Space + drag: pan anywhere on the canvas.
  const onPointerDownCapture = (e: React.PointerEvent) => {
    if (e.button === 1 || (e.button === 0 && spaceHeld)) {
      e.preventDefault()
      e.stopPropagation()
      focus()
      startPan(e)
    }
  }

  const onBackgroundDown = (e: React.PointerEvent) => {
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
    const cam0 = { ...cam }
    drive(e, 2, (ev) => {
      setPanning(true)
      cv.setCamera({ ...cv.camera, x: cam0.x + ev.clientX - e.clientX, y: cam0.y + ev.clientY - e.clientY }, false)
    }, (_ev, moved) => {
      setPanning(false)
      if (moved) cv.saveView()
      else backgroundTap(start)
    })
  }

  const onCardDown = (k: CardKey, e: React.PointerEvent) => {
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
  const dragSelection = (e: React.PointerEvent) => {
    const start = { x: e.clientX, y: e.clientY }
    drive(e, 3, (ev) => {
      clearHover()
      setCardDrag({ keys: tab.selection, dx: (ev.clientX - start.x) / z, dy: (ev.clientY - start.y) / z })
    }, (ev, moved) => {
      setCardDrag(undefined)
      if (moved) moveSelection((ev.clientX - start.x) / z, (ev.clientY - start.y) / z)
    })
  }

  const onPortDown = (k: CardKey, port: string, output: boolean, e: React.PointerEvent) => {
    focus()
    if (!session.isEditable) return
    clearHover()
    setPending({ from: [k, port], fromOutput: output, point: local(e) })
    drive(e, 1, (ev) => setPending({ from: [k, port], fromOutput: output, point: local(ev) }), (ev) => {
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
  const onBoundaryDown = (input: boolean, origin: Pt, e: React.PointerEvent) => {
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
  const onJunctionDown = (j: JunctionPlace, e: React.PointerEvent) => {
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

  const onDrop = (e: React.DragEvent) => {
    const item = e.dataTransfer.getData('text/plain')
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

  const backgroundMenu = (e: React.MouseEvent) => {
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

  // ---- Layers ----

  const b = scene.boundary
  const wires = scene.wires
  const saveConnections = saveProgress === undefined ? undefined : session.connections(scope)
  const margin = 96
  const visible = scene.visibleCards({
    ...cv.world({ x: -margin, y: -margin }),
    width: cv.size.width > 0 ? (cv.size.width + 2 * margin) / z : 0,
    height: cv.size.height > 0 ? (cv.size.height + 2 * margin) / z : 0,
  }, session.inlineDraft?.card)
  const sel = tab.selection
  const selectedMid = tab.selectedConnection !== undefined ? midPoint(wires.find((w) => w.connection === tab.selectedConnection)?.pts ?? []) : undefined
  const shown: HoverTarget | undefined = hover ?? (cv.details !== undefined && session.instance(cv.details) ? { kind: 'card', k: cv.details } : undefined)
  let bubbleAt = hoverAt
  if (!hover && shown?.kind === 'card') {
    const r = scene.cardRect(shown.k)
    bubbleAt = screen({ x: r.x + r.width, y: r.y })
  }

  return (
    <div ref={root} className={`cv-canvas${spaceHeld || panning ? ' cv-grab' : ''}`} tabIndex={0} aria-label="Canvas" data-canvas-zoom={z}
      onKeyDown={onKeyDown}
      onKeyUp={(e) => e.key === ' ' && setSpaceHeld(false)}
      onBlur={(e) => {
        if (!root.current?.contains(e.relatedTarget as Node)) {
          setSpaceHeld(false)
        }
      }}
      onPointerDownCapture={onPointerDownCapture}
      onPointerMove={(e) => root.current?.contains(e.target as Node) && track(local(e))}
      onPointerLeave={clearHover}
      onDragOver={(e) => {
        if (session.isEditable && e.dataTransfer.types.includes('text/plain')) {
          e.preventDefault()
          e.dataTransfer.dropEffect = 'copy'
        }
      }}
      onDrop={onDrop}>
      {session.inlineDraft && <div style={{ position: 'absolute', top: 12, left: 12, maxWidth: 520, zIndex: 20 }} onPointerDown={e => e.stopPropagation()}>
        <RevisionEditNotice edit={session.inlineDraft.revision} text={() => session.inlineDraft!.content}
          overwrite={() => void session.finishDraftEdit(true)} reload={() => void session.startDraftEdit(session.inlineDraft!.card, session.inlineDraft!.revision)} />
      </div>}
      <div className="cv-bg" style={gridStyle(cam, prefs.showGrid, prefs.gridSize)}
        onPointerDown={onBackgroundDown} onDoubleClick={() => cv.fitAll()} onContextMenu={backgroundMenu} />

      {[...panelRects(scene)].map(([view, panel]) => {
        const card = scene.cardRect(view.card)
        const center = (r: Rect) => screen({ x: r.x + r.width / 2, y: r.y + r.height / 2 })
        const a = center(card), b = center(panel)
        return <svg key={view.session} aria-hidden="true" className="cv-panel-link">
          <line x1={a.x} y1={a.y} x2={b.x} y2={b.y} />
        </svg>
      })}
      {session.groups(scope).map((g) => {
        const id = str(g.get('id'))
        if (!id) return null
        const members = scene.groupMembers(g)
        const r = scene.groupRect(members)
        return (
          <GroupFrameView key={id} session={session} group={g} scope={scope} zoom={z}
            style={placed(screen(r), r.width * z, r.height * z)}
            onPointerDown={(e) => {
              if (e.button !== 0) return
              e.stopPropagation()
              focus()
              const start = { x: e.clientX, y: e.clientY, cx: cam.x, cy: cam.y }
              drive(e, 2, (ev) => {
                setPanning(true)
                cv.setCamera({ ...cv.camera, x: start.cx + ev.clientX - start.x, y: start.cy + ev.clientY - start.y }, false)
              }, (_ev, moved) => {
                setPanning(false)
                if (moved) cv.saveView()
                else {
                  tab.selectedConnection = undefined
                  tab.setSelection(members)
                }
              })
            }}
            onDoubleClick={(e) => {
              e.stopPropagation()
              cv.set('editingGroup', id)
            }}
            onContextMenu={(e) => showMenu(e, [
              { label: L('グループを編集…'), action: () => cv.set('editingGroup', id) },
              { label: L('メンバーを選択'), action: () => tab.setSelection(members) },
              'divider',
              { label: L('グループを解除（Card は残ります）'), action: () => session.ungroup(id) },
            ])} />
        )
      })}

      <WireLayer wires={wires.map((w) => {
        const countLabel = w.count !== undefined ? `×${w.count}` : w.executionList && !w.fork && session.runActive ? '×?' : undefined
        const middle = countLabel ? midPoint(w.pts) : undefined
        const connection = w.connection === undefined ? undefined : saveConnections?.[w.connection]
        const drawProgress = saveProgress !== undefined && connection && saveStep?.wires.has(connectionKey(connection)) ? saveProgress : undefined
        return { d: pathToScreen(w.d, cam), style: w.style, dotted: w.dotted, executionList: w.executionList, drawProgress,
          countLabel, countAt: middle && screen(middle), fork: w.fork && screen(w.fork) }
      })}
        animate={prefs.animateLines && session.runActive} zoom={z} width={cv.size.width} height={cv.size.height} />

      {saveProgress !== undefined && <svg className="cv-wires" width={cv.size.width} height={cv.size.height} aria-hidden>
        {scene.cardKeys.filter(k => saveStep?.cards.has(path(k).at(-1)!) && path(k).length === 1).map(k => {
          const r = scene.cardRect(k), p = screen(r)
          return <rect key={k} x={p.x - 2} y={p.y - 2} width={r.width * z + 4} height={r.height * z + 4}
            rx={10} fill="none" stroke="var(--green)" strokeWidth={3} opacity={Math.sin(Math.PI * saveProgress)} />
        })}
      </svg>}

      {b && <BoundaryBars b={b} zoom={z} screen={screen} drag={boundaryDrag} cardTitle={k => session.displayName(k)} onDown={onBoundaryDown} />}

      {scene.junctions.map((j) => {
        // An output port's mark and a ring that parts it from the wires running through,
        // in its wires' colour, with an output port's hit area.
        const p = screen(j.at), d = Math.max(6, 8 * z) + 4, hit = Math.max(16, 18 * z)
        const lit = scene.junctionLit(j)
        return <div key={`${j.card}\0${j.port}`} className={`cv-junction${lit ? ' lit' : ''}`} role="img" aria-label={L('分岐点')} title={L('分岐点（見た目だけ。ドラッグで動かせます）')}
          data-junction={`${j.card}.${j.port}`} style={{ left: p.x, top: p.y, width: d, height: d, ['--hit' as string]: `${Math.min(0, (d - hit) / 2)}px` }}
          onPointerDown={(e) => onJunctionDown(j, e)}
          onContextMenu={(e) => showMenu(e, [{ label: L('分岐点を外す'), disabled: !session.isEditable, action: () => session.setJunction(j.card, j.port, undefined) }])} />
      })}

      {visible.map((k) => {
        const data = scene.data(k)
        const g = scene.geometry(k)
        const { width, height } = g.size
        const batch = session.executionBatch(k)
        const origin = screen(scene.origin(k))
        return (
          <Fragment key={k}>
          <CardNodeView data={data} zoom={z} selected={sel.has(k)} guide={'card:' + k}
            style={placed(origin, width * z, height * z, data.draftEditing ? { zIndex: 1 } : undefined)}
            onPortDown={session.isEditable ? (port, output, e) => onPortDown(k, port, output, e) : undefined}
            draftEdit={session.inlineDraft?.card === k ? {
              draft: session.inlineDraft,
              onChange: (change) => { if (session.inlineDraft?.card === k) session.setDraftEdit(change) },
              onDone: (byKey) => {
                if (session.inlineDraft?.card !== k) return
                finishDraftEdit()
                if (byKey) focus()
              },
            } : undefined}
            onStageTap={(st) => showLog(workspace, k, st, session.cardStates.get(k)?.invocation, session.currentRunId)}
            {...startButton(session, k, data.kind === 'trigger')}
            onComments={() => app.openWindow(session, { kind: 'card', card: k, category: 'notes' })}
            onPointerDown={(e) => onCardDown(k, e)}
            onDoubleClick={(e) => {
              e.stopPropagation()
              openCard(session, k, tab)
            }}
            onContextMenu={(e) => showMenu(e, [...cardMenu(workspace, session, tab, k, () => cv.groupSelection()),
              { label: L('付箋を追加'), action: () => {
                const r = scene.cardRect(k)
                cv.addNote({ x: r.x + r.width + 20, y: r.y }, path(k).at(-1))
              } }])} />
          {batch?.executionList && <div style={{ position: 'absolute', left: origin.x + g.outlineRect.x * z + g.outlineRect.width * z - 4, top: origin.y + g.outlineRect.y * z - 9 }}>
            <BatchInvocations key={session.currentRunId} session={session} card={k} batch={batch} onLog={(invocation) => showLog(workspace, k, undefined, invocation, session.currentRunId)}
              onHistory={() => app.openWindow(session, { kind: 'card', card: k, category: 'executions' })} />
          </div>}
          </Fragment>
        )
      })}

      {session.notes(scope).map((n) => {
        const id = str(get(n, 'id'))
        if (!id) return null
        const r = noteRect(n)
        const d = noteDrag?.id === id ? noteDrag : cardDrag && tab.selectedNotes.has(id) ? { dx: cardDrag.dx * z, dy: cardDrag.dy * z } : undefined
        const p = screen(r)
        return (
          <StickyNoteView key={id} note={n} zoom={z} onMeasure={noteMeasured} selected={tab.selectedNotes.has(id)}
            style={placed({ x: p.x + (d?.dx ?? 0), y: p.y + (d?.dy ?? 0) }, r.width * z, r.height * z)}
            onResize={(dx, dy) => session.updateNote(id, (v) => {
              v.set('width', real(Math.round(Math.max(120, r.width + dx / z))))
              if (Math.abs(dy / z) >= 0.5) v.set('height', real(Math.round(Math.max(60, r.height + dy / z))))
            })}
            onPointerDown={(e) => {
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
            }}
            onDoubleClick={(e) => {
              e.stopPropagation()
              cv.set('editingNote', id)
            }}
            onContextMenu={(e) => {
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
            }} />
        )
      })}

      <WritingPanels writers={app.chat(session).writers} team={app.chat(session).team} known={(k) => scene.cardKeys.includes(k)} rect={(k) => scene.outlineRect(k)}
        obstacles={() => scene.cardKeys.map((k) => scene.cardRect(k))}
        screen={screen} zoom={z} size={cv.size} />
      <HelperBirds chat={app.chat(session)} known={(k) => scene.cardKeys.includes(k)} rect={(k) => scene.outlineRect(k)} screen={screen} zoom={z} size={cv.size} />

      {pending && (() => {
        const a = screen(scene.portWorld(pending.from[0], pending.from[1], pending.fromOutput))
        return (
          <svg className="cv-wires" width={cv.size.width} height={cv.size.height} aria-hidden>
            <path d={`M${a.x},${a.y}L${pending.point.x},${pending.point.y}`} fill="none" stroke="var(--accent)" strokeWidth={2} strokeDasharray="6 4" />
          </svg>
        )
      })()}

      {marquee && <div className="cv-marquee" style={placed(marquee, marquee.width, marquee.height)} />}

      {selectedMid && tab.selectedConnection !== undefined && (() => {
        const m = screen(selectedMid)
        const i = tab.selectedConnection
        return (
          <div className="cv-cut" style={{ left: m.x, top: m.y }} onPointerDown={(e) => e.stopPropagation()}>
            <Button kind="prominent" small icon="scissors" disabled={!session.isEditable}
              onClick={() => {
                if (!session.isEditable) return
                session.removeConnection(i, scope)
                tab.selectedConnection = undefined
                tab.changed()
              }}>{L('切断')}</Button>
          </div>
        )
      })()}

      {shown && !interacting && (() => {
        const content = hoverContent(session, scope, shown, workspace)
        bubbleTakes.current = !!content.openLog
        return (
          <div ref={bubble} className={`cv-bubble-host${content.openLog ? ' takes' : ''}`} style={bubblePosition(bubbleAt, bubbleSize, cv.size)}
            onPointerDown={(e) => e.stopPropagation()} onDoubleClick={(e) => e.stopPropagation()}>
            <HoverBubble content={content} />
          </div>
        )
      })()}

      {cv.findText !== undefined && (
        <FindBox session={session} keys={scene.cardKeys} text={cv.findText} field={findField}
          onChange={(t) => cv.set('findText', t)}
          onClose={() => {
            cv.set('findText', undefined)
            focus()
          }}
          onPick={(k) => {
            tab.setSelection([k])
            cv.set('findText', undefined)
            cv.reveal(k)
            focus()
          }} />
      )}

      {cv.editingNote && session.note(cv.editingNote) && (
        <NoteEditor session={session} noteId={cv.editingNote} onClose={() => cv.set('editingNote', undefined)} />
      )}
      {cv.editingGroup && session.groups(scope).some((g) => str(g.get('id')) === cv.editingGroup) && (
        <GroupEditor session={session} scope={scope} groupId={cv.editingGroup} onClose={() => cv.set('editingGroup', undefined)} />
      )}
      {templatePlacement && <TemplatePicker session={session} placement={templatePlacement} onClose={() => setTemplatePlacement(undefined)} />}
    </div>
  )
}


/** Right below the pointer (its top-left corner just past it), flipped to the
 *  other side where the canvas ends, and kept inside the canvas. */
function bubblePosition(at: Pt, size: { width: number; height: number }, view: { width: number; height: number }): CSSProperties {
  const gap = 14
  let left = at.x + gap
  if (left + size.width > view.width - 6) left = at.x - gap - size.width
  let top = at.y + gap
  if (top + size.height > view.height - 6) top = at.y - gap - size.height
  left = Math.min(Math.max(6, left), Math.max(6, view.width - size.width - 6))
  top = Math.min(Math.max(6, top), Math.max(6, view.height - size.height - 6))
  return { left, top }
}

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

// ---- Card in Card boundary ------------------------------------------------------------------

function BoundaryBars({ b, zoom, screen, drag, cardTitle, onDown }: {
  b: Boundary; zoom: number; screen: (p: Pt) => Pt; drag?: SceneDrag['boundary']; cardTitle: (card: CardKey) => string; onDown: (input: boolean, origin: Pt, e: React.PointerEvent) => void
}) {
  /** A bar's position without the drag in progress. */
  const undragged = (r: Rect, input: boolean): Pt => (drag && drag.input === input ? { x: r.x - drag.dx, y: r.y - drag.dy } : { x: r.x, y: r.y })
  return (
    <>
      {([[b.top, b.inputs, true], [b.bottom, b.outputs, false]] as const).map(([rect, ports, input]) => (
        <BoundaryBarView key={input ? 'in' : 'out'} title={input ? L('この Card の入力') : L('この Card の出力')} ports={ports} input={input} zoom={zoom} rect={rect}
          style={placed(screen(rect), rect.width * zoom, rect.height * zoom)} cardTitle={cardTitle}
          onPointerDown={(e) => onDown(input, undragged(rect, input), e)} />
      ))}
    </>
  )
}

// ---- Groups and notes ------------------------------------------------------------

type ItemEvents = {
  style: CSSProperties
  onPointerDown?: (e: React.PointerEvent) => void
  onDoubleClick?: (e: React.MouseEvent) => void
  onContextMenu?: (e: React.MouseEvent) => void
}

/** Visual grouping frame drawn behind its Cards. */
function GroupFrameView({ session, group, scope, zoom: z, ...ev }: { session: ProjectSession; group: JObj; scope: string[]; zoom: number } & ItemEvents) {
  const color = noteColor(group.get('color'))
  const outputs = (arr(group.get('outputs')) ?? []).flatMap((o) => {
    const c = str(get(o, 'card')), p = str(get(o, 'port'))
    return c && p ? [`${session.displayName(key([...scope, c]))}.${p}`] : []
  })
  const name = str(group.get('name'))
  return (
    <div className="cv-group" {...ev} aria-label={L('グループ {0}', name ?? '')}
      style={{ ...ev.style, borderRadius: 12 * z, background: tint(color, 0.07), borderColor: tint(color, 0.5) }}>
      <div className="cv-group-title" style={{ color, gap: 6 * z, padding: `${5 * z}px ${10 * z}px 0` }}>
        <Icon name="rectangle.3.group" size={10 * z} />
        <span style={{ fontSize: 12 * z, fontWeight: 600 }}>{name ?? L('グループ')}</span>
      </div>
      {outputs.length > 0 && (
        <div className="cv-group-outputs" style={{ gap: 2 * z, padding: 6 * z }} title={L('グループの公開出力')}>
          {outputs.map((o) => (
            <span key={o} className="cv-group-output" style={{ color, fontSize: 10 * z, padding: `${2 * z}px ${6 * z}px`, background: tint(color, 0.15), gap: 3 * z }}>
              <Icon name="arrow.right.circle" size={10 * z} />{o}
            </span>
          ))}
        </div>
      )}
    </div>
  )
}

const noteFontSize = (n: J | undefined) => dbl(get(n, 'fontSize')) ?? 13

/** Markdown sticky note; it does not take part in runs. Its text size is its own (`fontSize` in layout.bin). */
function StickyNoteView({ note, zoom: z, selected, onResize, onMeasure, ...ev }: { note: J; zoom: number; onMeasure: () => void; selected: boolean; onResize: (dx: number, dy: number) => void } & ItemEvents) {
  const body = useRef<HTMLDivElement>(null)
  useLayoutEffect(() => {
    const el = body.current
    if (!el) return
    const update = () => {
      if (measureNote(note, el.offsetHeight + 22)) onMeasure()
    }
    update()
    const observer = new ResizeObserver(update)
    observer.observe(el)
    return () => observer.disconnect()
  }, [note, onMeasure])
  const color = noteColor(get(note, 'color'))
  return (
    <div className={`cv-note${selected ? ' selected' : ''}`} {...ev} title={L('ダブルクリックで編集')}
      style={{ ...ev.style, borderRadius: 6 * z, borderWidth: 0, boxShadow: `inset 0 0 0 ${z}px ${tint(color, 0.5)}${selected ? ', 0 0 0 2px var(--accent)' : ''}`, background: tint(color, 0.28) }}>
      <div ref={body} className="cv-note-text" style={{ position: 'absolute', left: 11 * z, top: 11 * z,
        width: Math.max(1, noteRect(note).width - 22), height: 'auto', fontSize: noteFontSize(note),
        transformOrigin: 'top left', transform: `scale(${z})` }}><Markdown text={str(get(note, 'text')) ?? ''} /></div>
      <ResizeHandle onEnd={onResize} />
    </div>
  )
}

function ResizeHandle({ onEnd }: { onEnd: (dx: number, dy: number) => void }) {
  const [live, setLive] = useState({ x: 0, y: 0 })
  return (
    <span className="cv-resize secondary" title={L('ドラッグしてサイズ変更')} style={{ transform: `translate(${live.x}px, ${live.y}px)` }}
      onDoubleClick={(e) => e.stopPropagation()}
      onPointerDown={(e) => {
        if (e.button !== 0) return
        e.stopPropagation()
        const sx = e.clientX, sy = e.clientY
        drive(e, 1, (ev) => setLive({ x: ev.clientX - sx, y: ev.clientY - sy }), (ev, moved) => {
          setLive({ x: 0, y: 0 })
          if (moved) onEnd(ev.clientX - sx, ev.clientY - sy)
        })
      }}>
      <Icon name="arrow.down.right.and.arrow.up.left" size={8} />
    </span>
  )
}

// ---- Hover details -------------------------------------------------------------------------

export interface BubbleContent {
  title: string
  subtitle: string
  symbol: string
  description?: string
  recording?: CardNodeData['recordingSurface']
  lines?: string[]
  /** A Card's stages with their state and time. */
  stages?: StageItem[]
  facts?: string[]
  status?: string
  statusColor?: string
  problems?: string[]
  warnings?: string[]
  /** What the failed invocation said, whole. */
  failure?: string
  /** Opens the log where the invocation failed. */
  openLog?: () => void
}

/** What a Card's face leaves out: its description, its stages with their
 *  times, its run and the whole failure with a way to the log. */
export function cardHoverContent(d: CardNodeData, details: ReturnType<ProjectSession['cardDetails']>, runId?: string, openLog?: () => void): BubbleContent {
  let status = runText(d) ?? idleText(d)
  if (runId && d.invocation > 0n) status += L('（Run {0} の中でこの Card の {1} 回目の実行）', runId.slice(0, 8), d.invocation)
  // Where it runs, what it waits for, and whether it is working.
  const facts: string[] = []
  if (d.worker) facts.push(L('{0}: {1}', L('実行サービス'), d.worker))
  if (d.activityDetail) facts.push(d.activityDetail)
  if (d.liveness) facts.push(d.liveness)
  const failed = d.state === D.CardState.failed || d.state === D.CardState.blocked
  return {
    title: d.title, subtitle: KIND_LABEL[d.kind], symbol: d.symbol ?? 'xmark.octagon', ...details, status,
    recording: ['draft', 'invalid', 'subgraph'].includes(d.kind) ? undefined : d.recordingSurface ?? 'normal',
    statusColor: failed ? 'var(--stage-failed)' : undefined,
    stages: d.invocation > 0n && d.stage ? markedStages(d.stage, d.state).items : undefined, facts,
    problems: d.errors, warnings: d.warnings, failure: failed ? d.failure : undefined,
    openLog: failed ? openLog : undefined,
  }
}

export function hoverContent(session: ProjectSession, scope: string[], t: HoverTarget, workspace?: Workspace): BubbleContent {
  if (t.kind === 'card') {
    const k = t.k
    const d = session.nodeData(k)
    const st = session.cardStates.get(k)
    const stage: Stage = failedStage(d.stage)?.stage ?? (st ? runStateStage(st) : undefined) ?? Stage.execute
    return cardHoverContent(d, session.cardDetails(k), session.currentRunId,
      workspace ? () => showLog(workspace, k, stage, st?.invocation, session.currentRunId) : undefined)
  }
  const symbol = 'point.topleft.down.to.point.bottomright.curvepath'
  const c = session.connections(scope)[t.i]
  const fc = str(get(c, 'from', 'card')), tc = str(get(c, 'to', 'card'))
  const fp = str(get(c, 'from', 'port')), tp = str(get(c, 'to', 'port'))
  if (!fc || !tc) return { title: L('接続'), subtitle: '', symbol }
  const fk = key([...scope, fc]), tk = key([...scope, tc])
  const out = session.resolution.get(fk)?.outputs.find((p) => p.name === fp)
  const inp = session.resolution.get(tk)?.inputs.find((p) => p.name === tp)
  const label = (card: CardKey, port?: string) => session.displayName(card) + (port === undefined ? '' : `.${port}`)
  const lines = [`${label(fk, fp)}  →  ${label(tk, tp)}`]
  lines.push(L('型: ') + (portTypeName(out) ?? portTypeName(inp) ?? L('未解決')))
  let status = L('この Run ではまだ値が通っていません')
  const st = session.cardStates.get(fk)
  const id = session.currentRunId
  const batch = fp === undefined ? undefined : session.executionWire(fk, fp)
  if (batch?.executionList) status = batch.count === undefined ? L('実行リスト（件数未確定）') : L('実行リスト') + ` ×${batch.count}`
  else if (st && fp !== undefined && st.sentInRun.has(fp) && id) status = L('Run {0} で値が通りました（送信元の最新は実行 #{1}）', id.slice(0, 8), st.invocation)
  return { title: L('接続'), subtitle: '', symbol, lines, status }
}

/** Details shown near the pointer over a Card or a wire. */
export function HoverBubble({ content }: { content: BubbleContent }) {
  return (
    <div className="cv-bubble material">
      <div className="row gap6" style={{ alignItems: 'center' }}>
        <Icon name={content.symbol} className="secondary" />
        <span className="cv-ellipsis" style={{ fontWeight: 600, fontSize: 12 }}>{content.title}</span>
        {content.subtitle && <span className="caption secondary nowrap">{content.subtitle}</span>}
      </div>
      {content.description && <div className="caption wrap-pre">{content.description}</div>}
      {content.recording && (
        <div className="cv-bubble-recording caption">
          <span>{L('入出力保存')}</span><strong>{content.recording === 'normal' ? L('オフ') : L('オン')}</strong>
          {content.recording === 'unrecordedUpstream' && <span className="cv-bubble-upstream">{L('上流オフ')}</span>}
        </div>
      )}
      {content.lines?.map((l, i) => <div key={i} className="caption wrap-pre">{l}</div>)}
      {!!content.stages?.length && (
        <div className="cv-bubble-stages">
          {content.stages.map((item) => (
            <div key={item.stage} className="caption cv-bubble-stage">
              <StageDot status={item.status} size={9} waiting={item.waiting} />
              <span>{STAGE_INFO[item.stage].label}</span>
              <span className="secondary cv-ellipsis" style={{ color: stageStatusTextColor(item.status) }}>{item.waiting && item.status === 'running'
                ? SECTION_STATUS_LABEL.waiting : STAGE_STATUS_LABEL[item.status]}</span>
              <span className="secondary mono-digits" style={{ marginLeft: 'auto' }}>{item.seconds !== undefined ? formatDuration(item.seconds) : '—'}</span>
            </div>
          ))}
        </div>
      )}
      {content.facts?.map((l, i) => <div key={'f' + i} className="caption secondary">{l}</div>)}
      {content.status && <div className="caption secondary" style={{ color: content.statusColor }}>{content.status}</div>}
      {content.problems?.map((p, i) => (
        <div key={'p' + i} className="caption cv-issue" style={{ color: 'var(--stage-failed)' }}><Icon name="xmark.octagon" size={11} /><span className="clamp3">{p}</span></div>
      ))}
      {content.warnings?.map((p, i) => (
        <div key={'w' + i} className="caption cv-issue" style={{ color: 'var(--orange)' }}><Icon name="exclamationmark.triangle" size={11} /><span className="clamp3">{p}</span></div>
      ))}
      {content.failure && <div className="caption mono wrap-pre cv-bubble-failure" style={{ color: 'var(--stage-failed)' }}>{content.failure}</div>}
      {content.openLog && <button type="button" className="cv-bubble-link caption" onClick={content.openLog}>{L('ログの該当箇所を開く')}</button>}
    </div>
  )
}

// ---- Card search (⌘F) -------------------------------------------------------------------------

function FindBox({ session, keys, text, field, onChange, onClose, onPick }: {
  session: ProjectSession; keys: CardKey[]; text: string; field: React.RefObject<HTMLInputElement & HTMLTextAreaElement>
  onChange: (t: string) => void; onClose: () => void; onPick: (k: CardKey) => void
}) {
  const q = text.trim().toLowerCase()
  const matches = q ? keys.filter((k) => session.displayName(k).toLowerCase().includes(q) || k.toLowerCase().includes(q)
    || (session.cardDescription(k) ?? '').toLowerCase().includes(q)) : []
  return (
    <div className="cv-find material" onPointerDown={(e) => e.stopPropagation()} onDoubleClick={(e) => e.stopPropagation()}>
      <div className="row gap6" style={{ alignItems: 'center' }}>
        <Icon name="magnifyingglass" className="secondary" />
        <input ref={field} className="cv-find-field" value={text} placeholder={L('Card を検索（名前・説明）')} spellCheck={false}
          onChange={(e) => onChange(e.target.value)}
          onKeyDown={(e) => {
            e.stopPropagation()
            if (e.key === 'Enter' && !e.nativeEvent.isComposing && matches[0]) onPick(matches[0])
            if (e.key === 'Escape') onClose()
          }} />
        <button type="button" className="cv-icon-button secondary" aria-label={L('閉じる')} onClick={onClose}><Icon name="xmark.circle.fill" /></button>
      </div>
      {matches.slice(0, 8).map((k) => (
        <button key={k} type="button" className="cv-find-item" onClick={() => onPick(k)}>
          <Icon name={definitionIcon(session.cardDefinition(k))} />
          <span className="flex1 cv-ellipsis" style={{ textAlign: 'left' }}>{session.displayName(k)}</span>
          <span className="caption secondary">{KIND_LABEL[session.kind(k)]}</span>
        </button>
      ))}
      {q !== '' && !matches.length && <div className="caption secondary">{L('見つかりません')}</div>}
    </div>
  )
}

// ---- Editors -------------------------------------------------------------------------------

function ColorPicker({ value, onChange }: { value: string; onChange: (c: string) => void }) {
  return (
    <div className="row gap8" style={{ alignItems: 'center' }}>
      <span>{L('色')}</span>
      <Segmented value={value} options={NOTE_COLORS.map((c) => ({ value: c.id, label: c.label }))} onChange={onChange} />
    </div>
  )
}

function EditorButtons({ remove, removeLabel, onClose }: { remove: () => void; removeLabel: string; onClose: () => void }) {
  return (
    <div className="row gap8" style={{ alignItems: 'center' }}>
      <Button kind="destructive" onClick={() => { remove(); onClose() }}>{removeLabel}</Button>
      <span className="flex1" />
      <Button onClick={onClose}>{L('キャンセル')}</Button>
      <Button kind="prominent" type="submit">{L('適用')}</Button>
    </div>
  )
}

function EditorSheet({ title, width, onClose, onApply, children }: { title: string; width: number; onClose: () => void; onApply: () => Promise<boolean>; children: ReactNode }) {
  return (
    <Sheet onClose={onClose} width={width}>
      <form className="sheet-body" onSubmit={(e) => { e.preventDefault(); void onApply().then(ok => { if (ok) onClose() }) }}
        onKeyDown={(e) => {
          if (e.key === 'Enter' && (e.metaKey || e.ctrlKey)) {
            e.preventDefault()
            void onApply().then(ok => { if (ok) onClose() })
          }
        }}>
        <div className="title2">{title}</div>
        {children}
      </form>
    </Sheet>
  )
}

/** Edits a sticky note: Markdown text, color, size. */
function NoteEditor({ session, noteId, onClose }: { session: ProjectSession; noteId: string; onClose: () => void }) {
  const [init] = useState(() => session.note(noteId))
  const [text, setText] = useState(str(get(init, 'text')) ?? '')
  const [color, setColor] = useState(str(get(init, 'color')) ?? 'yellow')
  const [width, setWidth] = useState(dbl(get(init, 'width')) ?? 240)
  const [height, setHeight] = useState(dbl(get(init, 'height')) ?? 120)
  const [fontSize, setFontSize] = useState(dbl(get(init, 'fontSize')) ?? 13)
  const value = () => JSON.stringify([text, color, width, height, fontSize])
  const [edit] = useState(() => { const e = new InlineParamEdit(); e.beginField(value(), session, (session.projectPrefix(session.scopeHolding('notes', noteId) ?? []) ?? '') + 'layout.bin', ['notes', obj([['id', noteId]])], init); return e })
  const reload = () => {
    const n = session.note(noteId)
    const t = str(get(n, 'text')) ?? '', c = str(get(n, 'color')) ?? 'yellow', w = dbl(get(n, 'width')) ?? 240, h = dbl(get(n, 'height')) ?? 120, f = dbl(get(n, 'fontSize')) ?? 13
    setText(t); setColor(c); setWidth(w); setHeight(h); setFontSize(f)
    edit.beginField(JSON.stringify([t, c, w, h, f]), session, (session.projectPrefix(session.scopeHolding('notes', noteId) ?? []) ?? '') + 'layout.bin', ['notes', obj([['id', noteId]])], n)
  }
  const apply = (overwrite = false) => edit.commitField(session, value(), overwrite, n => {
    if (!(n instanceof JObj)) return n
    n.set('text', text)
    n.set('color', color)
    n.set('width', real(width))
    n.set('height', real(height))
    n.set('fontSize', fontSize === 13 ? undefined : real(fontSize))
    return n
  })
  return (
    <EditorSheet title={L('付箋を編集')} width={560} onClose={onClose} onApply={() => apply()}>
      <RevisionEditNotice edit={edit} text={value} overwrite={() => void apply(true).then(ok => { if (ok) onClose() })} reload={reload} />
      <div className="row gap8" style={{ height: 220 }}>
        <TextField multiline mono value={text} onChange={setText} autoFocus style={{ flex: 1, minWidth: 220, height: '100%', resize: 'none', fontSize: 13 }} />
        <div className="cv-note-preview" style={{ background: tint(noteColor(color), 0.2), fontSize: fontSize }}><Markdown text={text} /></div>
      </div>
      <div className="caption secondary">{L('Markdown（見出し・太字・リスト・表・コード）と数式（$…$、$$…$$）を使えます。付箋は実行には参加しません。')}</div>
      <Stepper label={L('文字の大きさ {0}', Math.round(fontSize))} value={fontSize} onChange={setFontSize} min={8} max={48} step={1} />
      <ColorPicker value={color} onChange={setColor} />
      <div className="row gap16">
        <Stepper label={L('幅 {0}', Math.round(width))} value={width} onChange={setWidth} min={120} max={800} step={20} />
        <Stepper label={L('高さ {0}', Math.round(height))} value={height} onChange={setHeight} min={60} max={600} step={20} />
      </div>
      <EditorButtons removeLabel={L('削除')} remove={() => session.removeNote(noteId)} onClose={onClose} />
    </EditorSheet>
  )
}

/** Edits a group: name, members and the outputs shown on the frame. */
function GroupEditor({ session, scope, groupId, onClose }: { session: ProjectSession; scope: string[]; groupId: string; onClose: () => void }) {
  const [init] = useState(() => session.groups(scope).find((g) => str(g.get('id')) === groupId))
  const [name, setName] = useState(str(init?.get('name')) ?? '')
  const [color, setColor] = useState(str(init?.get('color')) ?? 'blue')
  const [members, setMembers] = useState(() => new Set((arr(init?.get('cards')) ?? []).map((c) => str(c)).filter((x): x is string => !!x)))
  const [outputs, setOutputs] = useState(() => new Set((arr(init?.get('outputs')) ?? []).flatMap((o) => {
    const c = str(get(o, 'card')), p = str(get(o, 'port'))
    return c && p ? [`${c}\t${p}`] : []
  })))
  const ids = session.cards(scope).map((c) => str(get(c, 'id'))).filter((x): x is string => !!x)
  const flip = (s: Set<string>, v: string, on: boolean) => {
    const n = new Set(s)
    if (on) n.add(v)
    else n.delete(v)
    return n
  }
  const value = () => JSON.stringify([name, color, [...members].sort(), [...outputs].sort()])
  const [edit] = useState(() => { const e = new InlineParamEdit(); e.beginField(value(), session, (session.projectPrefix(scope) ?? '') + 'layout.bin', ['groups', obj([['id', groupId]])], init); return e })
  const reload = () => {
    const g = session.groups(scope).find(g => str(g.get('id')) === groupId)
    const n = str(g?.get('name')) ?? '', c = str(g?.get('color')) ?? 'blue'
    const m = new Set((arr(g?.get('cards')) ?? []).flatMap(c => str(c) ? [str(c)!] : []))
    const o = new Set((arr(g?.get('outputs')) ?? []).flatMap(o => {
      const c = str(get(o, 'card')), p = str(get(o, 'port')); return c && p ? [`${c}\t${p}`] : []
    }))
    setName(n); setColor(c); setMembers(m); setOutputs(o)
    edit.beginField(JSON.stringify([n, c, [...m].sort(), [...o].sort()]), session, (session.projectPrefix(scope) ?? '') + 'layout.bin', ['groups', obj([['id', groupId]])], g)
  }
  const apply = (overwrite = false) => edit.commitField(session, value(), overwrite, g => {
    if (!(g instanceof JObj)) return g
    g.set('name', name)
    g.set('color', color)
    g.set('cards', [...members].sort())
    const outs: J[] = [...outputs].sort().flatMap((t) => {
      const [c, p] = t.split('\t')
      return c && p && members.has(c) ? [obj([['card', c], ['port', p]])] : []
    })
    g.set('outputs', outs.length ? outs : undefined)
    return g
  })
  return (
    <EditorSheet title={L('グループを編集')} width={600} onClose={onClose} onApply={() => apply()}>
      <RevisionEditNotice edit={edit} text={value} overwrite={() => void apply(true).then(ok => { if (ok) onClose() })} reload={reload} />
      <TextField value={name} onChange={setName} placeholder={L('名前')} autoFocus />
      <ColorPicker value={color} onChange={setColor} />
      <div className="row gap12" style={{ height: 240 }}>
        <div className="col flex1">
          <div className="headline">{L('所属する Card')}</div>
          <div className="cv-list">
            {ids.map((id) => (
              <Toggle key={id} kind="checkbox" checked={members.has(id)} label={session.displayName(key([...scope, id]))}
                onChange={(v) => setMembers((m) => flip(m, id, v))} />
            ))}
          </div>
        </div>
        <div className="col flex1">
          <div className="headline">{L('公開する出力')}</div>
          <div className="cv-list">
            {[...members].sort().flatMap((id) => session.ports(key([...scope, id])).outputs.map((p) => {
              const tag = `${id}\t${p}`
              return (
                <Toggle key={tag} kind="checkbox" checked={outputs.has(tag)} label={`${session.displayName(key([...scope, id]))}.${p}`}
                  onChange={(v) => setOutputs((o) => flip(o, tag, v))} />
              )
            }))}
          </div>
        </div>
      </div>
      <div className="caption secondary">{L('グループは見た目のまとまりです。実行順序は変わらず、解除しても Card は残ります。')}</div>
      <EditorButtons removeLabel={L('グループを解除')} remove={() => session.ungroup(groupId)} onClose={onClose} />
    </EditorSheet>
  )
}
