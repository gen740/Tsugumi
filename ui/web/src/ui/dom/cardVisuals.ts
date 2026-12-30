import { CardGeometry, currentStage, failedStage, STAGE_INFO, type Camera, type CardNodeData, type PortData, type StageItem } from '../../model/canvasKit'
import type { WireStyle } from '../../model/canvas'
import { KIND_LABEL } from '../../model/cardDefinition'
import { cardState } from '../../model/cardRunState'
import { formatDuration, formatShortDuration, relativeAge } from '../../model/format'
import { plainText } from '../../model/terminalText'
import { D } from '../../wire/rpc'
import { L, language } from '../../i18n'
import { fade, SECTION_STATUS_LABEL, sectionStatus } from './stage'

// ---- Texts ------------------------------------------------------------------------

/** "Invocation #3 · Succeeded" and the like; undefined before the first invocation. */
export function runText(d: CardNodeData): string | undefined {
  if (d.executionList && d.state !== undefined) return cardState(d.state).label + (d.runMark ? ` · ${d.runMark}` : '')
  if (d.state === undefined || d.invocation <= 0n) return d.runMark
  let s = L('実行 #{0}', d.invocation)
  const cur = currentStage(d.stage)
  if (d.activity) {
    s += ' · ' + d.activity
  } else if (cur && (d.state === D.CardState.running || d.state === D.CardState.preparing)) {
    s += ' · ' + STAGE_INFO[cur.stage].active
  } else {
    s += ' · ' + cardState(d.state).label
    if (d.state === D.CardState.succeeded && d.runContinues) s += L('（次の入力を待てます）')
  }
  return s + (d.runMark ? ` · ${d.runMark}` : '')
}

/** Plain status for a Card that did not run in this run. */
export function idleText(d: CardNodeData): string {
  if (d.kind === 'draft') return L('未実装（Draft）')
  if (d.kind === 'invalid') return L('定義エラー')
  if (d.state !== undefined && d.state !== D.CardState.not_started) return cardState(d.state).label
  return L('未実行（0 回）')
}

/** The first line of a diagnostic that says something: blank lines and a bare "error:" prefix are skipped. */
function firstMeaningfulLine(text: string): string {
  for (const raw of plainText(text).split('\n')) {
    let line = raw.trim()
    if (line.toLowerCase().startsWith('error:')) line = line.slice(6).trim()
    if (line) return line
  }
  return ''
}

/** A Card's status line: its text and colour (a colour name of the theme),
 *  and what its hover says, when more than the line. */
export interface StatusLine { text: string; color: string; hover?: string }

/** The one line under a Card's name: what it is doing now, how its last
 *  invocation ended, or the gist of its failure. Always one line, so the
 *  Card's size never changes with its state. */
export function statusLine(d: CardNodeData, now = Date.now()): StatusLine {
  const failedColor = cardState(D.CardState.failed).color
  const st = d.state
  // No worker could be chosen (core failure stage=worker_selection): the Card
  // never started, and the hover says each worker's reason.
  if (st === D.CardState.failed && d.notStarted !== undefined) {
    return { text: L('worker を選べず未開始'), color: failedColor, hover: d.notStarted || undefined }
  }
  if (st === D.CardState.blocked) return { text: L('上流で停止'), color: 'secondary', hover: d.failure }
  if (st === D.CardState.failed) {
    let text = (d.failure !== undefined ? firstMeaningfulLine(d.failure) : '') || cardState(st).label
    const stage = d.stage?.failedPart ?? failedStage(d.stage)?.stage
    if (stage !== undefined && STAGE_INFO[stage].name !== text) text = STAGE_INFO[stage].name + ': ' + text
    return { text, color: failedColor }
  }
  if (d.errors.length && (st === undefined || st === D.CardState.not_started)) return { text: firstMeaningfulLine(d.errors[0]), color: failedColor }
  if (d.executionList) return { text: st === undefined ? idleText(d) : cardState(st).label, color: st === undefined ? 'secondary' : cardState(st).color }
  if (st === undefined || st === D.CardState.not_started) return { text: d.result ?? L('未実行'), color: 'secondary' }
  switch (st) {
    case D.CardState.running:
    case D.CardState.preparing: {
      const items = d.stage?.items ?? []
      const index = items.findIndex(item => item.status === 'running')
      const cur = items[index]
      const text = d.activity ?? (cur ? STAGE_INFO[cur.stage].active : cardState(st).label)
      return { text: index >= 0 ? `${index + 1}/${items.length} ${text}` : text, color: cardState(st).color }
    }
    case D.CardState.succeeded: {
      let text = d.reusedOutput ? L('出力を再利用') : cardState(st).label
      if (d.invocation > 1n) text += ` ×${d.invocation}`
      if (!d.reusedOutput && d.seconds !== undefined) text += ' · ' + formatShortDuration(d.seconds)
      return { text, color: 'secondary', hover: d.endedAt === undefined ? undefined : relativeAge(d.endedAt, now) }
    }
    case D.CardState.skipped: return { text: cardState(st).label, color: 'secondary' }
    default: return { text: cardState(st).label, color: cardState(st).color }
  }
}

