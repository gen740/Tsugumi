// A Card as drawn in Card settings and in the demo
// player, at the screen scale `zoom`:
// fonts and spacing are multiplied by the zoom, so text stays sharp at any
// zoom and the hit areas are the geometry's. Also the wire layer.
import { CSSProperties, useEffect, useState } from 'react'
import {
  CardGeometry, CardNodeData, notRunStages, Pt, Rect, STAGE_INFO,
  markedStages, StageProgress,
} from '../model/canvasKit'
import { BoundaryPort, WireStyle } from '../model/canvas'
import { CardKey } from '../model/documentValues'
import { KIND_LABEL } from '../model/cardDefinition'
import { cardState } from '../model/cardRunState'
import { D } from '../wire/rpc'
import { Icon } from './icons'
import { CardStateMark, SECTION_STATUS_LABEL, sectionStatus, StageDot } from './statusSymbol'

import { permissionInfo } from '../model/permissions'
import { L } from '../i18n'
import { colorVar } from './dom/stage'
import { cardAppearance, portLabel, checkpointMark, runText, statusLine, portHelp, stageHelp, GEAR_PATH, wireStrokes, WIRE_DOT, WIRE_DOT_MIN, WIRE_DOT_SELECTED } from './dom/cardVisuals'

export { StageDot }
export { checkpointMark, gridStyle, runText, idleText, statusLine, type StatusLine } from './dom/cardVisuals'
export { drive } from './dom/gestures'

/** Now, again every 30 seconds while `on` (for "3 min ago"). */
function useNow(on: boolean): number {
  const [now, setNow] = useState(() => Date.now())
  useEffect(() => {
    if (!on) return
    const t = setInterval(() => setNow(Date.now()), 30_000)
    return () => clearInterval(t)
  }, [on])
  return on ? now : Date.now()
}

// ---- Card view -----------------------------------------------------------------------

export interface CardNodeProps {
  data: CardNodeData
  zoom?: number
  selected?: boolean
  /** What the guide calls this Card when it points at it ("card:<id>"). */
  guide?: string
  /** What the start Card's button does now (undefined: not offered): run, or
   *  stop while a run is on, with its tooltip. */
  start?: { stop: boolean; enabled: boolean; help: string }
  /** The root start Card: its button is what ⌘R does, and the guide's "run". */
  rootStart?: boolean
  /** The start Card's button: runs the workflow from it, or stops the run. */
  onRun?: () => void
  onStop?: () => void
  style?: CSSProperties
  className?: string
  onPointerDown?: (e: React.PointerEvent) => void
  onDoubleClick?: (e: React.MouseEvent) => void
  onContextMenu?: (e: React.MouseEvent) => void
}

function PortMark({ output, connected, recorded, zoom, style }: {
  output: boolean; connected?: boolean; recorded?: boolean; zoom: number; style?: CSSProperties
}) {
  return <span className="cv-port-mark" data-connected={connected || undefined}
    style={{ width: 8 * zoom, height: 8 * zoom, borderRadius: output ? '50%' : 1.5 * zoom, borderWidth: 1.25 * zoom, ...style }}>
    {recorded && <span className="cv-port-dot" style={{ width: 2.8 * zoom, height: 2.8 * zoom }} />}
  </span>
}

