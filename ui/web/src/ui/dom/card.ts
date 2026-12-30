// Canvas elements use workflow coordinates. The parent applies the camera once.
import { L } from '../../i18n'
import { CardGeometry, type CardNodeData, markedStages, NEW_PORT, notRunStages, STAGE_INFO, type StageStatus, type PortData } from '../../model/canvasKit'
import { cardState } from '../../model/cardRunState'
import { KIND_LABEL } from '../../model/cardDefinition'
import { permissionInfo } from '../../model/permissions'
import { D } from '../../wire/rpc'
import { attr, html, lineIcon, svg, text } from './elements'
import { cardAppearance, faceDisplay, checkpointMark, GEAR_PATH, portHelp, portLabel, runText, stageHelp, statusLine } from './cardVisuals'
import { cardStateStage, colorVar, dotDrawing, sectionStatus, SECTION_STATUS_LABEL } from './stage'

export function stageDot(status: StageStatus, waiting = false, size = 9) {
  const dot = dotDrawing(status, size, waiting)
  if ('ring' in dot) {
    const el = html('span', dot.ring)
    Object.assign(el.style, { width: size + 'px', height: size + 'px', borderWidth: dot.width + 'px', borderColor: dot.border, borderTopColor: dot.arc, borderRightColor: dot.arc })
    return el
  }
  const { r, radius, fill, stroke, line, center, d, ink, weight } = dot
  const el = svg('svg', { class: 'cv-dot-mark cv-dot-' + status, width: size, height: size, 'aria-hidden': 'true' })
  const circle = svg('circle', { cx: r, cy: r, r: radius, fill })
  if (stroke) {
    attr(circle, 'stroke', stroke)
    attr(circle, 'stroke-width', line)
  }
  el.append(circle)
  if (center) el.append(svg('circle', { cx: r, cy: r, r: size * 0.2, fill: center }))
  if (d) el.append(svg('path', { d, stroke: ink, 'stroke-width': weight, 'stroke-linecap': 'round' }))
  return el
}

export function portMark(output: boolean, connected?: boolean, recorded?: boolean) {
  const mark = html('span', 'cv-port-mark')
  mark.toggleAttribute('data-connected', !!connected)
  if (output) mark.style.borderRadius = '50%'
  if (recorded) mark.append(html('span', 'cv-port-dot'))
  return mark
}

function ports(el: HTMLElement, data: CardNodeData, g: CardGeometry, editable: boolean) {
  for (const output of [false, true]) {
    const list = output ? data.outputs : data.inputs
    const add = (port?: PortData) => {
      const pt = port ? g.port(port.name, output) : g.newPort(output)
      if (!pt) return
      const hit = html('div', 'cv-port' + (editable ? ' connectable' : ''))
      hit.dataset.port = port?.name ?? NEW_PORT
      hit.dataset.output = String(output)
      hit.style.left = pt.x + 'px'
      hit.style.top = pt.y + 'px'
      if (g.shape !== 'card') hit.classList.add('compact')
      if (port) {
        hit.title = portHelp(port, output) + (!editable ? '' : output ? L('（ドラッグして入力ポートへ接続）') : L('（ドラッグして出力ポートへ接続）'))
        hit.append(portMark(output, port.connected, port.recorded))
        if (g.showLabels(!output)) {
          const label = html('span', 'cv-port-label secondary', port.name)
          if (g.face && list.length === 1) label.classList.add('cv-single-port')
          const { left, top, width, textAlign } = portLabel(g, port.name, output, 1)
          Object.assign(label.style, { left: left + 'px', top: top + 'px', width: width + 'px', textAlign })
          el.append(label)
        }
      } else {
        hit.title = output ? L('ドラッグして次の Card へ接続（出力は線に合わせて作られます）') : L('ドラッグして前の Card から接続（入力は線に合わせて作られます）')
        hit.append(html('span', 'cv-port-new'))
      }
      el.append(hit)
    }
    list.forEach(add)
    if (editable && !list.length) add()
  }
}

function marks(el: HTMLElement, data: CardNodeData, face: boolean) {
  for (const p of data.permissions ?? []) {
    const info = permissionInfo(p)
    const mark = lineIcon(info.icon, 10, info.label)
    mark.style.color = p === 'sandbox_off' ? 'var(--orange)' : 'var(--secondary)'
    el.append(mark)
  }
  const error = !face && data.errors.length
  if (error || data.warnings.length) {
    const mark = lineIcon(error ? 'xmark.octagon.fill' : 'exclamationmark.triangle.fill', face ? 10 : 11,
      (error ? data.errors : data.warnings).join('\n'))
    mark.style.color = error ? 'var(--stage-failed)' : 'var(--yellow)'
    el.append(mark)
  }
}

