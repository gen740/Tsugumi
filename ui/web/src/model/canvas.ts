import { panelRects } from './viewPanels'
// Camera, scene geometry and canvas-wide actions of one tab (fit all, zoom,
// add note, find, group, Draft), shared by the canvas, its floating
// controls, the menus and the shortcuts.
import { arr, dbl, get, isObj, J, str } from '../../shared/json'
import { D } from '../wire/rpc'
import { branchTrunk, Camera, CardGeometry, CardNodeData, fitCamera, isDraftWire, NEW_PORT, Pt, Rect, union, WireRouter } from './canvasKit'
import { noteRect } from './noteGeometry'
import { Observable } from './observable'
import { ShortcutAction } from './prefs'
import { portTypeName, CardKey, key, path } from './documentValues'
import { JunctionPlace } from './junctions'
import { ProjectSession } from './session'
import { DefinitionTemplate } from './cardDefinition'
import type { WorkflowTab } from './workspace'
import { L } from '../i18n'

export type { Camera }
export { noteRect }

// ---- Scene: where everything of a scope is (world units) ------------------------------

export type WireStyle = 'normal' | 'carried' | 'active' | 'selected'

export interface RoutedWire {
  /** Index in the scope's connections (undefined: boundary wire). */
  connection?: number
  d: string
  fork?: Pt
  pts: Pt[]
  style: WireStyle
  /** An end of it is a Draft: drawn dotted, whatever its style. */
  dotted?: boolean
  executionList?: boolean
  count?: number
}

export interface BoundaryPort {
  name: string
  /** World units, on the bar. */
  point: Pt
  inner?: [CardKey, string]
  recorded?: boolean
  type?: string
}

export interface Boundary {
  top: Rect
  bottom: Rect
  inputs: BoundaryPort[]
  outputs: BoundaryPort[]
}

/** Moves in progress (world units): the scene draws them before they are saved. */
export interface SceneDrag {
  /** The selection on the move: its Cards. */
  cards?: { keys: Set<CardKey>; dx: number; dy: number }
  boundary?: { input: boolean; dx: number; dy: number }
  junction?: { card: CardKey; port: string; dx: number; dy: number }
}

const LIVE = [D.CardState.waiting, D.CardState.ready, D.CardState.preparing, D.CardState.running]

const intersects = (a: Rect, b: Rect) => a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height

const inset = (r: Rect, dx: number, dy: number): Rect => ({ x: r.x + dx, y: r.y + dy, width: r.width - 2 * dx, height: r.height - 2 * dy })
const contains = (r: Rect, p: Pt) => p.x >= r.x && p.x <= r.x + r.width && p.y >= r.y && p.y <= r.y + r.height

/** Everything a canvas draws and hit-tests, computed once per update. */
export class Scene {
  readonly cardKeys: CardKey[]
  private waiting?: Set<string>
  private wiring?: ReturnType<ProjectSession['canvasWiring']>
  private readonly origins = new Map<CardKey, Pt>()
  private readonly lit = new Set<string>()
  private datas = new Map<CardKey, CardNodeData>()
  private geos = new Map<CardKey, CardGeometry>()
  private _boundary?: Boundary | null
  private _wires?: RoutedWire[]
  private _junctions?: JunctionPlace[]

  constructor(readonly session: ProjectSession, readonly scope: string[], readonly selectedConnection?: number, readonly drag: SceneDrag = {}) {
    this.cardKeys = session.cards(scope).map((c) => str(get(c, 'id'))).filter((x): x is string => !!x).map((id) => key([...scope, id]))
  }

  data(k: CardKey): CardNodeData {
    let d = this.datas.get(k)
    if (!d) {
      d = this.session.nodeData(k, {
        waiting: this.waiting ??= this.session.draftWaiting(this.scope),
        wiring: this.wiring ??= this.session.canvasWiring(this.scope),
      })
      this.datas.set(k, d)
    }
    return d
  }

  geometry(k: CardKey): CardGeometry {
    let g = this.geos.get(k)
    if (!g) {
      g = new CardGeometry(this.data(k))
      this.geos.set(k, g)
    }
    return g
  }