export function CardNodeView(p: CardNodeProps) {
  const { data } = p
  const z = p.zoom ?? 1
  const s = (v: number) => v * z
  const font = (size: number) => size * z
  const g = new CardGeometry(data)
  const o = g.outlineRect
  const outline = g.outline({ x: o.x * z, y: o.y * z, width: o.width * z, height: o.height * z })
  const selected = !!p.selected
  const { fill, border, label } = cardAppearance(data, selected)
  const draft = data.kind === 'draft'
  const w = s(g.size.width), h = s(g.size.height)
  return (
    <div className={`cv-card ${p.className ?? ''}`} style={{ width: w, height: h, ...p.style }} data-guide={p.guide} role="group" aria-label={label}
      onPointerDown={p.onPointerDown} onDoubleClick={p.onDoubleClick} onContextMenu={p.onContextMenu}>
      <svg className="cv-card-fill" width={w} height={h}>
        <path d={outline} fill={fill} style={{ filter: `drop-shadow(0 1px ${selected ? 4 : 1.5}px rgba(0,0,0,${selected ? 0.2 : 0.07}))` }} />
      </svg>
      {g.shape === 'card' ? <CardBody p={p} g={g} /> : g.shape === 'start' ? <StartBody p={p} g={g} />
        : g.shape === 'checkpoint' ? <CheckpointBody p={p} g={g} /> : <RoutingBody data={data} g={g} z={z} />}
      <svg className="cv-card-stroke" width={w} height={h}>
        <path d={outline} fill="none" stroke={border} strokeWidth={s(selected ? 2.4 : 1)} strokeDasharray={draft ? `${5 * z} ${3 * z}` : undefined} />
      </svg>
      <PortLabels data={data} g={g} z={z} />
      {!!data.openComments && (
        <button type="button" className="cv-comments" disabled aria-label={L('未解決のコメント {0} 件', data.openComments)}
          title={L('未解決のコメント {0} 件', data.openComments)} {...stopping}
          style={{ left: (o.x + o.width) * z, top: o.y * z, fontSize: font(9.5), height: s(15), minWidth: s(15), padding: `0 ${s(4)}px`, gap: s(2), borderRadius: s(8) }}>
          <Icon name="bubble.left" size={font(9)} />{data.openComments}
        </button>
      )}
      {[...data.inputs.map((x) => [x, false] as const), ...data.outputs.map((x) => [x, true] as const)].map(([port, output]) => {
        const pt = g.port(port.name, output)
        const hit = g.portHitSize(z)
        return (
          <div key={(output ? 'o:' : 'i:') + port.name} className="cv-port"
            style={{ left: s(pt.x) - hit / 2, top: s(pt.y) - hit / 2, width: hit, height: hit }}
            title={portHelp(port, output)}>
            <PortMark output={output} connected={port.connected} recorded={port.recorded} zoom={z} />
          </div>
        )
      })}
    </div>
  )
}

const stopping = {
  onPointerDown: (e: React.PointerEvent) => e.stopPropagation(),
  onDoubleClick: (e: React.MouseEvent) => e.stopPropagation(),
}

