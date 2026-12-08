// The Card canvas building blocks shared by the main canvas, the appearance
// preview in Settings and the preview in Card settings: Card data, geometry
// and wire routing (world units; drawing multiplies by the zoom).
import { D } from '../wire/rpc'
import type { CardKind } from './cardDefinition'
import type { PermissionKind } from './permissions'
import { L } from '../i18n'

export type Pt = { x: number; y: number }
export type Rect = { x: number; y: number; width: number; height: number }

/** One execution stage of an invocation, in the order the core runs them. */
export enum Stage { waiting, prepare, evaluate, build, execute, validate, save, done }

export const STAGE_INFO: Record<Stage, { label: string; name: string; active: string; icon: string; activeIcon: string; stream: D.LogStream }> = {
  [Stage.waiting]: { label: L('入力待ち'), name: L('入力待ち'), active: L('入力待ち'), icon: 'tray.and.arrow.down', activeIcon: 'tray.and.arrow.down', stream: D.LogStream.journal },
  [Stage.prepare]: { label: L('スキーマ生成'), name: L('準備'), active: L('スキーマ生成中'), icon: 'shippingbox', activeIcon: 'shippingbox', stream: D.LogStream.build },
  [Stage.evaluate]: { label: L('Nix 評価'), name: L('Nix 評価'), active: L('Nix 評価中'), icon: 'snowflake', activeIcon: 'snowflake', stream: D.LogStream.build },
  // `name` is the stage in words on a Card's face (the gist of a failure).
  [Stage.build]: { label: 'build', name: 'build', active: L('build 中'), icon: 'hammer', activeIcon: 'hammer', stream: D.LogStream.build },
  [Stage.execute]: { label: 'run', name: 'run', active: L('実行中'), icon: 'play', activeIcon: 'play.fill', stream: D.LogStream.output },
  [Stage.validate]: { label: 'validate', name: 'validate', active: L('出力を検証中'), icon: 'checkmark.shield', activeIcon: 'checkmark.shield', stream: D.LogStream.journal },
  [Stage.save]: { label: L('保存'), name: L('保存'), active: L('保存中'), icon: 'externaldrive', activeIcon: 'externaldrive', stream: D.LogStream.journal },
  [Stage.done]: { label: L('完了'), name: L('完了'), active: L('完了'), icon: 'flag.checkered', activeIcon: 'flag.checkered', stream: D.LogStream.journal },
}

export function stageOfPhase(p: D.Phase): Stage | undefined {
  switch (p) {
    case D.Phase.prepare: return Stage.prepare
    case D.Phase.evaluate: return Stage.evaluate
    case D.Phase.build: return Stage.build
    case D.Phase.execute: return Stage.execute
    case D.Phase.validate: return Stage.validate
    case D.Phase.save: return Stage.save
    default: return undefined
  }
}

/** Stages shown for a Card, in order: build (schema generation, Nix
 *  evaluation and build), run, validate (output check and saving). */
export const applicableStages = (code: boolean): Stage[] => (code ? [Stage.build, Stage.execute, Stage.validate] : [Stage.execute, Stage.validate])

/** The core's stages a shown stage stands for. */
export function stageParts(s: Stage): Stage[] {
  if (s === Stage.build) return [Stage.prepare, Stage.evaluate, Stage.build]
  if (s === Stage.validate) return [Stage.validate, Stage.save]
  return [s]
}

/** `skipped`: the Card never received its inputs (a branch not taken);
 *  `blocked`: it never ran because a Card upstream failed or stopped. */
export type StageStatus = 'pending' | 'running' | 'done' | 'cached' | 'reused' | 'failed' | 'cancelled' | 'notRun' | 'skipped' | 'blocked'
export const STAGE_STATUS_LABEL: Record<StageStatus, string> = {
  pending: L('未開始'), running: L('進行中'), done: L('完了'), cached: L('キャッシュを利用（処理なし）'),
  reused: L('再利用'), failed: L('失敗'), cancelled: L('停止'), notRun: L('実行されませんでした'),
  skipped: L('スキップ'), blocked: L('ブロック'),
}

/** Not reached: the stage did not run (yet). */
export const unreachedStage = (s: StageStatus) => s === 'pending' || s === 'notRun' || s === 'skipped' || s === 'blocked'

/** How a Card's stages that never ran look when the Card was skipped or blocked. */
export function unreachedMark(state: D.CardState | undefined): StageStatus | undefined {
  return state === D.CardState.skipped ? 'skipped' : state === D.CardState.blocked ? 'blocked' : undefined
}

/** A skipped or blocked Card's stages that never ran say so. */
export function markedStages(p: StageProgress, state: D.CardState | undefined): StageProgress {
  const mark = unreachedMark(state)
  return mark ? { ...p, items: p.items.map((i) => (unreachedStage(i.status) ? { ...i, status: mark } : i)) } : p
}

export interface StageItem {
  stage: Stage
  status: StageStatus
  seconds?: number
  /** Running, but waiting (for a free worker slot or its Nix store). */
  waiting?: boolean
}

export interface StageProgress {
  items: StageItem[]
  /** The core's own stage that failed or stopped (a shown stage covers several). */
  failedPart?: Stage
}

export const currentStage = (p: StageProgress | undefined) => p?.items.find((i) => i.status === 'running')
export const failedStage = (p: StageProgress | undefined) => p?.items.find((i) => i.status === 'failed' || i.status === 'cancelled')

/** A Card's stages before it ran in this run: all of them still to come. */
export const notRunStages = (code: boolean): StageProgress =>
  ({ items: applicableStages(code).map((stage) => ({ stage, status: 'pending' })) })

/** The status of a shown stage from the core's stages it covers. */
export function mergeStageStatus(parts: StageStatus[], ended: boolean): StageStatus {
  if (parts.includes('failed')) return 'failed'
  if (parts.includes('cancelled')) return 'cancelled'
  if (parts.includes('running')) return 'running'
  const reached = parts.filter((p) => !unreachedStage(p))
  if (!reached.length) return parts[0] ?? 'pending'
  // Part of it done, the rest still to come: in progress while the call runs.
  if (reached.length < parts.length) return ended ? (reached.includes('done') ? 'done' : reached[0]) : 'running'
  if (reached.includes('done')) return 'done'
  return reached.every((p) => p === 'reused') ? 'reused' : 'cached'
}

export interface PortData {
  connected?: boolean
  recorded?: boolean
  name: string
  typeName?: string
}

/** Ports in the order the layout saved for them (`inputOrder` / `outputOrder`):
 *  vanished names are ignored, every new port is retained, and none is duplicated. */