  origin(k: CardKey): Pt {
    let p = this.origins.get(k)
    if (!p) {
      p = this.session.placedPosition(k)
      const d = this.drag.cards
      if (d?.keys.has(k)) p = { x: p.x + d.dx, y: p.y + d.dy }
      this.origins.set(k, p)
    }
    return p
  }

  cardRect(k: CardKey): Rect {
    return { ...this.origin(k), ...this.geometry(k).size }
  }

  /** A Card's outline (routing Cards are smaller than their box). */
  outlineRect(k: CardKey): Rect {
    const o = this.origin(k), r = this.geometry(k).outlineRect
    return { x: r.x + o.x, y: r.y + o.y, width: r.width, height: r.height }
  }

  portWorld(k: CardKey, port: string, output: boolean): Pt {
    const o = this.origin(k), p = this.geometry(k).port(port, output)
    return { x: o.x + p.x, y: o.y + p.y }
  }

  /** Keep the full scene for routing and hit tests, but only mount nearby Cards. */
  visibleCards(viewport: Rect, editing?: CardKey): CardKey[] {
    if (viewport.width <= 0 || viewport.height <= 0) return this.cardKeys
    return this.cardKeys.filter(k => k === editing || this.drag.cards?.keys.has(k) || intersects(viewport, this.cardRect(k)))
  }

  /** What a marquee (world units) touches. */
  itemsIn(r: Rect): { cards: CardKey[]; notes: string[] } {
    return {
      cards: this.cardKeys.filter((k) => intersects(r, { ...this.session.placedPosition(k), ...this.geometry(k).size })),
      notes: this.session.notes(this.scope).filter((n) => intersects(r, noteRect(n))).map((n) => str(get(n, 'id'))).filter((x): x is string => !!x),
    }
  }

  /** A group's frame around its Cards (with room for its title). */
  groupRect(members: CardKey[]): Rect {
    let r: Rect | null = null
    for (const m of members) r = r ? union(r, this.cardRect(m)) : this.cardRect(m)
    const ids = new Set(members)
    for (const n of this.session.notes(this.scope)) {
      const owner = str(get(n, 'card'))
      if (owner && ids.has(key([...this.scope, owner]))) {
        const box = noteRect(n)
        r = r ? union(r, box) : box
      }
    }
    const b = inset(r ?? { x: 0, y: 0, width: 200, height: 100 }, -18, -18)
    return { x: b.x, y: b.y - 22, width: b.width, height: b.height + 22 }
  }

  groupMembers(g: J): CardKey[] {
    return (arr(get(g, 'cards')) ?? []).map((c) => str(c)).filter((x): x is string => !!x)
      .map((c) => key([...this.scope, c])).filter((k) => this.session.instance(k) !== undefined)
  }

  /** The outer Card's inputs (above the inner graph) and outputs (below it). */
  get boundary(): Boundary | undefined {
    if (this._boundary === undefined) this._boundary = this.computeBoundary() ?? null
    return this._boundary ?? undefined
  }

  private computeBoundary(): Boundary | undefined {
    if (!this.scope.length) return undefined
    const scopeKey = key(this.scope)
    const b = this.session.boundary(scopeKey)
    const bi = get(b, 'inputs'), bo = get(b, 'outputs')
    const ins = isObj(bi) ? bi.entries() : [], outs = isObj(bo) ? bo.entries() : []
    if (!ins.length && !outs.length) return undefined
    let box: Rect | null = null
    for (const k of this.cardKeys) {
      const r = { ...this.session.placedPosition(k), ...this.geometry(k).size }
      box = box ? union(box, r) : r
    }
    const bx = box ?? { x: 0, y: 0, width: 240, height: 120 }
    const width = Math.max(bx.width, Math.max(ins.length, outs.length) * 110 + 40)
    const x = bx.x + bx.width / 2 - width / 2
    // Placed above / below the inner Cards unless moved (layout.bin "boundary").
    const placed = (side: 'inputs' | 'outputs', auto: Pt): Pt => {
      const p = { ...(this.session.boundaryPosition(this.scope, side) ?? auto) }
      const d = this.drag.boundary
      if (d && d.input === (side === 'inputs')) {
        p.x += d.dx
        p.y += d.dy
      }
      return p
    }
    const top = { ...placed('inputs', { x, y: bx.y - 96 }), width, height: 40 }
    const bottom = { ...placed('outputs', { x, y: bx.y + bx.height + 56 }), width, height: 40 }
    const resolved = this.session.resolution.get(scopeKey)
    const ports = (list: [string, J][], bar: Rect, output: boolean): BoundaryPort[] => list.map(([name, v], i) => {
      const px = bar.x + (bar.width * (i + 1)) / (list.length + 1)
      const c = str(get(v, 'card')), p = str(get(v, 'port'))
      const t = portTypeName((output ? resolved?.outputs : resolved?.inputs)?.find((x) => x.name === name))
      const inner: [CardKey, string] | undefined = c && p ? [key([...this.scope, c]), p] : undefined
      const recorded = !!inner && this.session.recordedPort(inner[0], inner[1], output)
      return { name, point: { x: px, y: output ? bar.y : bar.y + bar.height }, inner, type: t, recorded }
    })
    return { top, bottom, inputs: ports(ins, top, false), outputs: ports(outs, bottom, true) }
  }