// Keep these decisions identical for the live canvas and the scaled previews.
function faceState(data: CardNodeData) {
  const state = data.state ?? D.CardState.not_started
  return data.kind === 'invalid' || (data.errors.length && state === D.CardState.not_started) ? D.CardState.failed : state
}

export function faceDisplay(data: CardNodeData) {
  const st = faceState(data)
  const compact = !data.result && !data.executionList && !data.reusedOutput &&
    (st === D.CardState.not_started || st === D.CardState.succeeded)
  const stages = st === D.CardState.running || st === D.CardState.preparing || st === D.CardState.failed
  const mark = st === D.CardState.succeeded ? (data.reusedOutput ? '↺' : '✓')
    : st === D.CardState.not_started ? '○' : st === D.CardState.blocked ? '⊘'
    : st === D.CardState.failed ? '×' : st === D.CardState.cancelled ? '■'
    : st === D.CardState.skipped ? '↷' : '◷'
  return { compact, stages, mark, color: st === D.CardState.blocked ? 'secondary' : cardState(st).color }
}

/** What a checkpoint pill says of the latest run: when it was reached, that an
 *  upstream failure kept the run from reaching it, or nothing. */
export function checkpointMark(data: Pick<CardNodeData, 'state' | 'endedAt'>):
  { text: string; reached: boolean } | undefined {
  if (data.state === D.CardState.succeeded && data.endedAt !== undefined)
    return { text: new Date(data.endedAt).toLocaleTimeString(language(), { hour: '2-digit', minute: '2-digit' }), reached: true }
  if (data.state === D.CardState.blocked) return { text: L('届かず'), reached: false }
  return undefined
}

export function portHelp(p: PortData, output: boolean): string {
  let s = (output ? L('出力 ') : L('入力 ')) + p.name
  if (p.typeName) s += ` : ${p.typeName}`
  return s
}

// ---- Stage circles -----------------------------------------------------------------------

export function stageHelp(item: StageItem, tappable: boolean, waiting = false): string {
  let t = STAGE_INFO[item.stage].label + L('：') + SECTION_STATUS_LABEL[sectionStatus(item.status, waiting)]
  if (item.seconds !== undefined) t += ' · ' + formatDuration(item.seconds)
  if (item.status === 'failed' || item.status === 'cancelled') t += L('（クリックでこの段階のログ）')
  else if (tappable && item.status !== 'pending') t += L('（クリックでログ）')
  return t
}

/** Eight teeth, outer radius 10, teeth 2.6 deep, a hole of 3.2, in a box of 24 (as RunGearShape in the Mac app). */
export const GEAR_PATH = (() => {
  const at = (r: number, deg: number) => {
    const a = (deg - 90) * Math.PI / 180
    return `${(r * Math.cos(a)).toFixed(3)} ${(r * Math.sin(a)).toFixed(3)}`
  }
  const teeth = Array.from({ length: 8 }, (_, i) => {
    const a = i * 45
    return [at(7.4, a - 13), at(10, a - 8), at(10, a + 8), at(7.4, a + 13)].join('L')
  }).join('L')
  return `M${teeth}Z M3.2 0A3.2 3.2 0 1 0 -3.2 0A3.2 3.2 0 1 0 3.2 0Z`
})()