export function orderedPorts<T extends { name: string }>(ports: T[], saved: string[]): T[] {
  const rank = new Map([...new Set(saved)].map((name, i) => [name, i]))
  return ports.map((port, i) => ({ port, i })).sort((a, b) =>
    (rank.get(a.port.name) ?? saved.length + a.i) - (rank.get(b.port.name) ?? saved.length + b.i)).map(p => p.port)
}

export interface ParamData {
  name: string
  type: string
  value: string
}

/** The unnamed anchor for wires attaching directly to a Draft. */
export const NEW_PORT = ''

/** Everything a Card view needs, with no dependency on a session. */
export interface CardNodeData {
  runMark?: string
  title: string
  kind: CardKind
  symbol?: string
  /** Description (on hover; a Draft's content on its Card, a few lines; the
   *  diagnostic of a Card whose definition cannot be read). */
  summary?: string
  inputs: PortData[]
  outputs: PortData[]
  /** Why the Card does not run (it waits on a Draft): said in its status line. */
  result?: string
  /** What the invocation is doing outside its stages (a file transfer, the
   *  execution service's queue): told in the status line, which every Card
   *  has, so the Card keeps its size and its wires stay where they are. */
  activity?: string
  state?: D.CardState
  executionList?: boolean
  stage?: StageProgress
  /** Invocation number in the current run (0: not run in this run). */
  invocation: bigint
  /** The run is still going on (a succeeded Card may run again). */
  runContinues: boolean
  failure?: string
  /** Each worker's reason, when the Card failed because no worker could be
   *  chosen and so never started (its face says so, the reasons on hover). */
  notStarted?: string
  /** When the latest invocation ended (ms since 1970, this machine's clock), and how long it took. */
  endedAt?: number
  seconds?: number
  errors: string[]
  warnings: string[]
  /** What it may do beyond computing (network, no sandbox, host folders). */
  permissions?: PermissionKind[]
  /** A Draft being written on the canvas: the Card opens up for it. */
  draftEditing?: boolean
  /** A Draft without a name of its own: its content is all it shows. */
  untitled?: boolean
  /** The canvas grid's spacing while the grid is on: the ports follow it. */
  portGrid?: number
  recordingSurface?: 'normal' | 'recordedUpstream' | 'unrecordedUpstream' | 'residentWorker'
  /** Comments on the Card not resolved yet. */
  openComments?: number
  /** Whether a running invocation is working (CPU time, last output), on hover. */
  liveness?: string
  /** What a remote execution waits for or does, in full (on hover; the
   *  status line has the short form in `activity`). */
  activityDetail?: string
  /** Where the invocation runs (its execution service), on hover. */
  worker?: string
}

export const isRouting = (d: CardNodeData) => d.kind === 'merge' || d.kind === 'collect'

export type CardShape = 'card' | 'merge' | 'collect' | 'start' | 'checkpoint'
const shapeOf = (k: CardKind): CardShape =>
  k === 'trigger' ? 'start' : k === 'merge' || k === 'collect' || k === 'checkpoint' ? k : 'card'
/** The round pills: the start Card and checkpoints. */
const isPill = (shape: CardShape) => shape === 'start' || shape === 'checkpoint'

/** Whether a wire is drawn dotted: either end is a Draft, with no code behind
 *  it yet (no `to` at the bar of a Card in Card's outputs or inputs). */
export const isDraftWire = (kind: (card: string) => CardKind | undefined, from: string, to?: string): boolean =>
  kind(from) === 'draft' || (to !== undefined && kind(to) === 'draft')

/** The nearest grid line. Not `Math.round`: that goes up on a tie and Swift's
 *  `.rounded()` goes away from zero, and a Card on a negative half would land
 *  one grid apart on the two. */
export const snapToGrid = (v: number, grid: number) => Math.floor(v / grid + 0.5) * grid

/** An even number of grids, so half of it is on a grid line. */
const gridLengthNear = (length: number, grid: number) => 2 * grid * Math.floor(length / (2 * grid) + 0.5)
const gridLengthAtLeast = (length: number, grid: number) => 2 * grid * Math.ceil(length / (2 * grid))

// Presentation from the document and layout.bin: each UI computes the shape
// itself rather than asking hostd (port-grid-contract.json keeps them alike).
/** Size, outline and port positions of a Card (world units, relative to its
 *  top-left corner). Shared by drawing, wires, the selection and hit-tests.
 *
 *  With the grid on, a port's place along its edge is on grid/n of the canvas:
 *  a Card's corner is on a grid line, so every offset here is a multiple of
 *  grid/n from the corner, and the Card's length across the flow is an even
 *  number of grids so the middle of the edge is on a line too. */
export class CardGeometry {
  static readonly width = 220
  static readonly header = 32
  /** An ordinary Card's face: its name (up to two lines) and status line
   *  beside the stage circles. Fixed: nothing about a run changes it. */
  static readonly face = 46
  static readonly summaryRow = 15
  static readonly portRow = 15
  /** A Draft's content on the Card (three lines), and while it is being written. */
  static readonly draftRow = 50
  static readonly draftEditRow = 120
  /** What is left of the header over the content of a Draft without a name. */
  static readonly untitledTop = 8
  /** Labels narrower than this are hidden (shown on hover instead). */
  static readonly minLabel = 26
  /** Everything on a Card is drawn at the zoom, text included, so the Card
   *  looks the same at any zoom, only smaller. Its secondary text (port names,
   *  the status line) drawn smaller than this many screen pixels could not be
   *  read and is left out (it stays on hover); the name always shows. */
  static readonly minText = 4
  /** Ports this far apart have room for a whole name between them, while there are few. */
  static readonly labelPitch = 60
  /** Port marks are 8 wide: closer than this they would touch. */
  static readonly minPortPitch = 10
  /** Kept free at the ends of a Card's edge (its rounded corners). */
  static readonly portMargin = 12

  readonly inputs: string[]
  readonly outputs: string[]
  /** The name, status line and stage circles (code and Card in Card Cards). */
  readonly face: boolean
  readonly summary: boolean
  readonly stages: boolean
  readonly shape: CardShape
  readonly draft: boolean
  readonly draftEditing: boolean
  readonly untitled: boolean
  readonly grid?: number