  /** The junctions of the scope (world units), following a Card or a junction being dragged. */
  get junctions(): JunctionPlace[] {
    if (this._junctions) return this._junctions
    this._junctions = this.session.junctions(this.scope).map((j) => {
      const base = this.session.placedPosition(j.card), now = this.origin(j.card), d = this.drag.junction
      const own = d && d.card === j.card && d.port === j.port ? d : undefined
      return { ...j, at: { x: j.at.x + now.x - base.x + (own?.dx ?? 0), y: j.at.y + now.y - base.y + (own?.dy ?? 0) } }
    })
    return this._junctions
  }

  /** Selection changes the stroke, not whether a branch carries a value. */
  junctionLit(j: JunctionPlace): boolean {
    return this.lit.has(`${j.card}\0${j.port}`)
  }

  /** Every wire of the scope, routed once and used for drawing, hover and clicks alike. */
  get wires(): RoutedWire[] {
    if (this._wires) return this._wires
    const s = this.session
    const kind = (k: CardKey) => s.kind(k)
    const obstacles = this.cardKeys.map((k) => this.cardRect(k)).concat(this.session.notes(this.scope).map((n) => noteRect(n)))
    const b = this.boundary
    if (b) obstacles.push(b.top, b.bottom)
    // Routed together: a wire's path must not depend on the order of the connections.
    const ends: { a: Pt; b: Pt; wire: Omit<RoutedWire, 'd' | 'pts'> }[] = []
    // An output with a junction: its wires branch there, and one trunk joins it to the output.
    const placed = this.junctions
    const junctions = new Map(placed.map((j) => [`${j.card}\0${j.port}`, j.at]))
    const branches = new Map<string, number[]>()
    s.connections(this.scope).forEach((c, i) => {
      const fc = str(get(c, 'from', 'card')), tc = str(get(c, 'to', 'card'))
      if (!fc || !tc) return
      const fp = str(get(c, 'from', 'port')) ?? NEW_PORT, tp = str(get(c, 'to', 'port')) ?? NEW_PORT
      const fk = key([...this.scope, fc]), tk = key([...this.scope, tc])
      const id = `${fk}\0${fp}`, junction = junctions.get(id)
      const style = this.style(fk, fp, tk)
      if (junction) {
        if (style !== 'normal') this.lit.add(id)
        const members = branches.get(id)
        if (members) members.push(ends.length)
        else branches.set(id, [ends.length])
      }
      ends.push({ a: junction ?? this.portWorld(fk, fp, true), b: this.portWorld(tk, tp, false), wire: {
        connection: i, style: i === this.selectedConnection ? 'selected' : style,
        dotted: isDraftWire(kind, fk, tk), ...s.executionWire(fk, fp),
      } })
    })
    if (b) {
      for (const p of b.inputs) {
        if (!p.inner || !s.instance(p.inner[0])) continue
        const upstream = s.boundaryInputSource(this.scope, p.name)
        ends.push({ a: p.point, b: this.portWorld(p.inner[0], p.inner[1], false), wire: {
          style: 'normal', dotted: isDraftWire(kind, p.inner[0]), ...(upstream ? s.executionWire(...upstream) : s.executionWire(...p.inner, false)),
        } })
      }
      for (const p of b.outputs) {
        if (!p.inner || !s.instance(p.inner[0])) continue
        ends.push({ a: this.portWorld(p.inner[0], p.inner[1], true), b: p.point, wire: {
          style: this.style(p.inner[0], p.inner[1], undefined), dotted: isDraftWire(kind, p.inner[0]), ...s.executionWire(...p.inner),
        } })
      }
    }
    for (const { card, port, at } of placed) {
      const members = branches.get(`${card}\0${port}`)
      if (!members) continue
      const trunk = branchTrunk(at, members.map(i => ends[i].b), obstacles)
      members.forEach((i, n) => { ends[i].a = trunk.starts[n] })
      const wire = { style: this.style(card, port, undefined), dotted: isDraftWire(kind, card), executionList: s.executionWire(card, port).executionList }
      ends.push({ a: this.portWorld(card, port, true), b: at, wire })
      for (const segment of trunk.segments) ends.push({ ...segment, wire: { ...wire, fork: segment.b } })
    }
    const routes = new WireRouter(obstacles).routeAll(ends)
    const out: RoutedWire[] = ends.map((e, i) => ({ ...e.wire, d: routes[i].d, pts: routes[i].pts }))
    this._wires = out
    return out
  }