function face(data: CardNodeData, g: CardGeometry) {
  const el = html('div', 'cv-face')
  el.style.height = CardGeometry.face + 'px'
  const lines = html('div', 'cv-face-text')
  const name = html('div', 'cv-face-name')
  const badges = html('span', 'cv-face-marks')
  marks(badges, data, true)
  name.append(html('span', 'cv-name', data.title), badges)
  lines.append(name, html('span', 'cv-ellipsis cv-status-line'))
  el.append(lines)
  const symbol = html('span', 'cv-face-symbol')
  attr(symbol, 'aria-hidden', 'true')
  el.append(symbol)
  if (g.stages) el.append(html('div', 'cv-dots'))
  else {
    const link = html('span', 'cv-face-link')
    link.append(lineIcon(data.symbol ?? 'link', 10))
    el.append(link)
  }
  return el
}

/** Keep the buttons and animations alive when another Card changes. */
function refreshFace(el: HTMLElement, data: CardNodeData) {
  const { compact, stages, mark, color } = faceDisplay(data)
  const symbol = el.querySelector<HTMLElement>('.cv-face-symbol')!
  const face = symbol.parentElement!
  face.classList.toggle('compact', compact)
  face.classList.toggle('stages', stages && !face.querySelector('.cv-face-link'))
  symbol.style.color = colorVar(color)
  text(symbol, mark)
  const line = statusLine(data)
  const status = el.querySelector<HTMLElement>('.cv-status-line')!
  text(status, line.text)
  attr(status, 'title', line.hover)
  status.style.color = colorVar(line.color)
  const dots = el.querySelector('.cv-dots')
  if (!dots) return
  const { items } = markedStages(data.stage && data.invocation > 0n ? data.stage : notRunStages(true), data.state)
  items.forEach((item, i) => {
    let button = dots.children[i] as HTMLButtonElement | undefined
    if (!button) {
      button = html('button', 'cv-stage')
      button.type = 'button'
      dots.append(button)
    }
    const waits = item.waiting === true
    const state = sectionStatus(item.status, waits)
    attr(button, 'data-stage', item.stage)
    attr(button, 'title', stageHelp(item, true, waits))
    attr(button, 'aria-label', STAGE_INFO[item.stage].label + L('：') + SECTION_STATUS_LABEL[state])
    if (button.dataset.state !== state) {
      button.dataset.state = state
      button.replaceChildren(stageDot(item.status, waits))
    }
  })
  while (dots.childElementCount > items.length) dots.lastElementChild!.remove()
}

export type Start = { enabled: boolean; stop: boolean; help: string }

function pill(data: CardNodeData, g: CardGeometry, start?: Start) {
  const el = html('div', 'cv-card-body cv-start')
  const o = g.outlineRect
  Object.assign(el.style, { width: o.width + 'px', height: o.height + 'px' })
  const title = html('span', 'cv-title', data.title)
  const checkpoint = g.shape === 'checkpoint'
  if (checkpoint) {
    el.classList.add('cv-checkpoint')
    el.append(lineIcon(data.symbol ?? 'flag', 11))
    const mark = checkpointMark(data)
    if (mark) {
      if (mark.reached) el.classList.add('cv-checkpoint-reached')
      title.append(html('span', mark.reached ? 'cv-checkpoint-time' : 'secondary', ' · ' + mark.text))
    }
  } else {
    const button = html('button', 'cv-start-run' + (start?.stop ? ' cv-start-stop' : ''))
    button.type = 'button'
    button.disabled = !start?.enabled
    button.title = start?.help ?? L('ここから Workflow を実行')
    if (start) button.dataset.guide = 'run'
    attr(button, 'aria-label', start?.stop ? L('停止') : L('実行'))
    button.append(lineIcon(start?.stop ? 'stop.fill' : 'play.fill', 9))
    el.append(button)
  }
  el.append(title, html('span', 'cv-spacer'))
  const state = data.state ?? D.CardState.not_started
  const look = cardStateStage(state)
  const mark = html('span', 'cv-start-status')
  mark.title = cardState(state).label
  if (look?.status === 'running') {
    const gear = svg('svg', { class: 'run-gear', width: 11, height: 11, viewBox: '-12 -12 24 24', 'aria-hidden': 'true' })
    gear.append(svg('path', { d: GEAR_PATH, fill: 'var(--stage-run)', 'fill-rule': 'evenodd' }))
    mark.append(gear)
  } else if (!checkpoint && look) mark.append(stageDot(look.status))
  el.append(mark)
  return el
}

