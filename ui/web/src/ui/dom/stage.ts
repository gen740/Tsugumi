import type { StageStatus } from '../../model/canvasKit'
import { D } from '../../wire/rpc'
import { L } from '../../i18n'

export type SectionStatus = 'pending' | 'waiting' | 'running' | 'done' | 'cached' | 'reused' | 'failed' | 'cancelled' | 'skipped' | 'blocked'

export const SECTION_STATUS_LABEL: Record<SectionStatus, string> = {
  pending: L('未開始'), waiting: L('待機中'), running: L('進行中'), done: L('完了'),
  cached: L('キャッシュを利用'), reused: L('再利用'), failed: L('失敗'), cancelled: L('停止'),
  skipped: L('スキップ'), blocked: L('ブロック'),
}

/** A stage strip status as the log view shows it. */
export function sectionStatus(status: StageStatus, waiting = false): SectionStatus {
  if (status === 'notRun') return 'pending'
  if (status === 'running' && waiting) return 'waiting'
  return status
}

/** The stage circle's status that draws a section state (waiting is a running circle that waits). */
export const sectionStage = (status: SectionStatus): StageStatus => (status === 'waiting' ? 'running' : status)

/** The stage states' colours, one set for the Card's circles, the log's
 *  pipeline line and sections and the hover's stage table (theme colours,
 *  styles.css): Okabe–Ito, safe for colour-blind readers. Done is blue,
 *  cached and reused a lighter sky blue, running and waiting orange, stopped
 *  grey; failed and blocked use the red the owner chose by eye against the
 *  running orange and the done blue in both themes. Shapes and
 *  marks tell them apart as well. The same set as StagePalette in the Mac app. */
export const STAGE_COLOR: Record<SectionStatus, string> = {
  pending: 'secondary', waiting: 'stage-run', running: 'stage-run', done: 'stage-done',
  cached: 'stage-reuse', reused: 'stage-reuse', failed: 'stage-failed', cancelled: 'stage-cancelled',
  skipped: 'secondary', blocked: 'stage-failed',
}

export const colorVar = (c: string) => `var(--${c})`
export const fade = (c: string, opacity: number) => `color-mix(in srgb, ${colorVar(c)} ${Math.round(opacity * 100)}%, transparent)`

export function stageStatusTextColor(status?: SectionStatus | StageStatus): string | undefined {
  return status === 'failed' || status === 'blocked' ? colorVar(STAGE_COLOR[status]) : undefined
}

/** A Card's run state as the stage circles draw it, where one stands for it:
 *  waiting for inputs or a slot is a dashed ring, preparing and running the
 *  turning arc, succeeded filled, failed and stopped their marks, skipped the
 *  slashed grey ring, blocked the red ring with a thin cross, not run an
 *  empty ring. The same as stageLook in the Mac app. */
export function cardStateStage(state: D.CardState): { status: StageStatus; waiting: boolean } | undefined {
  switch (state) {
    case D.CardState.not_started: return { status: 'pending', waiting: false }
    case D.CardState.waiting: case D.CardState.ready: return { status: 'running', waiting: true }
    case D.CardState.preparing: case D.CardState.running: return { status: 'running', waiting: false }
    case D.CardState.succeeded: return { status: 'done', waiting: false }
    case D.CardState.failed: return { status: 'failed', waiting: false }
    case D.CardState.cancelled: return { status: 'cancelled', waiting: false }
    case D.CardState.skipped: return { status: 'skipped', waiting: false }
    case D.CardState.blocked: return { status: 'blocked', waiting: false }
    default: return undefined
  }
}

/** Measurements shared by the live canvas and static previews. */
export function dotDrawing(status: StageStatus, size: number, waiting: boolean) {
  const color = colorVar(STAGE_COLOR[sectionStatus(status, waiting)])
  const line = size * 0.15
  if (status === 'running' && waiting)
    return { ring: 'cv-dot cv-dot-waiting', width: line * 1.1, border: color } as const
  if (status === 'pending' || status === 'notRun')
    return { ring: 'cv-dot', width: line, border: fade('secondary', 0.6) } as const
  if (status === 'running')
    return { ring: 'cv-dot cv-dot-running', width: line * 1.2, border: fade('stage-run', 0.25), arc: color } as const
  const r = size / 2, hole = 'var(--control-bg)'
  const outline = status === 'skipped' || status === 'blocked' || status === 'cached'
  const ink = status === 'skipped' ? fade('secondary', 0.6) : color
  const k = size * (status === 'blocked' ? 0.19 : 0.2), o = (r - line) * 0.7071
  const d = status === 'skipped' ? `M${r - o} ${r + o}L${r + o} ${r - o}`
    : status === 'failed' || status === 'blocked' ? `M${r - k} ${r - k}L${r + k} ${r + k}M${r + k} ${r - k}L${r - k} ${r + k}`
    : status === 'cancelled' ? `M${r - size * 0.24} ${r}H${r + size * 0.24}` : undefined
  return {
    r, radius: outline ? r - line / 2 : r, fill: outline ? hole : color, stroke: outline ? ink : undefined,
    line, center: status === 'cached' ? color : status === 'reused' ? hole : undefined,
    d, ink: outline ? ink : hole, weight: line * (status === 'cancelled' ? 1.1 : status === 'blocked' ? 0.85 : 1),
  }
}