  /** A wire is colored only when a value really went through it in this run
   *  and animated while the value
   *  is on its way to a Card that has not finished with it yet. */
  style(from: CardKey, port: string, to: CardKey | undefined): WireStyle {
    const s = this.session
    // A Card in Card sends what the inner Card behind that output sent.
    if (s.kind(from) === 'subgraph') {
      const src = s.boundaryEndpoint(from, port, true)
      if (src) return this.style(src[0], src[1], to)
    }
    const batch = s.executionBatch(from)
    if (batch?.executionList) {
      if (!batch.complete || batch.failed || s.executionWire(from, port).count === undefined) return 'normal'
      const dest = to === undefined ? undefined : s.canvasCardState(to)
      return s.runActive && to !== undefined && (dest === undefined || LIVE.includes(dest)) ? 'active' : 'carried'
    }
    const st = s.cardStates.get(from)
    if (!st) return 'normal'
    if (s.runActive && st.sent.has(port)) {
      const dest = to !== undefined ? s.cardStates.get(to) : undefined
      if (dest) {
        if (LIVE.includes(dest.state)) return 'active'
      } else if (to !== undefined) return 'active'
    }
    return st.sentInRun.has(port) ? 'carried' : 'normal'
  }

  /** The Card under a world point (the top-most). */
  cardAt(w: Pt): CardKey | undefined {
    for (let i = this.cardKeys.length - 1; i >= 0; i--) if (contains(this.cardRect(this.cardKeys[i]), w)) return this.cardKeys[i]
    return undefined
  }

  /** The connection drawn nearest a point, within `tolerance` (world units). Only where nothing drawn
   *  over the wires (a Card, a note) is: a wire running under one never takes its click. */
  wireAt(w: Pt, tolerance: number): number | undefined {
    if (this.cardAt(w)
      || this.session.notes(this.scope).some((n) => contains(noteRect(n), w))) return undefined
    let best: number | undefined, bestD = tolerance
    for (const r of this.wires) {
      if (r.connection === undefined) continue
      const d = distTo(w, r.pts)
      if (d <= bestD) {
        best = r.connection
        bestD = d
      }
    }
    return best
  }

  /** Keep the spaces between wire segments available for new panels. */
  *obstacles(): Generator<Rect> {
    for (const k of this.cardKeys) yield this.cardRect(k)
    for (const n of this.session.notes(this.scope)) yield noteRect(n)
    for (const g of this.session.groups(this.scope)) yield this.groupRect(this.groupMembers(g))
    if (this.boundary) {
      yield this.boundary.top
      yield this.boundary.bottom
    }
    for (const { pts } of this.wires)
      for (let i = 1; i < pts.length; i++) yield rectBetween(pts[i - 1], pts[i])
  }

  bounds(arrange = false): Rect | null {
    let r: Rect | null = null
    for (const box of this.obstacles()) r = r ? union(r, box) : box
    for (const box of panelRects(this, arrange).values()) r = r ? union(r, box) : box
    return r
  }
}

export function rectBetween(a: Pt, b: Pt): Rect {
  return { x: Math.min(a.x, b.x), y: Math.min(a.y, b.y), width: Math.abs(b.x - a.x), height: Math.abs(b.y - a.y) }
}