function CardBody({ p, g }: { p: CardNodeProps; g: CardGeometry }) {
  const { data } = p
  const z = p.zoom ?? 1
  const s = (v: number) => v * z
  const font = (size: number) => size * z
  const rt = runText(data)
  const permissions = data.permissions?.map((p) => (
    <Icon key={p} name={permissionInfo(p).icon} size={font(10)} title={permissionInfo(p).label}
      style={{ color: p === 'sandbox_off' ? 'var(--orange)' : 'var(--secondary)', flex: 'none' }} />
  ))
  return (
    <div className="cv-card-body" style={{ width: s(g.cardWidth) }}>
      <div style={{ height: s(g.topLabels) }} />
      {g.face ? <CardFace p={p} g={g} marks={<>{permissions}{data.warnings.length ? <Icon name="exclamationmark.triangle.fill" size={font(10)}
        style={{ color: 'var(--yellow)', flex: 'none' }} title={data.warnings.join('\n')} /> : null}</>} />
        : g.untitled ? <div style={{ height: s(g.headerRow), flex: 'none' }} /> : <div className="cv-card-header" style={{ height: s(CardGeometry.header), padding: `0 ${s(9)}px`, gap: s(6) }}>
        <span className="secondary cv-center" style={{ width: s(15) }}><Icon name={data.symbol ?? 'xmark.octagon'} size={font(12)} /></span>
        <span className="cv-title" style={{ fontSize: font(12) }}>{data.untitled ? data.summary?.split('\n')[0] ?? data.title : data.title}</span>
        <span style={{ flex: 1, minWidth: s(2) }} />
        {permissions}
        {data.errors.length ? <Icon name="xmark.octagon.fill" size={font(11)} style={{ color: 'var(--stage-failed)' }} title={data.errors.join('\n')} />
          : data.warnings.length ? <Icon name="exclamationmark.triangle.fill" size={font(11)} style={{ color: 'var(--yellow)' }} title={data.warnings.join('\n')} /> : null}
        {data.state !== undefined && data.state !== D.CardState.not_started && (
          <span className="cv-state" style={{ fontSize: font(10), gap: s(2) }} title={rt ?? cardState(data.state).label}>
            <CardStateMark state={data.state} size={s(9)} />
            {data.invocation > 0n && <span className="secondary mono-digits">#{String(data.invocation)}</span>}
          </span>
        )}
      </div>}
      {g.draft && (
        <div className={`cv-draft-text secondary${data.summary ? '' : ' placeholder'}`}
          style={{ height: s(g.draftRow), padding: `0 ${s(10)}px`, fontSize: font(11), lineHeight: `${s(14)}px` }}>
          <span>{data.summary ?? L('ダブルクリックで内容を書く')}</span>
        </div>
      )}
      {g.summary && data.summary && (
        <div className="cv-summary" title={data.summary}
          style={{ fontSize: font(10), height: s(CardGeometry.summaryRow), padding: `0 ${s(10)}px`, color: colorVar(cardState(D.CardState.failed).color) }}>{data.summary}</div>
      )}
    </div>
  )
}

/** An ordinary Card: its name (two lines at most) and its status line, with
 *  the stage circles on the right. The marks sit beside the name's first line. */
function CardFace({ p, g, marks }: { p: CardNodeProps; g: CardGeometry; marks: JSX.Element }) {
  const { data } = p
  const z = p.zoom ?? 1
  const s = (v: number) => v * z
  const font = (size: number) => size * z
  const line = statusLine(data, useNow(data.state === D.CardState.succeeded))
  return (
    <div className="cv-face" style={{ height: s(CardGeometry.face), padding: `0 ${s(9)}px 0 ${s(10)}px`, gap: s(8) }}>
      <div className="cv-face-text" style={{ gap: s(1) }}>
        <div className="cv-face-name" style={{ gap: s(4) }}>
          <span className="cv-name" style={{ fontSize: font(12), lineHeight: `${s(15)}px`, maxHeight: s(30) }}>{data.title}</span>
          <span className="cv-face-marks" style={{ gap: s(4), height: s(15) }}>{marks}</span>
        </div>
        <span className="cv-ellipsis cv-status-line" title={line.hover} style={{ fontSize: font(10), lineHeight: `${s(13)}px`, color: colorVar(line.color),
            // Too small to read, it keeps its room (the name stays where it is).
            visibility: font(10) < CardGeometry.minText ? 'hidden' : undefined }}>{line.text}</span>
      </div>
      {g.stages ? <StageDots progress={markedStages(data.stage && data.invocation > 0n ? data.stage : notRunStages(true), data.state)} zoom={z} />
        : data.kind === 'subgraph' ? <span className="secondary cv-center"><Icon name={data.symbol ?? 'link'} size={font(10)} /></span> : null}
    </div>
  )
}

/** Its name and a small run button (stop while a run is on); the run's state beside the name. */
function StartBody({ p, g }: { p: CardNodeProps; g: CardGeometry }) {
  const { data } = p
  const z = p.zoom ?? 1
  const s = (v: number) => v * z
  const font = (size: number) => size * z
  const o = g.outlineRect
  // The last state as one stage circle (not run: an empty ring); the run gear while it is under way.
  const st = data.state ?? D.CardState.not_started
  const underWay = st === D.CardState.waiting || st === D.CardState.ready || st === D.CardState.preparing || st === D.CardState.running
  const stop = p.start?.stop ?? false
  const help = p.start?.help ?? L('ここから Workflow を実行')
  return (
    <div className="cv-card-body cv-start" style={{ width: s(o.width), height: s(o.height), padding: `0 ${s(7)}px`, gap: s(6) }}>
      <button type="button" className={'cv-start-run' + (stop ? ' cv-start-stop' : '')} style={{ width: s(20), height: s(20) }}
        disabled={!p.start?.enabled} title={help} aria-label={stop ? L('停止') : L('実行')} data-guide={p.rootStart ? 'run' : undefined} {...stopping}
        onClick={(e) => { e.stopPropagation(); if (stop) p.onStop?.(); else p.onRun?.() }}>
        <Icon name={stop ? 'stop.fill' : 'play.fill'} size={font(9)} />
      </button>
      <span className="cv-title" style={{ fontSize: font(12) }}>{data.title}</span>
      <span style={{ flex: 1 }} />
      <span className="cv-start-status" title={cardState(st).label}>
        {underWay ? <RunGear size={s(11)} /> : <CardStateMark state={st} size={s(9)} />}
      </span>
    </div>
  )
}

/** A flag, its name and, after a run, when it was reached ("届かず" when an
 *  upstream failure kept the run from it). */
function CheckpointBody({ p, g }: { p: CardNodeProps; g: CardGeometry }) {
  const { data } = p
  const z = p.zoom ?? 1
  const s = (v: number) => v * z
  const font = (size: number) => size * z
  const o = g.outlineRect
  const st = data.state ?? D.CardState.not_started
  const underWay = st === D.CardState.waiting || st === D.CardState.ready || st === D.CardState.preparing || st === D.CardState.running
  const mark = checkpointMark(data)
  return (
    <div className={'cv-card-body cv-start cv-checkpoint' + (mark?.reached ? ' cv-checkpoint-reached' : '')}
      style={{ width: s(o.width), height: s(o.height), padding: `0 ${s(10)}px`, gap: s(6) }}>
      <Icon name={data.symbol ?? 'flag'} size={font(11)} />
      <span className="cv-title" style={{ fontSize: font(12) }}>
        {data.title}{mark && <span className={mark.reached ? 'cv-checkpoint-time' : 'secondary'}> · {mark.text}</span>}
      </span>
      <span style={{ flex: 1 }} />
      {underWay && <span className="cv-start-status"><RunGear size={s(11)} /></span>}
    </div>
  )
}

/** The Card's icon, coloured by the state; name and details on hover. */
function RoutingBody({ data, g, z }: { data: CardNodeData; g: CardGeometry; z: number }) {
  const o = g.outlineRect
  const center = g.iconCenter({ x: o.x * z, y: o.y * z, width: o.width * z, height: o.height * z })
  const color = data.state === undefined || data.state === D.CardState.not_started ? 'var(--secondary)' : colorVar(cardState(data.state).color)
  const rt = runText(data)
  const size = 10 * z
  return (
    <span className="cv-routing-icon" style={{ left: center.x - size / 2, top: center.y - size / 2, color }}
      title={data.title + ' · ' + KIND_LABEL[data.kind] + (rt ? ' · ' + rt : '')}>
      <Icon name={data.symbol ?? 'xmark.octagon'} size={size} />
    </span>
  )
}

/** Port names centred on their ports; hidden when there is no room or they would be too small to read (the whole name and type then show on hover). */
function PortLabels({ data, g, z }: { data: CardNodeData; g: CardGeometry; z: number }) {
  const font = (size: number) => size * z
  const out: JSX.Element[] = []
  // Too small to read, they are left out (the name and type stay on hover).
  if (font(9.5) < CardGeometry.minText) return <>{out}</>
  for (const [list, output] of [[data.inputs, false], [data.outputs, true]] as const) {
    if (!g.showLabels(!output)) continue
    for (const p of list) {
      const style = portLabel(g, p.name, output, z)
      out.push(<span key={(output ? 'o:' : 'i:') + p.name} className="cv-port-label secondary" style={{ ...style, fontSize: font(9.5) }}>{p.name}</span>)
    }
  }
  return <>{out}</>
}

/** What a run is doing as a gear in the running colour: it steps one tooth at
 *  a time (an eased 45° turn, then a hold). Still and dimmed while the run
 *  only waits (for a worker slot or its Nix store); still with reduced motion
 *  (canvas.css). The same drawing and timing as RunGear in the Mac app. */
export function RunGear({ size = 15, waiting = false }: { size?: number; waiting?: boolean }) {
  return (
    <svg className={'run-gear' + (waiting ? ' run-gear-waiting' : '')} width={size} height={size} viewBox="-12 -12 24 24" aria-hidden>
      <path d={GEAR_PATH} fill="var(--stage-run)" fillRule="evenodd" />
    </svg>
  )
}

function StageDots({ progress, zoom = 1 }: { progress: StageProgress; zoom?: number }) {
  const s = (v: number) => v * zoom
  return (
    <div className="cv-dots" style={{ gap: s(4) }}>
      {progress.items.map((item) => {
        const waits = item.waiting === true
        return (
          <button key={item.stage} type="button" className="cv-stage" disabled title={stageHelp(item, false, waits)}
            aria-label={STAGE_INFO[item.stage].label + L('：') + SECTION_STATUS_LABEL[sectionStatus(item.status, waits)]}>
            <StageDot status={item.status} size={s(9)} waiting={waits} />
          </button>
        )
      })}
    </div>
  )
}

// ---- Wires ------------------------------------------------------------------------------------

export interface WireDraw {
  drawProgress?: number
  /** Screen units. */
  d: string
  style: WireStyle
  /** A wire to or from a Draft is dotted, whatever its style. */
  dotted?: boolean
  executionList?: boolean
  countLabel?: string
  countAt?: Pt
  fork?: Pt
}

/** Wires drawn at screen scale; active wires move while a run is going on. */
export function WireLayer({ wires, animate = false, zoom = 1, width, height }: { wires: WireDraw[]; animate?: boolean; zoom?: number; width: number; height: number }) {
  const anyActive = animate && wires.some((w) => w.style === 'active')
  const { w, stroke } = wireStrokes(zoom, anyActive)
  return (
    <svg className="cv-wires" width={Math.max(1, width)} height={Math.max(1, height)} aria-hidden>
      {wires.map((wire, i) => {
        const st = stroke[wire.style]
        const thick = st.width + (wire.executionList ? 2.8 : 0)
        return (
          <g key={i}>
            <path d={wire.d} fill="none" stroke={st.color} strokeWidth={wire.dotted ? Math.max(thick, WIRE_DOT_MIN) : thick} strokeLinecap="round" strokeLinejoin="round"
              pathLength={wire.drawProgress === undefined ? undefined : 1}
              strokeDasharray={wire.drawProgress !== undefined ? `${wire.drawProgress} 1` : wire.dotted ? (wire.style === 'selected' ? WIRE_DOT_SELECTED : WIRE_DOT) : st.dash} className={wire.style === 'active' && anyActive ? 'cv-wire-moving' : undefined} />
            {wire.fork && <circle cx={wire.fork.x} cy={wire.fork.y} r={Math.max(2, w * 1.6)} fill={st.color} />}
            {wire.countLabel && wire.countAt && <text x={wire.countAt.x} y={wire.countAt.y - 7} textAnchor="middle"
              fill="var(--label)" stroke="var(--window-bg)" strokeWidth={3} paintOrder="stroke" className="mono"
              fontSize={11}>{wire.countLabel}</text>}
          </g>
        )
      })}
    </svg>
  )
}

// ---- Card in Card boundary -------------------------------------------------------------------

/** A bar standing for the outer Card's inputs (above) or outputs (below)
 *  inside a Card in Card: public name, type and the inner port it maps to. */
export function BoundaryBarView({ title, ports, input, zoom, rect, style, cardTitle, onPointerDown }: {
  title: string; ports: BoundaryPort[]; input: boolean; zoom: number; rect: Rect; style: CSSProperties; cardTitle: (card: CardKey) => string; onPointerDown: (e: React.PointerEvent) => void
}) {
  const mark = 8 * zoom
  return (
    <div className="cv-boundary" style={{ ...style, borderRadius: 8 * zoom, borderWidth: zoom }} title={L('ドラッグで移動できます')} onPointerDown={onPointerDown}
      aria-label={title + ': ' + ports.map((p) => p.name).join(', ')}>
      <span className="cv-boundary-title" style={{ fontSize: 9.5 * zoom, left: 8 * zoom, top: 3 * zoom, gap: 4 * zoom }}>
        <Icon name={input ? 'arrow.down.to.line' : 'arrow.down.to.line.compact'} size={9.5 * zoom} />{title}
      </span>
      {ports.map((p, i) => {
        const x = (p.point.x - rect.x) * zoom
        return (
          <span key={i}>
            <span className="cv-boundary-port" style={{ left: x - 52 * zoom, width: 104 * zoom, top: (rect.height * zoom) / 2 + 5 * zoom,
                // Too small to read, the names are left out (they stay on hover).
                visibility: 10 * zoom < CardGeometry.minText ? 'hidden' : undefined }}
              title={p.inner ? L('内部の接続先: {0}.{1}', cardTitle(p.inner[0]), p.inner[1]) : L('内部の接続先が未設定です')}>
              <span style={{ fontSize: 10 * zoom, fontWeight: 500 }}>{p.name}</span>
              {p.type && <span className="mono secondary" style={{ fontSize: 8 * zoom }}>{p.type}</span>}
            </span>
            <PortMark output={input} connected={!!p.inner} recorded={p.recorded} zoom={zoom}
              style={{ position: 'absolute', left: x - mark / 2, top: (input ? rect.height * zoom : 0) - mark / 2 }} />
          </span>
        )
      })}
    </div>
  )
}