  constructor(d: CardNodeData) {
    // A Draft and a Card whose definition cannot be read have no ports.
    const portless = d.kind === 'draft' || d.kind === 'invalid'
    this.inputs = portless ? [] : d.inputs.map((p) => p.name)
    this.outputs = portless ? [] : d.outputs.map((p) => p.name)
    this.draft = d.kind === 'draft'
    this.draftEditing = this.draft && !!d.draftEditing
    this.untitled = this.draft && !!d.untitled && !this.draftEditing
    this.face = d.kind === 'code' || d.kind === 'subgraph'
    // A description is on hover; a Card whose definition cannot be read says
    // why on a row of its own.
    this.summary = d.summary !== undefined && d.kind === 'invalid'
    // The face is the same for every state, so a run never makes a Card grow or shrink.
    this.stages = d.kind === 'code'
    this.shape = shapeOf(d.kind)
    this.grid = d.portGrid
  }

  /** Width across the flow and length along it of a routing Card's outline. */
  private get routingSize() {
    switch (this.shape) {
      case 'merge': return { width: this.fanWidth(this.inputs.length), height: this.fanLength(this.inputs.length) }
      case 'collect': return { width: this.grid ? gridLengthAtLeast(64, this.grid) : 64, height: 44 }
      // The start Card: its name and a run button, nothing more.
      case 'start':
        if (!this.grid) return { width: 116, height: 34 }
        return { width: gridLengthNear(116, this.grid), height: 34 }
      // A checkpoint: its flag, its name and when the last run reached it.
      case 'checkpoint':
        if (!this.grid) return { width: 168, height: 34 }
        return { width: gridLengthNear(168, this.grid), height: 34 }
      default: return { width: 0, height: 0 }
    }
  }

  /** The wide edge of a Merge: it grows with its ports, so they are never squeezed. */
  private fanWidth(count: number) {
    if (!this.grid) return Math.max(56, count * 30 + 12)
    return gridLengthAtLeast(Math.max(56, (count - 1) * this.fanPitch(count, this.grid) + 16), this.grid)
  }

  /** A Merge along the flow: a quarter of its wide edge once that is
   *  past 40, so many ports make a bigger triangle and not a flatter one (its
   *  corners stay at 27 degrees or more). On whole grids, as far as it grows. */
  private fanLength(count: number) {
    const length = this.fanWidth(count) / 4
    if (length <= 40) return 40
    return this.grid ? Math.ceil(length / this.grid) * this.grid : length
  }

  /** The closest ports can be with a row each (grid/n, or whole grids on a fine grid). */
  static rowPitch(grid: number) {
    return grid < CardGeometry.portRow ? Math.ceil(CardGeometry.portRow / grid) * grid : grid / Math.floor(grid / CardGeometry.portRow)
  }

  /** Ports of a Merge. Two or four around the middle take twice the
   *  pitch to stay on the same lines as a Card's ports across a wire; more
   *  of them would make the mark too wide, and close up onto grid/2 instead. */
  private fanPitch(count: number, grid: number) {
    return CardGeometry.rowPitch(grid) * (count === 2 || count === 4 ? 2 : 1)
  }

  /** Ports of a Card's edge across the flow, gathered around its middle in
   *  a bit over half its length: far enough apart for their names while few, then
   *  by the grid, grid/2, grid/3 and so on. Past `minPortPitch` they stop
   *  closing up and spread further along the edge instead. */
  private edgePitch(count: number, grid: number) {
    const room = gridLengthNear(CardGeometry.width, grid) * 0.6
    // An even number of grids: two ports around the middle land on grid lines.
    let pitch = gridLengthAtLeast(CardGeometry.labelPitch, grid)
    let n = 1
    while ((count - 1) * pitch > room) {
      let next = pitch - grid
      if (pitch <= grid) {
        n += 1
        next = grid / n
      }
      if (next < CardGeometry.minPortPitch) break
      pitch = next
    }
    return pitch
  }

  /** The Card's length across the flow; it grows if its ports would not fit. */
  get cardWidth() {
    if (!this.grid) return CardGeometry.width
    let w = gridLengthNear(CardGeometry.width, this.grid)
    for (const count of [this.inputs.length, this.outputs.length]) {
      if (count > 1) w = Math.max(w, gridLengthAtLeast((count - 1) * this.edgePitch(count, this.grid) + 2 * CardGeometry.portMargin, this.grid))
    }
    return w
  }

  /** With the grid on, the place of a port along an edge across the flow. */
  private alongGrid(index: number, count: number, output: boolean): number | undefined {
    if (!this.grid) return undefined
    const middle = index - (count - 1) / 2
    if (this.shape === 'card') return this.cardWidth / 2 + middle * this.edgePitch(count, this.grid)
    // A triangle's apex is one point: everything on that side is on it.
    const w = this.routingSize.width
    return output ? w / 2 : w / 2 + middle * this.fanPitch(count, this.grid)
  }

  private get bandIn() {
    return this.shape !== 'card' && this.showLabels(true) ? CardGeometry.portRow : 0
  }
  private get bandOut() {
    return this.shape !== 'card' && this.showLabels(false) ? CardGeometry.portRow : 0
  }

  /** The header, or what is left of it over the content of a Draft without a name. */
  get headerRow() {
    return this.untitled ? CardGeometry.untitledTop : CardGeometry.header
  }
  /** The room for a Draft's content under its header. */
  get draftRow() {
    return !this.draft ? 0 : this.draftEditing ? CardGeometry.draftEditRow : CardGeometry.draftRow
  }
  get topLabels() {
    return this.shape === 'card' && this.showLabels(true) ? CardGeometry.portRow : 0
  }
  get bottomLabels() {
    return this.shape === 'card' && this.showLabels(false) ? CardGeometry.portRow : 0
  }

  get size() {
    if (isPill(this.shape)) return this.routingSize
    if (this.shape !== 'card') {
      const r = this.routingSize
      return { width: r.width, height: this.bandIn + r.height + this.bandOut }
    }
    return { width: this.cardWidth, height: this.contentHeight }
  }
  /** A Card's height without its port rows. */
  private get contentHeight() {
    if (this.face) return this.topLabels + CardGeometry.face + this.bottomLabels
    return this.topLabels + this.headerRow + (this.summary ? CardGeometry.summaryRow : 0) + this.draftRow + this.bottomLabels + 4
  }
  get height() {
    return this.size.height
  }

  /** The outline's frame inside the Card's box. */
  get outlineRect(): Rect {
    const s = this.size
    if (this.shape === 'card' || isPill(this.shape)) return { x: 0, y: 0, ...s }
    return { x: 0, y: this.bandIn, width: s.width, height: s.height - this.bandIn - this.bandOut }
  }

