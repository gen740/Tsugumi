import { L } from '../../i18n'
import { Stage, STAGE_INFO, type Pt } from '../../model/canvasKit'
import { cardState, stageRecords, type TimelineEntry } from '../../model/cardRunState'
import { type Checkpoint, checkpointOf } from '../../model/checkpoints'
import { type CardKey, key } from '../../model/documentValues'
import { formatDuration, formatMillis } from '../../model/format'
import type { ProjectSession } from '../../model/session'
import { type R, type RPCClient, s, segs, rpcErrorText } from '../../wire/rpc'
import { attr, html, lineIcon, svg, text } from './elements'

const LABEL_WIDTH = 170
const ROW_HEIGHT = 18
const STAGE_COLORS: Partial<Record<Stage, string>> = {
  [Stage.prepare]: 'var(--indigo)', [Stage.evaluate]: 'var(--cyan)', [Stage.build]: 'var(--blue)',
  [Stage.execute]: 'var(--green)', [Stage.validate]: 'var(--mint)', [Stage.save]: 'var(--teal)',
}

/** Invocations of one run on a shared time axis, one row per Card, each bar
 *  split into its stages. Drag over a time range to zoom into it, scroll
 *  sideways to move along time, "All" to see the whole run again. Hover a bar
 *  for its Card, invocation, stage and times; click it to show the Card. */
export async function* timelinePages(rpc: Pick<RPCClient, 'latestInvocations' | 'invocations'>, run: string, signal?: AbortSignal) {
  const latest = await rpc.latestInvocations(run)
  for (const summary of latest.records) {
    const card = segs(summary.card)
    let cursor: string | null = null
    do {
      if (signal?.aborted) return
      const page: R.InvocationPageT = await rpc.invocations(run, card, cursor)
      if (signal?.aborted) return
      yield page.records.map(r => ({
        card: key(card), invocation: r.invocation ?? 0n, state: r.state,
        startedAt: r.startedAt !== null ? Number(r.startedAt) : undefined,
        endedAt: r.endedAt !== null ? Number(r.endedAt) : undefined, stages: stageRecords(r.stages),
      }))
      cursor = s(page.nextCursor) || null
    } while (cursor)
  }
}

export interface TimelineOptions {
  session: ProjectSession
  runId?: string
  run?: R.RunStatusT
  onSelect: (card: CardKey, invocation?: bigint) => void
}