function distTo(p: Pt, pts: Pt[]): number {
  let best = Infinity
  for (let i = 1; i < pts.length; i++) {
    const a = pts[i - 1], b = pts[i]
    const vx = b.x - a.x, vy = b.y - a.y
    const l2 = vx * vx + vy * vy
    const t = l2 ? Math.max(0, Math.min(1, ((p.x - a.x) * vx + (p.y - a.y) * vy) / l2)) : 0
    best = Math.min(best, Math.hypot(p.x - (a.x + t * vx), p.y - (a.y + t * vy)))
  }
  return best
}

const PAIR = /(-?\d*\.?\d+(?:e[-+]?\d+)?),(-?\d*\.?\d+(?:e[-+]?\d+)?)/g

/** Path data (world units, made of x,y pairs) on screen. */
export function pathToScreen(d: string, c: Camera): string {
  return d.replace(PAIR, (_m, x, y) => `${(Number(x) * c.zoom + c.x).toFixed(2)},${(Number(y) * c.zoom + c.y).toFixed(2)}`)
}

/** The point halfway along a polyline. */
export function midPoint(pts: Pt[]): Pt | undefined {
  if (!pts.length) return undefined
  let total = 0
  for (let i = 1; i < pts.length; i++) total += Math.hypot(pts[i].x - pts[i - 1].x, pts[i].y - pts[i - 1].y)
  let left = total / 2
  for (let i = 1; i < pts.length; i++) {
    const l = Math.hypot(pts[i].x - pts[i - 1].x, pts[i].y - pts[i - 1].y)
    if (l >= left && l > 0) {
      const t = left / l
      return { x: pts[i - 1].x + (pts[i].x - pts[i - 1].x) * t, y: pts[i - 1].y + (pts[i].y - pts[i - 1].y) * t }
    }
    left -= l
  }
  return pts[pts.length - 1]
}

// ---- Controller --------------------------------------------------------------------

/** What the canvas shows above itself: an editor, the search box, details. */
export interface CanvasOverlay {
  editingNote?: string
  editingGroup?: string
  /** ⌘F search box (undefined: closed). */
  findText?: string
  /** ⌘I: details of a Card without the pointer. */
  details?: CardKey
}

export class CanvasController extends Observable implements CanvasOverlay {
  viewport?: Rect
  size = { width: 0, height: 0 }
  editingNote?: string
  editingGroup?: string
  findText?: string
  details?: CardKey
  /** Bumped to ask the canvas to focus its search field. */
  findRequest = 0

  constructor(readonly session: ProjectSession, readonly tab: WorkflowTab) {
    super()
  }

  get scopeKey() {
    return key(this.tab.scope)
  }

  get camera(): Camera {
    return this.session.cameras.get(this.scopeKey) ?? { x: 40, y: 40, zoom: 1 }
  }

  get hasCamera(): boolean {
    return this.session.cameras.has(this.scopeKey)
  }

  setCamera(c: Camera, save = true) {
    this.session.cameras.set(this.scopeKey, c)
    this.changed()
    if (save) this.saveView()
  }

  saveView() {
    this.session.saveViewSoon(this.tab.scope, this.tab.selection)
  }

  set<K extends keyof CanvasOverlay>(k: K, v: CanvasOverlay[K]) {
    ;(this as CanvasOverlay)[k] = v
    this.changed()
  }

  scene(drag?: SceneDrag): Scene {
    return new Scene(this.session, this.tab.scope, this.tab.selectedConnection, drag)
  }

  screen(w: Pt): Pt {
    const c = this.camera
    return { x: w.x * c.zoom + c.x, y: w.y * c.zoom + c.y }
  }

  world(p: Pt): Pt {
    const c = this.camera
    return { x: (p.x - c.x) / c.zoom, y: (p.y - c.y) / c.zoom }
  }

  get center(): Pt {
    return { x: this.size.width / 2, y: this.size.height / 2 }
  }

  /** Keeps `around` (a screen point; default the middle) fixed. */
  setZoom(z: number, around?: Pt, save = true) {
    const c = this.camera
    const p = around ?? this.center
    const nz = Math.max(0.2, Math.min(3, z))
    this.setCamera({ x: p.x - ((p.x - c.x) * nz) / c.zoom, y: p.y - ((p.y - c.y) * nz) / c.zoom, zoom: nz }, save)
  }