  /** The outline (Card box, triangle, funnel) inside `r`, as SVG path data.
   *  `cornerScale` shrinks the corners that stay the same at every zoom, for a
   *  drawing much smaller than the canvas. */
  outline(r: Rect, cornerScale = 1): string {
    const P = (x: number, y: number): Pt => ({ x, y })
    switch (this.shape) {
      case 'card':
        return roundedRect(r, 9 * cornerScale)
      case 'start':
      case 'checkpoint':
        return roundedRect(r, r.height / 2)
      case 'collect': {
        const point = (across: number, along: number) => P(r.x + r.width * across, r.y + r.height * along)
        return roundedPolygon([
          point(0, 0), point(1, 0), point(0.65, 0.57), point(0.65, 1), point(0.35, 1), point(0.35, 0.57),
        ], 3 * cornerScale)
      }
      case 'merge': {
        // Triangle: downstream apex. The apex is listed
        // twice so it stays sharp: the ports of that side are on its very tip.
        // Its corners shrink with the zoom, as `r` does.
        const radius = (7 * r.height) / this.routingSize.height
        const apex = P(r.x + r.width / 2, r.y + r.height)
        return roundedPolygon([P(r.x, r.y), P(r.x + r.width, r.y), apex, apex], radius)
      }
    }
  }

  /** Where the icon of a routing Card sits in the outline `r`: on the axis of the
   *  flow, and in a triangle toward the wide edge, where it has room. */
  iconCenter(r: Rect): Pt {
    const along = this.shape === 'merge' || this.shape === 'collect' ? 0.38 : 0.5
    return { x: r.x + r.width / 2, y: r.y + r.height * along }
  }

  /** The segment ports of one side are spread along (top-to-bottom: an x range). */
  private edgeSpan(input: boolean) {
    if (this.shape === 'card' || isPill(this.shape)) {
      const w = this.shape === 'card' ? this.cardWidth : this.routingSize.width
      return { start: 0, width: w }
    }
    const w = this.routingSize.width
    const span = input ? w : 0
    return { start: (w - span) / 2, width: span }
  }

  /** Room for one port's label on its edge. */
  spacing(input: boolean): number {
    const list = input ? this.inputs : this.outputs
    if (!list.length) return 0
    const span = this.edgeSpan(input)
    // A single label may be as wide as the Card; several share the edge.
    if (list.length === 1) return Math.max(span.width, 90)
    if (this.grid && this.shape === 'card') return this.edgePitch(list.length, this.grid) - 4
    return span.width / (list.length + 1) - 4
  }

  /** Labels are shown when there is room for them; otherwise on hover. */
  showLabels(input: boolean): boolean {
    const list = input ? this.inputs : this.outputs
    if (!list.length) return false
    // Draft attachment points have no labels.
    if (this.draft) return false
    if (isPill(this.shape)) return false
    if (this.shape === 'merge' || this.shape === 'collect') return false
    return this.spacing(input) >= CardGeometry.minLabel
  }

  /** Where wires attach directly to a Draft: the middle of either side. */
  newPort(output: boolean): Pt | undefined {
    if (!this.draft || (output ? this.outputs : this.inputs).length) return undefined
    const r = this.outlineRect
    return { x: this.cardWidth / 2, y: output ? r.y + r.height : r.y }
  }

  /** Routing bodies retain room for moving at every zoom. */
  portHitSize(zoom: number): number {
    return this.shape === 'card' ? Math.max(16, 18 * zoom) : 12 * zoom
  }

  port(name: string, output: boolean): Pt {
    if (this.draft) {
      const p = this.newPort(output)
      if (p) return p
    }
    const list = output ? this.outputs : this.inputs
    const index = Math.max(0, list.indexOf(name))
    const n = Math.max(list.length, 1)
    const r = this.outlineRect
    if (isPill(this.shape)) {
      // Its one output (and a checkpoint's one input), in the middle of its edge.
      return { x: r.x + r.width / 2, y: output ? r.y + r.height : r.y }
    }
    const along = this.alongGrid(index, list.length, output)
    const y = output ? r.y + r.height : r.y
    if (along !== undefined) return { x: along, y }
    const span = this.edgeSpan(!output)
    return { x: span.start + (span.width * (index + 1)) / (n + 1), y }
  }
}

function roundedRect(r: Rect, rad: number): string {
  const { x, y, width: w, height: h } = r
  const c = Math.min(rad, w / 2, h / 2)
  return `M${x + c},${y}H${x + w - c}A${c},${c} 0 0 1 ${x + w},${y + c}V${y + h - c}A${c},${c} 0 0 1 ${x + w - c},${y + h}H${x + c}A${c},${c} 0 0 1 ${x},${y + h - c}V${y + c}A${c},${c} 0 0 1 ${x + c},${y}Z`
}

/** A closed polygon with rounded corners (SVG path data): each corner is cut
 *  `radius` along its sides (at most half of them; a side of no length leaves it sharp). */
function roundedPolygon(pts: Pt[], radius: number): string {
  const n = pts.length
  if (n < 3) return ''
  const mid = (a: Pt, b: Pt) => ({ x: (a.x + b.x) / 2, y: (a.y + b.y) / 2 })
  const start = mid(pts[n - 1], pts[0])
  let d = `M${start.x},${start.y}`
  for (let i = 0; i < n; i++) {
    const prev = pts[(i - 1 + n) % n], c = pts[i], next = pts[(i + 1) % n]
    const toward = (a: Pt, b: Pt, len: number) => {
      const l = Math.hypot(b.x - a.x, b.y - a.y) || 1
      return { x: a.x + ((b.x - a.x) * len) / l, y: a.y + ((b.y - a.y) * len) / l }
    }
    const r = Math.min(radius, Math.hypot(c.x - prev.x, c.y - prev.y) / 2, Math.hypot(next.x - c.x, next.y - c.y) / 2)
    const p1 = toward(c, prev, r), p2 = toward(c, next, r)
    d += `L${p1.x},${p1.y}Q${c.x},${c.y} ${p2.x},${p2.y}`
  }
  return d + 'Z'
}

// ---- Wires -----------------------------------------------------------------------

/** Where a searched wire runs (world units) and what the search pays for. */
const WIRE = {
  /** Distance kept from Cards, and the length of the run straight out of a port. */
  clearance: 20,
  /** Distance between wires that would otherwise share a line. */
  lane: 12,
  /** One bend is worth this much length, so a path does not become a staircase. */
  turn: 30,
  /** One crossing of another wire is worth this much length. */
  crossing: 80,
  /** Extra cost per unit along another wire, and per unit closer to a Card than `clearance`. */
  overlap: 3,
  near: 0.25,
  /** How deep a routing Card's box holds its own port. A port deeper than this in
   *  a box is under a Card laid over it, which the wire cannot get out of along the flow. */
  portDepth: 44,
}

export type WireEnds = { a: Pt; b: Pt }
export type WireRoute = { d: string; pts: Pt[]; curved: boolean }