/** One mount per run and source (live events or paged history). */
export function mountTimeline(root: HTMLElement, options: TimelineOptions) {
  root.classList.add('timeline')
  const { session, runId, onSelect } = options
  const current = runId !== undefined && runId === session.currentRunId
  const live = current && session.runActive
  const rpc = session.rpc
  const owner = new AbortController()
  const { signal } = owner
  const entries: TimelineEntry[] = []
  let reached: Checkpoint[] = []
  let loading = false, readError = ''
  let range: [number, number] | undefined
  let width = 1, start = 0, total = 1, from = 0, span = 1, now = 0
  let hover: Pt | undefined
  const rows = new Map<CardKey, TimelineEntry[]>()
  let keys: CardKey[] = []
  let labelRevision = session.rev
  let indexed = 0
  const head = html('div', 'timeline-head')
  const left = html('span', 'caption2 secondary mono-digits')
  left.style.width = LABEL_WIDTH + 'px'
  left.style.textAlign = 'right'
  const right = html('span', 'caption2 secondary mono-digits')
  const all = html('button', 'btn btn-bordered btn-small', L('全体'))
  all.type = 'button'
  all.onclick = () => { range = undefined; draw() }
  head.append(left, html('span', 'spacer'), html('span', 'caption2 tertiary', L('ドラッグで範囲を拡大・横スクロールで移動')), all, right)
  const scroll = html('div', 'timeline-scroll')
  const row = html('div', 'row')
  const labels = html('div', 'timeline-labels')
  labels.style.width = LABEL_WIDTH + 'px'
  const chart = html('div', 'timeline-chart')
  const plot = svg('svg')
  const bars = svg('g')
  const selection = svg('rect', { class: 'timeline-drag', y: 0, width: 0, height: '100%' })
  plot.append(bars, selection)
  const flags = html('div')
  const tip = html('div', 'timeline-tip caption')
  tip.hidden = true
  chart.append(plot, flags, tip)
  row.append(labels, chart)
  scroll.append(row)

  const x = (t: number) => (t - start - from) * width / span
  const finish = (e: TimelineEntry) => e.endedAt ?? (live ? now : e.startedAt!)
  function hit(p: Pt) {
    const items = rows.get(keys[Math.floor(p.y / ROW_HEIGHT)])
    if (!items) return
    for (let i = items.length - 1; i >= 0; --i) {
      const e = items[i]
      if (e.startedAt === undefined) continue
      const a = x(e.startedAt)
      if (p.x >= a - 2 && p.x <= Math.max(a + 2, x(finish(e))) + 2) return e
    }
  }
  const describe = (e: TimelineEntry) => {
    const lines = [L('{0} · 実行 #{1} · {2}', session.displayName(e.card), e.invocation, cardState(e.state).label)]
    if (e.startedAt !== undefined && e.endedAt !== undefined) lines.push(L('全体 ') + formatDuration((e.endedAt - e.startedAt) / 1000))
    for (const st of e.stages) if (st.start !== undefined && st.end !== undefined) lines.push(`${STAGE_INFO[st.stage].label}: ` + formatDuration((st.end - st.start) / 1000))
    return lines.join('\n')
  }
  function showTip() {
    const item = hover && !drag && hit(hover)
    tip.hidden = !item
    if (!item || !hover) return
    tip.style.left = Math.min(hover.x + 12, Math.max(0, width - 260)) + 'px'
    tip.style.top = hover.y + 12 + 'px'
    text(tip, describe(item))
  }

  let drag: { at: Pt; from: number; perPixel: number; moved: boolean } | undefined
  function local(e: PointerEvent) {
    const r = chart.getBoundingClientRect()
    return { x: e.clientX - r.left, y: e.clientY - r.top }
  }
  chart.onpointerdown = e => {
    if (e.button !== 0 || !e.isPrimary) return
    chart.setPointerCapture(e.pointerId)
    drag = { at: local(e), from, perPixel: span / width, moved: false }
    tip.hidden = true
  }
  chart.onpointermove = e => {
    if (!e.isPrimary) return
    hover = local(e)
    if (!drag) return showTip()
    const distance = Math.abs(drag.at.x - hover.x)
    if (!drag.moved && distance < 4) return
    drag.moved = true
    attr(selection, 'x', Math.min(drag.at.x, hover.x))
    attr(selection, 'width', distance)
  }
  chart.onpointerleave = () => { hover = undefined; tip.hidden = true }
  chart.onlostpointercapture = chart.onpointercancel = () => { drag = undefined; attr(selection, 'width', 0) }
  chart.onpointerup = e => {
    if (!drag || !e.isPrimary) return
    const { at, from: base, perPixel, moved } = drag
    drag = undefined
    attr(selection, 'width', 0)
    if (!moved) {
      const item = hit(at)
      if (item) onSelect(item.card, item.invocation)
      return
    }
    const px = local(e).x
    const a = Math.max(0, Math.min(at.x, px)), b = Math.min(width, Math.max(at.x, px))
    if (b - a > 6) {
      const lo = Math.min(total - 1, base + a * perPixel)
      range = [lo, Math.min(total, Math.max(lo + 1, base + b * perPixel))]
      draw()
    }
  }
  chart.onwheel = e => {
    if (!range) return
    const dx = Math.abs(e.deltaX) > Math.abs(e.deltaY) ? e.deltaX : e.shiftKey ? e.deltaY : 0
    if (!dx) return
    e.preventDefault()
    const lo = Math.min(Math.max(0, from + dx * span / width), Math.max(0, total - span))
    range = [lo, lo + span]
    draw()
  }

  // Keep the SVG nodes for bars still in view. Hover and rubber-band selection
  // touch only their own overlays, never the invocation list.
  const rects: SVGRectElement[] = []
  let used = 0
  function bar(x0: number, x1: number, y: number, color: string, stage: boolean) {
    let r = rects[used++]
    if (!r) {
      r = svg('rect', { height: ROW_HEIGHT - 6 })
      rects.push(r)
      bars.append(r)
    }
    attr(r, 'x', x0)
    attr(r, 'y', y)
    attr(r, 'width', Math.max(stage ? 1 : 2, x1 - x0))
    attr(r, 'fill', color)
    attr(r, 'opacity', stage ? 0.85 : 0.35)
    attr(r, 'rx', stage ? 0 : 2)
  }
  function label(k: CardKey, name: string) {
    const el = html('div', 'timeline-label caption')
    el.style.height = ROW_HEIGHT + 'px'
    el.title = k
    el.onclick = () => onSelect(k)
    el.append(html('span', 'ellipsis flex1', name), html('span', 'secondary mono-digits'))
    return el
  }
  const markers = new Map<Checkpoint, HTMLButtonElement>()
  function drawFlags(points: Checkpoint[]) {
    const visible = new Set<Checkpoint>()
    for (const f of points) {
      const px = x(f.reachedAt)
      if (px < 0 || px > width) continue
      visible.add(f)
      let el = markers.get(f)
      if (!el) {
        el = html('button', 'timeline-flag')
        el.type = 'button'
        el.title = [f.title, f.body, formatMillis(f.reachedAt)].filter(Boolean).join('\n')
        el.setAttribute('aria-label', L('チェックポイント {0}', f.title))
        el.onpointerdown = e => e.stopPropagation()
        el.onclick = () => onSelect(f.card, f.invocation)
        el.append(lineIcon('flag', 10), html('span', '', f.title))
        flags.append(el)
        markers.set(f, el)
      }
      el.style.left = px + 'px'
    }
    for (const [point, el] of markers) if (!visible.has(point)) {
      el.remove()
      markers.delete(point)
    }
  }

  function draw() {
    const list = live ? session.timeline : entries
    if (readError || !list.length) {
      if (readError) {
        const alert = html('div', '', readError)
        alert.role = 'alert'
        root.replaceChildren(alert)
      } else if (loading) {
        const busy = html('div', 'center-fill')
        const spinner = html('span', 'spinner')
        spinner.role = 'progressbar'
        spinner.ariaLabel = L('読み込み中')
        busy.append(spinner)
        root.replaceChildren(busy)
      } else {
        const empty = html('div', 'empty')
        empty.append(lineIcon('chart.bar.xaxis', 34), html('div', 'empty-title', L('実行状況はありません')),
          html('div', 'empty-desc', L('実行を選ぶか、実行してください。')))
        root.replaceChildren(empty)
      }
      return
    }
    if (head.parentNode !== root) root.replaceChildren(head, scroll)
    width = Math.max(1, chart.clientWidth)
    // Live entries are updated in place, and history pages only append.
    while (indexed < list.length) {
      const item = list[indexed++]
      let items = rows.get(item.card)
      if (!items) rows.set(item.card, items = [])
      items.push(item)
    }
    if (rows.size !== keys.length || labelRevision !== session.rev) {
      labelRevision = session.rev
      keys = [...rows.keys()].sort()
      const names = keys.map(k => session.displayName(k))
      const counts = new Map<string, number>()
      for (const name of names) counts.set(name, (counts.get(name) ?? 0) + 1)
      const fragment = document.createDocumentFragment()
      keys.forEach((k, i) => fragment.append(label(k, counts.get(names[i]) === 1 ? names[i] : k)))
      labels.replaceChildren(fragment)
      const height = ROW_HEIGHT * keys.length
      chart.style.height = height + 'px'
      attr(plot, 'height', height)
    }
    attr(plot, 'width', width)
    const status = current ? session.runStatus : options.run
    now = session.coreNow()
    let earliest = Infinity, last = 0
    for (const item of list) {
      if (item.startedAt !== undefined) earliest = Math.min(earliest, item.startedAt)
      last = Math.max(last, item.endedAt ?? item.startedAt ?? 0)
    }
    start = status?.acceptedAt != null ? Number(status.acceptedAt) : earliest === Infinity ? 0 : earliest
    total = Math.max(start + 1, last, status?.endedAt != null ? Number(status.endedAt) : live ? now : 0) - start
    from = range?.[0] ?? 0
    const to = range?.[1] ?? total
    span = Math.max(1, to - from)
    text(left, formatDuration(from / 1000))
    text(right, formatDuration(to / 1000) + (live && !range ? L('（実行中）') : ''))
    all.disabled = !range
    all.title = L('Run 全体（受付から終了まで {0}）を表示', formatDuration(total / 1000))
    used = 0
    keys.forEach((k, i) => {
      const items = rows.get(k)!
      const el = labels.children[i]
      text(el.lastElementChild!, items.length > 1 ? '×' + items.length : '')
      const y = i * ROW_HEIGHT + 3
      for (const e of items) {
        if (e.startedAt === undefined) continue
        const a = x(e.startedAt), b = x(finish(e))
        if (a > width || Math.max(a + 2, b) < 0) continue
        bar(a, b, y, 'var(--' + cardState(e.state).color + ')', false)
        for (const st of e.stages) if (st.start !== undefined) {
          bar(x(st.start), x(st.end ?? (live ? now : st.start)), y, STAGE_COLORS[st.stage] ?? 'var(--gray)', true)
        }
      }
    })
    while (rects.length > used) rects.pop()!.remove()
    drawFlags(current ? session.checkpoints : reached)
    showTip()
  }

  let pending: number | undefined
  function schedule() {
    if (pending !== undefined || signal.aborted) return
    pending = window.setTimeout(() => { pending = undefined; draw() }, live ? 50 : 0)
  }
  let revision = session.rev
  const unsubscribe = session.subscribe(() => {
    // Activity in another run does not change the history selected here.
    if (current || revision !== session.rev) schedule()
    revision = session.rev
  })
  const clock = live ? window.setInterval(schedule, 500) : undefined
  const observer = new ResizeObserver(schedule)
  observer.observe(chart)
  if (runId && rpc && !live) {
    loading = true
    void (async () => {
      try {
        for await (const page of timelinePages(rpc, runId, signal)) {
          if (signal.aborted) return
          for (const item of page) entries.push(item)
          schedule()
        }
      } catch (error) {
        if (!signal.aborted) readError = rpcErrorText(error)
      } finally {
        loading = false
        schedule()
      }
    })()
    if (!current) void rpc.checkpoints(runId).then(points => {
      if (signal.aborted) return
      reached = points.map(p => checkpointOf(runId, p))
      schedule()
    }).catch(() => {})
  }
  draw()
  return () => {
    owner.abort()
    unsubscribe()
    observer.disconnect()
    clearTimeout(pending)
    clearInterval(clock)
    root.replaceChildren()
  }
}