function body(data: CardNodeData, g: CardGeometry, start?: Start) {
  if (g.shape === 'start' || g.shape === 'checkpoint') return pill(data, g, start)
  if (g.shape !== 'card') {
    const pt = g.iconCenter(g.outlineRect)
    const el = html('span', 'cv-routing-icon')
    el.style.left = pt.x - 5 + 'px'
    el.style.top = pt.y - 5 + 'px'
    el.style.color = data.state ? colorVar(cardState(data.state).color) : 'var(--secondary)'
    const run = runText(data)
    el.title = data.title + ' · ' + KIND_LABEL[data.kind] + (run ? ' · ' + run : '')
    el.append(lineIcon(data.symbol ?? 'xmark.octagon', 10))
    return el
  }
  const el = html('div', 'cv-card-body')
  el.style.width = g.cardWidth + 'px'
  el.style.paddingTop = g.topLabels + 'px'
  if (g.face) {
    el.append(face(data, g))
    return el
  }
  const header = html('div', 'cv-card-header')
  header.style.height = g.headerRow + 'px'
  if (!g.untitled) {
    header.append(lineIcon(data.symbol ?? 'xmark.octagon', 12), html('span', 'cv-title', data.title), html('span', 'cv-spacer'))
    marks(header, data, false)
    if (data.state && data.state !== D.CardState.not_started) {
      const look = cardStateStage(data.state)
      const state = html('span', 'cv-state')
      state.title = runText(data) ?? cardState(data.state).label
      if (look) state.append(stageDot(look.status, look.waiting))
      if (data.invocation > 0n) state.append(html('span', 'secondary mono-digits', '#' + data.invocation))
      header.append(state)
    }
  }
  el.append(header)
  if (g.draft) {
    const draft = html('div', g.draftEditing ? 'cv-draft-edit' : 'cv-draft-text secondary' + (data.summary ? '' : ' placeholder'))
    draft.style.height = g.draftRow + 'px'
    if (g.draftEditing) {
      const input = html('textarea')
      input.placeholder = L('何を受け取り、何を出し、どう処理するかを書きます')
      attr(input, 'aria-label', L('Draft の内容'))
      draft.append(input)
    } else draft.append(html('span', '', data.summary ?? L('ダブルクリックで内容を書く')))
    el.append(draft)
  }
  if (g.summary && data.summary) {
    const summary = html('div', 'cv-summary', data.summary)
    summary.title = data.summary
    summary.style.height = CardGeometry.summaryRow + 'px'
    el.append(summary)
  }
  return el
}

function samePorts(a: PortData[], b: PortData[]) {
  return a.length === b.length && a.every((p, i) => {
    const x = b[i]
    return x.name === p.name && x.typeName === p.typeName && x.recorded === p.recorded && x.connected === p.connected
  })
}

function sameList(a?: string[], b?: string[]) {
  return a === b || (!!a && !!b && a.length === b.length && a.every((x, i) => b[i] === x))
}

export class CanvasCard {
  readonly el = html('div', 'cv-card')
  private readonly fill = svg('path')
  private readonly stroke = svg('path', { fill: 'none' })
  private previous?: CardNodeData
  private editable?: boolean
  private start?: Start

  constructor(key: string) {
    this.el.dataset.guide = 'card:' + key
    this.el.setAttribute('role', 'group')
  }

  update(data: CardNodeData, g: CardGeometry, selected: boolean, editable: boolean, start?: Start) {
    const prev = this.previous
    const { fill, border, label } = cardAppearance(data, selected)
    attr(this.el, 'aria-label', label)
    attr(this.fill, 'fill', fill)
    attr(this.stroke, 'stroke', border)
    attr(this.stroke, 'stroke-width', selected ? 2.4 : 1)
    this.el.classList.toggle('selected', selected)
    // The active textarea owns its selection, IME composition and undo stack.
    if (prev?.draftEditing && data.draftEditing) return
    const rebuild = !prev || prev.kind !== data.kind || prev.title !== data.title || prev.openComments !== data.openComments ||
      prev.symbol !== data.symbol || prev.portGrid !== data.portGrid || prev.draftEditing !== data.draftEditing ||
      prev.untitled !== data.untitled || prev.summary !== data.summary || this.editable !== editable ||
      !sameList(prev.permissions, data.permissions) || !sameList(prev.errors, data.errors) || !sameList(prev.warnings, data.warnings) ||
      !samePorts(prev.inputs, data.inputs) || !samePorts(prev.outputs, data.outputs) ||
      (!g.face && (prev.state !== data.state || prev.invocation !== data.invocation || prev.endedAt !== data.endedAt ||
        this.start?.stop !== start?.stop || this.start?.enabled !== start?.enabled || this.start?.help !== start?.help))
    this.previous = data
    this.editable = editable
    this.start = start
    if (rebuild) {
      const { width, height } = g.size
      const o = g.outlineRect
      const outline = g.outline(o)
      attr(this.fill, 'd', outline)
      attr(this.stroke, 'd', outline)
      attr(this.stroke, 'stroke-dasharray', g.draft ? '5 3' : undefined)
      this.el.style.width = width + 'px'
      this.el.style.height = height + 'px'
      this.el.style.zIndex = g.draftEditing ? '1' : ''
      const bg = svg('svg', { class: 'cv-card-fill', width, height })
      bg.append(this.fill)
      const fg = svg('svg', { class: 'cv-card-stroke', width, height })
      fg.append(this.stroke)
      this.el.replaceChildren(bg, body(data, g, start), fg)
      if (data.openComments) {
        const comments = html('button', 'cv-comments')
        comments.type = 'button'
        comments.title = L('未解決のコメント {0} 件', data.openComments)
        attr(comments, 'aria-label', comments.title)
        comments.style.left = o.x + o.width + 'px'
        comments.style.top = o.y + 'px'
        comments.append(lineIcon('bubble.left', 9), String(data.openComments))
        this.el.append(comments)
      }
      ports(this.el, data, g, editable)
    }
    if (g.face) refreshFace(this.el, data)
  }
}