/** A junction's shared wire and the point where each connection leaves it. */
export function branchTrunk(root: Pt, targets: Pt[], obstacles: Rect[]) {
  const starts = targets.map(() => root), segments: WireEnds[] = []
  if (targets.length < 4) return { starts, segments }
  const gap = WIRE.clearance, indices = targets.map((_, i) => i)
  let top = Infinity, bottom = -Infinity
  for (const p of targets) { top = Math.min(top, p.y); bottom = Math.max(bottom, p.y) }
  if (top > root.y && bottom - top <= gap) {
    // A single row takes branches from either side of a horizontal rail.
    for (const sign of [-1, 1]) {
      const side = indices.filter(i => (targets[i].x - root.x) * sign > 0)
        .sort((a, b) => (targets[a].x - targets[b].x) * sign)
      let stop = Infinity
      for (const r of obstacles) {
        if (r.y - gap / 2 >= root.y || root.y >= r.y + r.height + gap / 2) continue
        if (sign > 0 && r.x + r.width >= root.x) stop = Math.min(stop, r.x - root.x - gap)
        if (sign < 0 && r.x <= root.x) stop = Math.min(stop, root.x - r.x - r.width - gap)
      }
      let previous = root
      for (const i of side) {
        const distance = (targets[i].x - root.x) * sign
        if (i !== side.at(-1) && distance <= stop && Math.abs(targets[i].x - previous.x) >= gap) {
          const next = { x: targets[i].x, y: root.y }
          segments.push({ a: previous, b: next })
          previous = next
        }
        starts[i] = previous
      }
    }
  } else {
    // Reserve space backwards for distinct forks, stopping before an obstacle.
    indices.sort((a, b) => targets[a].y - targets[b].y ||
      Math.abs(targets[b].x - root.x) - Math.abs(targets[a].x - root.x) || targets[a].x - targets[b].x)
    let limit = Infinity
    for (const r of obstacles) {
      if (r.x - gap / 2 < root.x && root.x < r.x + r.width + gap / 2 && r.y + r.height >= root.y)
        limit = Math.min(limit, r.y - gap)
    }
    for (let n = indices.length - 2; n > 0; --n) {
      const i = indices[n], y = Math.min(targets[i].y - 2 * gap, limit)
      starts[i] = { x: root.x, y: Math.max(root.y, y) }
      limit = y - 2 * gap
    }
    let previous = root
    for (const i of indices.slice(0, -1)) {
      if (starts[i].y >= previous.y + gap) {
        segments.push({ a: previous, b: starts[i] })
        previous = starts[i]
      }
      starts[i] = previous
    }
    starts[indices[indices.length - 1]] = previous
  }
  return { starts, segments }
}

// The UI draws the wires. The host uses routes when choosing port order.
/** Routes wires in world units around the Cards. A wire going along the flow
 *  whose curve touches no Card stays that curve. Any other wire takes the
 *  cheapest path on a grid of lines beside the Cards: by length, bends and
 *  crossings of other wires, leaving and entering its ports along the flow.
 *  The same path draws and hit-tests a wire. */
export class WireRouter {
  private cardLines?: { xs: number[]; ys: number[] }
  /** The wires routed so far, for the search to keep off them. */
  private routed: RoutedRun[] = []

  constructor(readonly obstacles: Rect[]) {}

  /** A wire that goes along the flow, however little, and crosses no Card on the short way. */
  isForward(a: Pt, b: Pt) {
    return b.y - a.y >= 0 && !this.crossesCard(a, b)
  }

  /** The cheap first check: most wires end here, and only Cards near the curve are looked at. */
  private crossesCard(a: Pt, b: Pt) {
    const [c1, c2] = this.controls(a, b)
    const x0 = Math.min(a.x, b.x, c1.x, c2.x), x1 = Math.max(a.x, b.x, c1.x, c2.x)
    const y0 = Math.min(a.y, b.y, c1.y, c2.y), y1 = Math.max(a.y, b.y, c1.y, c2.y)
    // A port sits on its Card's edge: only the inside counts. A routing port is
    // inside its box, and the wire has to get out of there anyway.
    const inside = (o: Rect, p: Pt) => p.x > o.x + 2 && p.x < o.x + o.width - 2 && p.y > o.y + 2 && p.y < o.y + o.height - 2
    const near: Rect[] = []
    for (const box of this.obstacles) {
      const o = box.y > a.y && box.y + box.height < b.y
        ? { ...box, x: box.x - WIRE.lane / 2, width: box.width + WIRE.lane } : box
      if (x0 < o.x + o.width && x1 > o.x && y0 < o.y + o.height && y1 > o.y && !inside(o, a) && !inside(o, b)) near.push(o)
    }
    if (!near.length) return false
    let p = a
    for (let i = 1; i <= 32; i++) {
      const q = bezier(a, c1, c2, b, i / 32)
      if (near.some((o) => segmentEnters(p, q, o))) return true
      p = q
    }
    return false
  }

  /** Cards laid over each other, each covering the other's port: the wire is under them. */
  private underCards(a: Pt, b: Pt) {
    const inside = (o: Rect, p: Pt) => p.x > o.x && p.x < o.x + o.width && p.y > o.y && p.y < o.y + o.height
    const touches = (o: Rect, p: Pt) => p.x >= o.x && p.x <= o.x + o.width && p.y >= o.y && p.y <= o.y + o.height
    return this.obstacles.some((o) => inside(o, a) && touches(o, b)) && this.obstacles.some((o) => inside(o, b) && touches(o, a))
  }

  /** Leaves and enters along the flow: by half the distance, and by more only
   *  as far as the ports are apart across it, so close ports are joined straight. */
  private controls(a: Pt, b: Pt): [Pt, Pt] {
    const half = Math.abs(b.y - a.y) / 2
    const dy = b.y > a.y ? half : Math.max(half, Math.min(30, Math.abs(b.x - a.x) / 2))
    return [{ x: a.x, y: a.y + dy }, { x: b.x, y: b.y - dy }]
  }

  /** One wire, keeping off those already routed. */
  route(a: Pt, b: Pt): WireRoute {
    return this.routeAll([{ a, b }])[0]
  }