/** A Draft's wires: round dots, spaced so that they flow without a jump at the
 *  phase of the active wires' dashes (a whole number per period, cv-dash), and
 *  never smaller than can be seen on a Canvas zoomed out. */
export const WIRE_DOT = `0 ${14 / 3}`
/** A selected wire is thicker: further apart, its dots still read as dots. */
export const WIRE_DOT_SELECTED = `0 ${14 / 2}`
export const WIRE_DOT_MIN = 2.2

export function wireStrokes(zoom: number, anyActive: boolean) {
  const w = Math.max(1, 1.6 * Math.min(1.4, zoom))
  const stroke: Record<WireStyle, { color: string; width: number; dash?: string }> = {
    normal: { color: fade('secondary', 0.75), width: w },
    carried: { color: fade('orange', 0.8), width: w + 0.4 },
    active: { color: 'var(--orange)', width: w + 0.6, dash: anyActive ? '8 6' : undefined },
    selected: { color: 'var(--accent)', width: w + 1.4 },
  }
  return { w, stroke }
}

/** Dot grid behind a canvas. */
export function gridStyle(camera: Camera, show: boolean, size: number) {
  const step = size * camera.zoom
  if (!show || step < 6) return {}
  const mod = (v: number) => ((v % step) + step) % step
  return {
    backgroundImage: 'radial-gradient(circle at 0.8px 0.8px, var(--grid-dot) 0.8px, transparent 1px)',
    backgroundSize: `${step}px ${step}px`,
    backgroundPosition: `${mod(camera.x)}px ${mod(camera.y)}px`,
  }
}

export function cardAppearance(data: CardNodeData, selected: boolean) {
  const fill = data.recordingSurface === 'recordedUpstream' ? 'var(--card-saved-sources)'
    : data.recordingSurface === 'unrecordedUpstream' || data.recordingSurface === 'residentWorker' ? 'var(--card-live-sources)' : 'var(--card-normal)'
  const state = faceState(data)
  const border = selected ? 'var(--accent)'
    : state === D.CardState.preparing || state === D.CardState.running || state === D.CardState.failed
    ? fade(cardState(state).color, 0.7) : data.kind === 'draft' ? fade('secondary', 0.7) : 'none'
  const parts = [`Card ${data.title}`, KIND_LABEL[data.kind], runText(data) ?? idleText(data)]
  if (data.reusedOutput) parts.push(L('出力を再利用'))
  if (data.summary) parts.push(data.summary)
  if (data.errors.length) parts.push(data.errors.join(' '))

  return { fill, border, label: parts.join(', ') }
}

export function portLabel(g: CardGeometry, name: string, output: boolean, zoom: number): {
  left: number; top: number; width: number; textAlign: 'left' | 'right' | 'center'
} {
  const s = (v: number) => v * zoom
  const pt = g.port(name, output)
  const w = g.spacing(!output)
  if (g.shape === 'card') {
    // Inside an ordinary Card: below its input, above its output.
    const half = CardGeometry.portRow / 2 + 0.5
    return { left: s(pt.x - w / 2), top: s(pt.y + (output ? -half : half)), width: s(w), textAlign: 'center' }
  } else {
    // Beside the port of a routing Card, so the wire (vertical at the port) never runs through the name.
    const left = pt.x < g.outlineRect.x + g.outlineRect.width / 2 - 1 && g.spacing(!output) < 70
    const lw = Math.max(CardGeometry.minLabel, Math.min(w, 80))
    const dy = output ? CardGeometry.portRow / 2 : -CardGeometry.portRow / 2
    const x = left ? pt.x - 6 - lw : pt.x + 6
    return { left: s(x), top: s(pt.y + dy), width: s(lw), textAlign: left ? 'right' : 'left' }
  }
}
