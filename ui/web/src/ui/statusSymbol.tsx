// The state of a stage as the Card's stage circle (StageDot): the Card's
// face, the log view's pipeline line and sections, the hover's stage table
// and the Card state marks use the same shapes and palette.
import { StageStatus } from '../model/canvasKit'
import { cardState } from '../model/cardRunState'
import { D } from '../wire/rpc'
import { Icon } from './icons'

import { cardStateStage, colorVar, dotDrawing, sectionStage, type SectionStatus, SECTION_STATUS_LABEL } from './dom/stage'
export { cardStateStage, sectionStatus, type SectionStatus, SECTION_STATUS_LABEL, stageStatusTextColor } from './dom/stage'

/** One stage circle: an empty ring before it is reached, a spinning arc while
 *  it runs, a dashed ring while it waits (for the worker). Once it ended a
 *  shape says how, not the colour alone: done is filled, cached a ring with a
 *  dot, reused filled with a hole, failed filled with a cross, stopped filled
 *  with a bar. A stage that never ran because the Card was skipped is the
 *  grey empty ring with a slash; because it was blocked, a red ring with a
 *  thin red cross. The same geometry as StageDot in the Mac app. `size` is
 *  the diameter. */
export function StageDot({ status, size, waiting = false }: { status: StageStatus; size: number; waiting?: boolean }) {
  const dot = dotDrawing(status, size, waiting)
  if ('ring' in dot) return <span className={dot.ring} style={{
    width: size, height: size, borderWidth: dot.width, borderColor: dot.border,
    borderTopColor: dot.arc, borderRightColor: dot.arc,
  }} />
  const { r, fill, stroke, line, radius, center, d, ink, weight } = dot
  return (
    <svg className={`cv-dot-mark cv-dot-${status}`} width={size} height={size} viewBox={`0 0 ${size} ${size}`} aria-hidden>
      <circle cx={r} cy={r} r={radius} fill={fill} stroke={stroke} strokeWidth={stroke ? line : undefined} />
      {center && <circle cx={r} cy={r} r={size * 0.2} fill={center} />}
      {d && <path d={d} stroke={ink} strokeWidth={weight} strokeLinecap="round" />}
    </svg>
  )
}

/** A section's state as the stage circle draws it; `size` is the diameter. */
export function StatusSymbol({ status, size = 11 }: { status: SectionStatus; size?: number }) {
  return (
    <span className="status-symbol" role="img" aria-label={SECTION_STATUS_LABEL[status]} style={{ width: size, height: size }}>
      <StageDot status={sectionStage(status)} size={size} waiting={status === 'waiting'} />
    </span>
  )
}

/** A Card's state mark (the sidebar's Card list, the Card's header): the
 *  stage circle for the state, sized for the place. */
export function CardStateMark({ state, size }: { state: D.CardState; size: number }) {
  const look = cardStateStage(state)
  const cs = cardState(state)
  if (!look) return <Icon name={cs.icon} size={size} style={{ color: colorVar(cs.color) }} />
  return (
    <span className="status-symbol" role="img" aria-label={cs.label} style={{ width: size, height: size }}>
      <StageDot status={look.status} size={size} waiting={look.waiting} />
    </span>
  )
}