  /** The wires of a frame. Curves depend on the Cards alone; the rest go shortest
   *  first, in an order of their own, so that the order of the connections changes
   *  nothing and long wires settle around short ones. */
  routeAll(wires: WireEnds[]): WireRoute[] {
    const out = wires.map((w): WireRoute | undefined => (this.isForward(w.a, w.b) || this.underCards(w.a, w.b) ? this.curve(w.a, w.b) : undefined))
    out.forEach((route) => {
      // Enough of a curve to tell whether something crosses it.
      if (route) this.remember(route.pts.filter((_, k) => k % 4 === 0), true)
    })
    const span = (w: WireEnds) => Math.abs(w.b.x - w.a.x) + Math.abs(w.b.y - w.a.y)
    const order = wires.map((_, i) => i).filter((i) => !out[i]).sort((i, j) => {
      const u = wires[i], v = wires[j]
      return span(u) - span(v) || u.a.x - v.a.x || u.a.y - v.a.y || u.b.x - v.b.x || u.b.y - v.b.y
    })
    for (const i of order) {
      const { a, b } = wires[i]
      const pts = this.search(a, b)
      if (!pts) {
        // Shut in by Cards touching all around: nothing is free to take.
        out[i] = this.curve(a, b)
        continue
      }
      this.remember(pts, false)
      out[i] = smoothed(pts, this.obstacles)
    }
    return out as WireRoute[]
  }

  private remember(pts: Pt[], curved: boolean) {
    const xs = pts.map((p) => p.x), ys = pts.map((p) => p.y)
    const x = Math.min(...xs), y = Math.min(...ys)
    this.routed.push({ pts, box: { x, y, width: Math.max(...xs) - x, height: Math.max(...ys) - y }, curved })
  }

  /** How far along the flow a port's wire has to run to get out of a Card's box (0: not in it). */
  private depth(o: Rect, p: Pt, dir: 1 | -1) {
    // On an edge is not in it: a Card that begins where another Card's box ends is
    // beside the wire, and the wire would otherwise go on through all of it.
    if (p.x <= o.x || p.x >= o.x + o.width || p.y <= o.y || p.y >= o.y + o.height) return 0
    return dir > 0 ? o.y + o.height - p.y : p.y - o.y
  }

  /** Where a port's wire is out of the boxes it starts in (a Card's port is on the edge already). */
  private clear(p: Pt, dir: 1 | -1, cards: Rect[]): Pt {
    let y = p.y
    for (let moved = true; moved;) {
      moved = false
      for (const o of cards) {
        const d = this.depth(o, { x: p.x, y }, dir)
        if (d > 0) {
          y += dir * d
          moved = true
        }
      }
    }
    return { x: p.x, y }
  }

  /** The run straight out of a port: shorter where the next Card or the other port is close. */
  private stub(p: Pt, dir: 1 | -1, along: number, cards: Rect[]) {
    let s = along > 0 ? Math.min(WIRE.clearance, along / 2) : WIRE.clearance
    for (const o of cards) {
      if (p.x <= o.x || p.x >= o.x + o.width) continue
      const d = dir > 0 ? o.y - p.y : p.y - o.y - o.height
      if (d >= 0) s = Math.min(s, d / 2)
    }
    return s
  }

  /** The lines beside the Cards, and through gaps too narrow to keep clear of both sides. */
  private linesOfCards() {
    if (this.cardLines) return this.cardLines
    const lines = (edges: number[]) => {
      const sorted = [...edges].sort((p, q) => p - q)
      const out: number[] = []
      sorted.forEach((e, i) => {
        if (i && e > sorted[i - 1] && e - sorted[i - 1] < 2 * WIRE.clearance) out.push((e + sorted[i - 1]) / 2)
      })
      return out
    }
    const xe = this.obstacles.flatMap((o) => [o.x, o.x + o.width]), ye = this.obstacles.flatMap((o) => [o.y, o.y + o.height])
    this.cardLines = {
      xs: [...this.obstacles.flatMap((o) => [o.x - WIRE.clearance, o.x + o.width + WIRE.clearance]), ...lines(xe)],
      ys: [...this.obstacles.flatMap((o) => [o.y - WIRE.clearance, o.y + o.height + WIRE.clearance]), ...lines(ye)],
    }
    return this.cardLines
  }