  zoomBy(f: number, around?: Pt, save = true) {
    this.setZoom(this.camera.zoom * f, around, save)
  }

  zoomIn() {
    this.zoomBy(1.2)
  }

  zoomOut() {
    this.zoomBy(1 / 1.2)
  }

  actualSize() {
    this.setZoom(1)
  }

  /** The zoom buttons scale around the origin of the view, as in the macOS controls. */
  zoomFromControls(z: number) {
    const c = this.camera
    const nz = Math.max(0.2, Math.min(3, z))
    this.setCamera({ x: (c.x * nz) / c.zoom, y: (c.y * nz) / c.zoom, zoom: nz })
  }

  /** Frames everything shown in the scope in the part of the canvas its floating controls leave free. */
  fitAll(arrange = false) {
    const r = this.scene().bounds(arrange)
    if (!r || this.size.width <= 0) return
    const c = fitCamera(r, this.size, { top: 52, left: 8, bottom: 48, right: 8 }, 1.2, 24)
    if (c) this.setCamera(c)
  }

  /** Arrange, then show all of the arranged graph (not where the view was). */
  async arrange() {
    if (this.session.connected && await this.session.arrange(this.tab.scope)) this.fitAll(true)
  }

  /** A scope shown for the first time (no saved camera) shows its whole flow. */
  fitIfNew() {
    if (this.hasCamera || this.size.width <= 0 || !this.session.cards(this.tab.scope).length) return
    this.fitAll()
  }

  /** Centres a Card in the view when it is not fully visible (zoom kept). */
  reveal(k: CardKey) {
    if (!this.session.instance(k) || this.size.width <= 0) return
    const r = this.scene().cardRect(k)
    const c = this.camera
    const sx = r.x * c.zoom + c.x, sy = r.y * c.zoom + c.y
    if (sx >= 20 && sy >= 50 && sx + r.width * c.zoom <= this.size.width - 20 && sy + r.height * c.zoom <= this.size.height - 50) return
    this.setCamera({ ...c, x: this.size.width / 2 - (r.x + r.width / 2) * c.zoom, y: this.size.height / 2 - (r.y + r.height / 2) * c.zoom })
  }

  /** Starts writing a Draft on its Card, at a zoom where the text can be read. */
  async writeDraft(k: CardKey) {
    if (!await this.session.waitForPlacement(k) || key(path(k).slice(0, -1)) !== this.scopeKey) return
    const r = this.scene().cardRect(k)
    if (this.camera.zoom < 0.8) this.setZoom(1, this.screen({ x: r.x + r.width / 2, y: r.y + r.height / 2 }))
    this.reveal(k)
    await this.session.startDraftEdit(k)
  }

  /** Where a new item lands at the middle of the view. */
  middle(): Pt {
    return this.world({ x: this.size.width / 2 - 120, y: this.size.height / 2 - 60 })
  }

  addNote(at?: Pt, card?: string) {
    void this.session.addNote(this.tab.scope, at ?? this.middle(), card).then(id => this.set('editingNote', id)).catch(e => this.session.cardEditFailed(e))
  }

  /** ⌘F: the Card search box. */
  find() {
    this.findText = this.findText ?? ''
    this.findRequest++
    this.changed()
  }

  /** ⌘I: details of the selected Card (or `k`). */
  showDetails(k?: CardKey) {
    if (k !== undefined) {
      if (!this.session.instance(k)) return
      this.tab.setSelection([k])
    }
    if (this.tab.selection.size !== 1) return
    this.set('details', [...this.tab.selection][0])
  }

  /** A built-in Card in the middle of the view (or at `at`); returns it. */
  async addBuiltin(t: DefinitionTemplate, at?: Pt): Promise<CardKey | undefined> {
    if (!this.session.isEditable) return undefined
    const k = await this.addClear(t, at ?? this.middle())
    this.tab.setSelection([k])
    return k
  }

  /** E: a new Draft Card in the middle of the canvas. */
  async addDraft(): Promise<CardKey | undefined> {
    if (!this.session.isEditable) return undefined
    const k = await this.addClear('draft', this.world(this.center))
    this.tab.setSelection([k])
    return k
  }