  /** The cheapest path from port to port (A* over grid node and direction of travel).
   *  Ties go to the lowest state, so nothing depends on chance. */
  private search(a: Pt, b: Pt): Pt[] | null {
    // A Card laid over a port is no wall for its wire: the wire runs under it.
    const obstacles = this.obstacles.filter((o) => this.depth(o, a, 1) <= WIRE.portDepth && this.depth(o, b, -1) <= WIRE.portDepth)
    const out = this.clear(a, 1, obstacles), into = this.clear(b, -1, obstacles)
    const along = into.y - out.y
    const first = { x: out.x, y: out.y + this.stub(out, 1, along, obstacles) }
    const last = { x: into.x, y: into.y - this.stub(into, -1, along, obstacles) }

    const cards = this.linesOfCards()
    const xLines = [...cards.xs, first.x, last.x, (first.x + last.x) / 2]
    const yLines = [...cards.ys, first.y, last.y, (first.y + last.y) / 2]
    // Other branches of this output can still cross after the split.
    const others = this.routed
    let lanePath: Pt[] | null = null, laneCost = Infinity
    // Prefer a short, clear vertical lane before paying for a grid search.
    if (first.y < last.y && obstacles.some(o => o.y > a.y && o.y + o.height < b.y)) {
      const top = nearLine(first.y, true, obstacles, others), bottom = nearLine(last.y, true, obstacles, others)
      const distance = (x: number) => Math.abs(x - first.x) + Math.abs(x - last.x)
      const limit = Math.abs(first.x - last.x) + along
      const lanes = sortedUnique(xLines).filter(x => distance(x) <= limit).sort((p, q) => distance(p) - distance(q) || p - q)
      const clearRun = (lo: number, hi: number, v: number, horizontal: boolean, near: Near) =>
        lo === hi || this.runCost(Math.min(lo, hi), Math.max(lo, hi), v, horizontal, near) <= Math.abs(hi - lo)
      for (const x of lanes) {
        if (clearRun(first.x, x, first.y, true, top) && clearRun(x, last.x, last.y, true, bottom)
            && clearRun(first.y, last.y, x, false, nearLine(x, false, obstacles, others))) {
          lanePath = straightened([a, first, { x, y: first.y }, { x, y: last.y }, last, b])
          const bends = (x === first.x ? 0 : 2) + (x === last.x ? 0 : 2)
          laneCost = last.y - first.y + distance(x) + bends * WIRE.turn
          if (distance(x) <= Math.abs(first.x - last.x) + WIRE.clearance) return lanePath
          break
        }
      }
    }
    const crossing = lanePath ? laneCost : WIRE.crossing
    for (const w of others) {
      if (w.curved) continue
      // A lane beside every run of another wire, for this one to take instead of sharing it.
      w.pts.forEach((p, i) => {
        if (!i) return
        if (p.x === w.pts[i - 1].x) xLines.push(p.x - WIRE.lane, p.x + WIRE.lane)
        else yLines.push(p.y - WIRE.lane, p.y + WIRE.lane)
      })
    }
    const xs = sortedUnique(xLines), ys = sortedUnique(yLines)
    const nx = xs.length, ny = ys.length

    const start = xs.indexOf(first.x) + ys.indexOf(first.y) * nx
    const goal = xs.indexOf(last.x) + ys.indexOf(last.y) * nx
    // Directions: 0 along the flow, 1 +x, 2 against the flow, 3 -x.
    const best = new Float64Array(nx * ny * 4).fill(Infinity)
    const from = new Int32Array(nx * ny * 4).fill(-1)
    // What a stretch between neighbouring nodes costs, worked out once (-1: not yet).
    const stretch = new Float64Array(nx * ny * 2).fill(-1)
    // What lies near each line, also once: most lines pass few Cards and wires.
    const nearY: (Near | undefined)[] = new Array(ny), nearX: (Near | undefined)[] = new Array(nx)
    const cost = (n: number, horizontal: boolean) => {
      const k = n * 2 + (horizontal ? 1 : 0)
      if (stretch[k] < 0) {
        const ix = n % nx, iy = (n - ix) / nx
        stretch[k] = horizontal
          ? this.runCost(xs[ix], xs[ix + 1], ys[iy], true, (nearY[iy] ??= nearLine(ys[iy], true, obstacles, others)), crossing)
          : this.runCost(ys[iy], ys[iy + 1], xs[ix], false, (nearX[ix] ??= nearLine(xs[ix], false, obstacles, others)), crossing)
      }
      return stretch[k]
    }
    // The length still to go, and the bend that still takes if the wire is not heading there.
    const h = (n: number, dir: number) => {
      const ix = n % nx, iy = (n - ix) / nx
      const dx = Math.abs(xs[ix] - last.x), dy = Math.abs(ys[iy] - last.y)
      return dx + dy + ((dir & 1 ? dy : dx) > 0 ? WIRE.turn : 0)
    }

    const open: HeapItem[] = []
    best[start * 4] = 0
    heapPush(open, h(start, 0), start * 4)
    let end = -1
    while (open.length) {
      const { f, id } = heapPop(open)
      const n = id >> 2, dir = id & 3
      const g = best[id]
      if (f >= laneCost) break
      if (f > g + h(n, dir)) continue
      if (n === goal) {
        end = id
        break
      }
      const ix = n % nx, iy = (n - ix) / nx
      for (let d = 0; d < 4; d++) {
        if (d === ((dir + 2) & 3)) continue
        if (d === 0 ? iy + 1 >= ny : d === 1 ? ix + 1 >= nx : d === 2 ? iy === 0 : ix === 0) continue
        const m = d === 0 ? n + nx : d === 1 ? n + 1 : d === 2 ? n - nx : n - 1
        let g2 = g + cost(d === 0 || d === 1 ? n : m, d === 1 || d === 3)
        if (g2 === Infinity) continue
        if (d !== dir) g2 += WIRE.turn
        if (m === goal) {
          // It goes on into the port along the flow: never back along the way in.
          if (d === 2) continue
          if (d !== 0) g2 += WIRE.turn
        }
        const next = m * 4 + d
        if (g2 < best[next]) {
          best[next] = g2
          from[next] = id
          heapPush(open, g2 + h(m, d), next)
        }
      }
    }
    if (end < 0) return lanePath

    const corners: Pt[] = [b, into, last]
    for (let id = from[end]; id >= 0; id = from[id]) {
      const n = id >> 2, ix = n % nx
      corners.push({ x: xs[ix], y: ys[(n - ix) / nx] })
    }
    corners.push(first, out, a)
    return straightened(corners.reverse())
  }

  /** The cost of a stretch along a grid line, from `u0` to `u1` at `v`; Infinity through a Card. */
  private runCost(u0: number, u1: number, v: number, horizontal: boolean, near: Near, crossing = WIRE.crossing) {
    let cost = u1 - u0
    for (const o of near.cards) {
      const lo = horizontal ? o.x : o.y, hi = lo + (horizontal ? o.width : o.height)
      const vlo = horizontal ? o.y : o.x, vhi = vlo + (horizontal ? o.height : o.width)
      if (u0 < hi && u1 > lo && v > vlo && v < vhi) return Infinity
      const c = WIRE.clearance
      // Closer costs more: along a Card's edge a wire pays the most.
      const gap = Math.max(0, vlo - v, v - vhi)
      cost += WIRE.near * (c - gap) * Math.max(0, Math.min(u1, hi + c) - Math.max(u0, lo - c))
    }
    for (const w of near.wires) {
      const lo = horizontal ? w.box.x : w.box.y, hi = lo + (horizontal ? w.box.width : w.box.height)
      if (u1 < lo || u0 > hi) continue
      for (let i = 1; i < w.pts.length; i++) {
        const su = horizontal ? w.pts[i - 1].x : w.pts[i - 1].y, sv = horizontal ? w.pts[i - 1].y : w.pts[i - 1].x
        const tu = horizontal ? w.pts[i].x : w.pts[i].y, tv = horizontal ? w.pts[i].y : w.pts[i].x
        // Half open on both sides: a crossing at a node or a corner counts once.
        if ((sv <= v) !== (tv <= v)) {
          const at = su + ((v - sv) * (tu - su)) / (tv - sv)
          if (at >= u0 && at < u1) cost += crossing
        } else if (Math.abs(sv - v) < WIRE.lane / 2 && Math.abs(tv - v) < WIRE.lane / 2) {
          cost += WIRE.overlap * Math.max(0, Math.min(u1, Math.max(su, tu)) - Math.max(u0, Math.min(su, tu)))
        }
      }
    }
    return cost
  }

  curve(a: Pt, b: Pt): WireRoute {
    const [c1, c2] = this.controls(a, b)
    const pts: Pt[] = []
    for (let i = 0; i <= 32; i++) pts.push(bezier(a, c1, c2, b, i / 32))
    return { d: `M${a.x},${a.y}C${c1.x},${c1.y} ${c2.x},${c2.y} ${b.x},${b.y}`, pts, curved: true }
  }
}

type RoutedRun = { pts: Pt[]; box: Rect; curved: boolean }
type Near = { cards: Rect[]; wires: RoutedRun[] }