  /** A Card put on the canvas without being aimed at this very spot: where it covers nothing. */
  private addClear(t: DefinitionTemplate, at: Pt): Promise<CardKey> {
    const scope = this.tab.scope
    return this.session.addCard(t, scope, at, undefined, true)
  }

  /** G: the selected Cards become a group; a selection that is one group's Cards is ungrouped. */
  toggleGroup() {
    const sel = this.tab.selection
    if (!sel.size) return
    const ids = new Set([...sel].map((k) => k.split('/').pop()!))
    const g = this.session.groups(this.tab.scope).find((g) => {
      const cards = new Set((arr(g.get('cards')) ?? []).map((c) => str(c)).filter((x): x is string => !!x))
      return cards.size === ids.size && [...ids].every((i) => cards.has(i))
    })
    const gid = g ? str(g.get('id')) : undefined
    if (gid) this.session.ungroup(gid)
    else void this.session.addGroup(sel, this.tab.scope).catch(e => this.session.cardEditFailed(e))
  }

  /** "Group Selection": a new group, its editor open. */
  groupSelection() {
    if (!this.tab.selection.size) return
    void this.session.addGroup(this.tab.selection, this.tab.scope).then(id => this.set('editingGroup', id)).catch(e => this.session.cardEditFailed(e))
  }

  /** Moves a selection (world units) as one edit: one save, one undo. Layout
   *  only: no computation is re-resolved for a move. Ports around the moved Cards
   *  are then reordered, in the same step of undo, when that removes wire crossings. With a grid (`snap`) the
   *  Cards go by whole grids from where they are drawn, and what moves with them
   *  goes by the same step, so the arrangement stays. Notes alone land
   *  on whole numbers, as when dragged alone. */
  moveSelection(cards: Set<CardKey>, notes: Set<string>, movedX: number, movedY: number, snap?: number): Promise<void> {
    return this.session.moveSelection(this.tab.scope, cards, notes, movedX, movedY, snap)
  }

  deleteSelection() {
    const s = this.session
    const t = this.tab
    // Notes are layout: they can go during a run, as from their own menus.
    if (!s.isEditable && (t.selection.size || t.selectedConnection !== undefined)) {
      s.notice = L('実行中は Card を削除できません。')
      s.changed()
      return
    }
    const i = this.tab.selectedConnection
    if (i !== undefined) {
      s.removeConnection(i, this.tab.scope)
      this.tab.selectedConnection = undefined
      this.tab.changed()
      return
    }
    s.deleteSelection(t.selection, t.selectedNotes, t.scope)
    t.setSelection([])
  }

  async duplicateSelection() {
    if (!this.session.isEditable || !this.tab.selection.size) return
    this.tab.setSelection(await this.session.duplicate(this.tab.selection, this.tab.scope))
  }

  /** Esc: cancel what is going on, then clear the selection (the canvas cancels a wire first). */
  escape() {
    if (this.findText !== undefined) this.set('findText', undefined)
    else if (this.details !== undefined) this.set('details', undefined)
    else {
      this.tab.selectedConnection = undefined
      this.tab.setSelection([])
    }
  }

  groupMembers(id: string): CardKey[] {
    const g = this.session.groups(this.tab.scope).find((g) => str(g.get('id')) === id)
    return g ? this.scene().groupMembers(g) : []
  }

  /** The canvas-wide part of a shortcut; false when it is not one of these. */
  handle(a: ShortcutAction): boolean {
    switch (a) {
      case 'fitAll': this.fitAll(); return true
      case 'actualSize': this.actualSize(); return true
      case 'zoomIn': this.zoomIn(); return true
      case 'zoomOut': this.zoomOut(); return true
      case 'arrange': void this.arrange(); return true
      case 'group': this.toggleGroup(); return true
      case 'duplicate': void this.duplicateSelection(); return true
      case 'addNote': this.addNote(); return true
      case 'find': this.find(); return true
      case 'showDetails': this.showDetails(); return true
      default: return false
    }
  }
}

const controllers = new WeakMap<WorkflowTab, CanvasController>()
export function canvasFor(session: ProjectSession, tab: WorkflowTab): CanvasController {
  let c = controllers.get(tab)
  if (!c || c.session !== session) {
    c = new CanvasController(session, tab)
    controllers.set(tab, c)
  }
  return c
}