/** The Cards closer to a grid line than `clearance` and the wires that reach it. */
function nearLine(v: number, horizontal: boolean, cards: Rect[], wires: RoutedRun[]): Near {
  const c = WIRE.clearance, l = WIRE.lane
  return horizontal
    ? { cards: cards.filter((o) => v > o.y - c && v < o.y + o.height + c), wires: wires.filter((w) => v >= w.box.y - l && v <= w.box.y + w.box.height + l) }
    : { cards: cards.filter((o) => v > o.x - c && v < o.x + o.width + c), wires: wires.filter((w) => v >= w.box.x - l && v <= w.box.x + w.box.width + l) }
}

/** Whether a segment goes through the inside of a Card (its edge is where ports sit). */
function segmentEnters(p: Pt, q: Pt, o: Rect) {
  let t0 = 0, t1 = 1
  const axis = (from: number, to: number, lo: number, hi: number) => {
    const d = to - from
    if (d === 0) return from > lo && from < hi
    const ta = (lo - from) / d, tb = (hi - from) / d
    t0 = Math.max(t0, Math.min(ta, tb))
    t1 = Math.min(t1, Math.max(ta, tb))
    return t0 <= t1
  }
  return axis(p.x, q.x, o.x + 2, o.x + o.width - 2) && axis(p.y, q.y, o.y + 2, o.y + o.height - 2)
}

function sortedUnique(values: number[]) {
  const sorted = [...values].sort((p, q) => p - q)
  return sorted.filter((v, i) => !i || v !== sorted[i - 1])
}

/** A path without repeated points or corners that are not corners. */
function straightened(pts: Pt[]) {
  const out: Pt[] = []
  for (const p of pts) {
    if (out.length && out[out.length - 1].x === p.x && out[out.length - 1].y === p.y) continue
    const n = out.length
    if (n >= 2 && ((out[n - 2].x === out[n - 1].x && out[n - 1].x === p.x) || (out[n - 2].y === out[n - 1].y && out[n - 1].y === p.y))) out[n - 1] = p
    else out.push(p)
  }
  return out
}

/** Binary heap on (f, id): a total order, so ties come out the same on Mac and web. */
type HeapItem = { f: number; id: number }
const less = (p: HeapItem, q: HeapItem) => p.f < q.f || (p.f === q.f && p.id < q.id)

function heapPush(heap: HeapItem[], f: number, id: number) {
  heap.push({ f, id })
  let i = heap.length - 1
  while (i > 0) {
    const up = (i - 1) >> 1
    if (!less(heap[i], heap[up])) break
    ;[heap[i], heap[up]] = [heap[up], heap[i]]
    i = up
  }
}

function heapPop(heap: HeapItem[]) {
  const top = heap[0]
  const tail = heap.pop()!
  if (heap.length) {
    heap[0] = tail
    let i = 0
    for (;;) {
      const l = 2 * i + 1, r = l + 1
      let m = i
      if (l < heap.length && less(heap[l], heap[m])) m = l
      if (r < heap.length && less(heap[r], heap[m])) m = r
      if (m === i) break
      ;[heap[i], heap[m]] = [heap[m], heap[i]]
      i = m
    }
  }
  return top
}

/** Draw the free part of each bend as a quadratic and sample it for hit testing. */
function smoothed(corners: Pt[], obstacles: Rect[]): WireRoute {
  const pts = [corners[0]]
  let d = `M${pts[0].x},${pts[0].y}`
  for (let i = 1; i + 1 < corners.length; i++) {
    const a = corners[i - 1], c = corners[i], b = corners[i + 1]
    const dx = (a.x - c.x) + (b.x - c.x), dy = (a.y - c.y) + (b.y - c.y)
    let scale = 1 / 3
    for (const r of obstacles) {
      const x = c.x + scale * dx, y = c.y + scale * dy
      if (Math.min(x, c.x) >= r.x + r.width || Math.max(x, c.x) <= r.x ||
          Math.min(y, c.y) >= r.y + r.height || Math.max(y, c.y) <= r.y) continue
      const tx = ((dx > 0 ? r.x : r.x + r.width) - c.x) / dx
      const ty = ((dy > 0 ? r.y : r.y + r.height) - c.y) / dy
      scale = Math.max(0, tx, ty)
    }
    const p = { x: c.x + (a.x - c.x) * scale, y: c.y + (a.y - c.y) * scale }
    const q = { x: c.x + (b.x - c.x) * scale, y: c.y + (b.y - c.y) * scale }
    d += `L${p.x},${p.y}`
    if (pts[pts.length - 1].x !== p.x || pts[pts.length - 1].y !== p.y) pts.push(p)
    if (scale > 0) {
      d += `Q${c.x},${c.y} ${q.x},${q.y}`
      for (let j = 1; j <= 8; j++) {
        const t = j / 8, u = 1 - t
        pts.push({ x: u * u * p.x + 2 * u * t * c.x + t * t * q.x, y: u * u * p.y + 2 * u * t * c.y + t * t * q.y })
      }
    }
  }
  const last = corners[corners.length - 1]
  pts.push(last)
  return { d: d + `L${last.x},${last.y}`, pts, curved: false }
}

function bezier(a: Pt, c1: Pt, c2: Pt, b: Pt, t: number): Pt {
  const u = 1 - t
  return {
    x: u * u * u * a.x + 3 * u * u * t * c1.x + 3 * u * t * t * c2.x + t * t * t * b.x,
    y: u * u * u * a.y + 3 * u * u * t * c1.y + 3 * u * t * t * c2.y + t * t * t * b.y,
  }
}

export const union = (a: Rect, b: Rect): Rect => {
  const x = Math.min(a.x, b.x), y = Math.min(a.y, b.y)
  return { x, y, width: Math.max(a.x + a.width, b.x + b.width) - x, height: Math.max(a.y + a.height, b.y + b.height) - y }
}

// ---- Camera ------------------------------------------------------------------------

export interface Camera {
  x: number
  y: number
  zoom: number
}

/** Frames `r` (world units) in the part of a view of `size` not covered by floating controls. */
export function fitCamera(r: Rect, size: { width: number; height: number }, insets = { top: 0, left: 0, bottom: 0, right: 0 }, maxZoom = 1.5, margin = 40): Camera | undefined {
  if (size.width <= 0 || size.height <= 0) return undefined
  const rr = { x: r.x - margin, y: r.y - margin, width: r.width + 2 * margin, height: r.height + 2 * margin }
  const w = Math.max(80, size.width - insets.left - insets.right)
  const h = Math.max(80, size.height - insets.top - insets.bottom)
  const z = Math.max(0.2, Math.min(maxZoom, Math.min(w / rr.width, h / rr.height)))
  return { zoom: z, x: insets.left + w / 2 - (rr.x + rr.width / 2) * z, y: insets.top + h / 2 - (rr.y + rr.height / 2) * z }
}
