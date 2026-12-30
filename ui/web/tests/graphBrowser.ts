import { parse } from '../shared/json'
import { ProjectSession } from '../src/model/session'
import { canvasFor } from '../src/model/canvas'
import { Workspace, WorkflowTab } from '../src/model/workspace'
import { mountCanvas } from '../src/ui/dom/canvas'
import { detailsBubble } from '../src/ui/dom/details'
import { L } from '../src/i18n'
import { Stage } from '../src/model/canvasKit'
import { mountSidebar } from '../src/ui/dom/sidebar'
import { mountTimeline } from '../src/ui/dom/timeline'
import { D, R } from '../src/wire/rpc'
import { cardFixture, projectFixture } from './documentFixture'
import '../src/styles.css'
import '../src/styles/canvas.css'
import '../src/styles/shell.css'

function check(value: unknown, message: string): asserts value {
  if (!value) throw new Error(message)
}

const frame = () => new Promise<void>(resolve => requestAnimationFrame(() => resolve()))
const settle = async () => { await Promise.resolve(); await frame(); await frame() }
const wait = (delay: number) => new Promise(resolve => setTimeout(resolve, delay))

async function test() {
  const session = new ProjectSession('/p', 'p', 'p')
  const ids = ['source', 'a', 'b', 'c', 'pair', 'draft', 'start']
  const connection = (card: string, to: string) => ({ from: { card, port: 'out' }, to: { card: to, port: 'in' } })
  const connections = ['a', 'b', 'c'].map(k => connection('source', k))
  connections.push(connection('pair', 'a'), connection('pair', 'b'))
  session.project = parse(projectFixture({ name: 't', canvas: { cards: ids.map(id => ({ id })), connections } }))
  session.layout = parse(JSON.stringify({ cards: {
    source: { x: 180, y: 30, junctions: [{ port: 'out', x: 210, y: 140 }] },
    pair: { x: 450, y: 30 }, start: { x: 10, y: 30 }, draft: { x: 420, y: 350 },
    a: { x: 60, y: 200 }, b: { x: 220, y: 200 }, c: { x: 400, y: 200 },
  } }))
  for (const id of ids) session.confirmedDefinitions.set(id, parse(cardFixture(
    id === 'start' ? 'trigger' : id === 'draft' ? 'draft' : id === 'c' ? 'code' : 'collect')))
  session.connected = true
  const tab = new WorkflowTab([])
  const cv = canvasFor(session, tab)
  cv.setCamera({ x: 0, y: 0, zoom: 0.39 }, false)
  const root = document.getElementById('canvas')!
  const workspace = new Workspace()
  check(!workspace.showMcpActivity && !workspace.showSidebar && !workspace.showBottom, 'Start with the whole canvas')
  let overlays = 0
  const dispose = mountCanvas(root, { session, tab, overlay() { overlays++ }, workspace, menu() {}, template() {} })
  await settle()
  const card = root.querySelector<HTMLElement>('[data-guide="card:source"]')
  check(card && card.closest('[data-canvas-zoom="0.39"]'), 'Guide can find a zoomed Card')
  check(root.querySelector('[data-junction="source.out"]') && !root.querySelector('[data-junction="pair.out"]'), 'Saved fork')
  check(root.querySelectorAll('.cv-stage').length === 3, 'Build, run, validate')
  const code = root.querySelector<HTMLElement>('[data-guide="card:c"]')!
  const shown = (selector: string) => getComputedStyle(code.querySelector(selector)!).display !== 'none'
  check(shown('.cv-face-symbol') && !shown('.cv-dots') && !shown('.cv-status-line'), 'Idle Card only shows its mark')
  const height = code.getBoundingClientRect().height
  tab.setSelection(['c'])
  await settle()
  check(!shown('.cv-face-symbol') && shown('.cv-dots') && shown('.cv-status-line'), 'Selection reveals the stages')
  check(getComputedStyle(code.querySelector('.cv-status-line')!).visibility !== 'hidden', 'Selection reveals status at small zoom')
  check(code.getBoundingClientRect().height === height, 'Selection preserves geometry')
  tab.setSelection([])
  await settle()
  check(root.querySelector('[data-guide="run"]'), 'Root trigger button')
  const wire = root.querySelector<SVGPathElement>('.cv-wires path')!
  const route = wire.getAttribute('d')
  const x = card.getBoundingClientRect().x
  root.dispatchEvent(new WheelEvent('wheel', { deltaX: -27, deltaY: 0, cancelable: true }))
  await settle()
  check(Math.abs(card.getBoundingClientRect().x - x - 27) < 0.5, 'Pan moves the Card')
  check(root.querySelector('.cv-wires path') === wire && route === wire.getAttribute('d'), 'Pan keeps workflow routes')
  root.dispatchEvent(new WheelEvent('wheel', { deltaY: -10, ctrlKey: true, cancelable: true }))
  await settle()
  check(cv.zoomGesture === 1, 'Only manual zoom announces the percentage')
  check(cv.camera.zoom > 0.39 && root.querySelector('[data-guide="card:source"]') === card, 'Zoom keeps nodes')
  card.dispatchEvent(new PointerEvent('pointerdown', { bubbles: true, pointerId: 1 }))
  window.dispatchEvent(new PointerEvent('pointerup', { pointerId: 1 }))
  await settle()
  check(tab.selection.has('source') && card.classList.contains('selected'), 'Click selects the Card')
  const wires = root.querySelector('.cv-wires')!
  check(wires.querySelector('path[opacity="1"]') && wires.querySelector('path[opacity="0.28"]'), 'Only unrelated wires fade')
  const pathLayer = root.querySelectorAll('.cv-wires')[1].querySelector('path')!
  const port = card.querySelector('.cv-port.connectable')!
  port.dispatchEvent(new PointerEvent('pointerdown', { bubbles: true, pointerId: 2, clientX: 40, clientY: 20 }))
  await settle()
  check(pathLayer.getAttribute('d'), 'A port starts a connection')
  root.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }))
  window.dispatchEvent(new PointerEvent('pointermove', { pointerId: 2, clientX: 70, clientY: 90 }))
  await settle()
  check(!pathLayer.hasAttribute('d'), 'An escaped wire stays cancelled')
  window.dispatchEvent(new PointerEvent('pointerup', { pointerId: 2 }))
  await settle()
  const sidebar = document.createElement('div')
  const disposeSidebar = mountSidebar(sidebar, session, tab, new Workspace(), () => {}, () => {})
  const options = sidebar.querySelectorAll<HTMLElement>('[role="option"]')
  check(options.length === ids.length && options[0].classList.contains('selected'), 'Sidebar shows the current scope')
  options[1].dispatchEvent(new MouseEvent('click', { shiftKey: true }))
  await settle()
  check(tab.selection.size === 2 && options[1].getAttribute('aria-selected') === 'true', 'Sidebar extends the selection')
  options[1].dispatchEvent(new MouseEvent('click', { shiftKey: true }))
  await settle()
  const before = overlays
  const rect = card.getBoundingClientRect()
  const move = (offset: number) => root.dispatchEvent(new PointerEvent('pointermove', {
    clientX: rect.x + rect.width / 2 + offset, clientY: rect.y + rect.height / 2, bubbles: true,
  }))
  move(0)
  await wait(500)
  await settle()
  const bubble = root.querySelector('.cv-bubble')
  check(bubble, 'Hover shows Card details')
  for (let i = 1; i <= 6; ++i) {
    move(i)
    await frame()
  }
  check(bubble === root.querySelector('.cv-bubble') && before === overlays, 'Pointer motion only moves the mounted bubble')
  root.dispatchEvent(new PointerEvent('pointerleave'))
  await settle()
  cv.find()
  await settle()
  const field = root.querySelector<HTMLInputElement>('.cv-find-field')
  check(field && document.activeElement === field, 'Find takes focus')
  field.value = 'PaIR'
  field.dispatchEvent(new InputEvent('input'))
  field.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', isComposing: true, bubbles: true }))
  await settle()
  check(root.querySelectorAll('.cv-find-item').length === 1 && tab.selection.has('source'), 'Find respects IME composition')
  check(before === overlays, 'Typing does not redraw the workbench')
  field.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true }))
  await settle()
  check(tab.selection.has('pair') && !field.isConnected && document.activeElement === root, 'Find selects and focuses the canvas')
  cv.showDetails()
  await settle()
  check(root.querySelector('.cv-bubble')?.textContent?.includes('pair'), 'Keyboard details')
  cv.set('details', undefined)
  await settle()
  check(!root.querySelector('.cv-bubble'), 'Close details')
  let opened = false
  const details = detailsBubble({ title: '<img>', symbol: 'link', subtitle: 'Card', recording: 'unrecordedUpstream',
    description: 'description first', lines: ['comment last'], status: 'failed', statusColor: 'var(--stage-failed)',
    stages: [{ stage: Stage.execute, status: 'failed' }], failure: '<img src=x>', openLog: () => { opened = true } })
  check(details.textContent?.includes(['description first', L('入出力保存'), L('オン'), L('上流オフ'), 'comment last'].join('')), 'Recording and upstream status')
  check(details.querySelector('.cv-bubble-stage .cv-dot-failed') && details.querySelector<HTMLElement>('.cv-bubble-stage .secondary')?.style.color === 'var(--stage-failed)', 'Failed stage')
  check(details.querySelector('.cv-bubble-failure')?.textContent === '<img src=x>' && !details.querySelector('img'), 'Failure is plain text')
  details.querySelector('button')?.click()
  check(opened, 'Failure opens its invocation')
  await session.startDraftEdit('draft')
  await settle()
  const input = root.querySelector('textarea')
  check(input && document.activeElement === input, 'Draft takes focus')
  input.value = 'draft text'
  input.setSelectionRange(2, 4)
  input.dispatchEvent(new InputEvent('input'))
  await settle()
  check(session.inlineDraft?.content === input.value && document.activeElement === input && input.selectionStart === 2, 'Draft keeps focus and selection')
  const camera = cv.camera
  const background = root.querySelector('.cv-bg')!
  background.dispatchEvent(new PointerEvent('pointerdown', { pointerId: 5, bubbles: true }))
  // The fixture intentionally lacks a README. Blurring the Draft must
  // neither discard the text nor keep retrying the same impossible write.
  await session.finishDraftEdit()
  check(session.inlineDraft?.revision.error && session.inlineDraft.content === 'draft text', 'Unreadable README retains the Draft')
  dispose()
  window.dispatchEvent(new PointerEvent('pointermove', { pointerId: 5, clientX: 90, clientY: 90 }))
  window.dispatchEvent(new PointerEvent('pointerup', { pointerId: 5 }))
  check(!root.childElementCount && !cv.viewport, 'Canvas cleanup')
  root.dispatchEvent(new WheelEvent('wheel', { deltaX: 10 }))
  check(camera === cv.camera, 'No handlers left behind')

  session.runStatus = Object.assign(new R.RunStatusT(), { runId: 'live', state: D.RunState.running, acceptedAt: 1000n })
  session.coreNow = () => 2000
  const chart = document.getElementById('timeline')!
  let selected: string | undefined
  const stop = mountTimeline(chart, { session, runId: 'live', onSelect: k => { selected = k } })
  const events = session as unknown as { applyRunEvent(event: R.RunEventT): void }
  const change = (card: string, invocation: R.InvocationSummaryT) => {
    invocation.card = Object.assign(new D.CardPathT(), { segments: [card] })
    events.applyRunEvent(Object.assign(new R.RunEventT(), {
      runId: session.currentRunId, valueType: R.RunEventValue.RunCardChanged,
      value: Object.assign(new R.RunCardChangedT(), { invocation }),
    }))
  }
  const invocation = (n: bigint, start: bigint, end: bigint | null) => Object.assign(new R.InvocationSummaryT(), {
    invocation: n, startedAt: start, endedAt: end, state: end ? D.CardState.succeeded : D.CardState.running,
  })
  change('source', invocation(1n, 1100n, null))
  session.changed()
  await wait(120)
  const first = chart.querySelector('g rect')
  check(first, 'First live bar')
  check(sidebar.querySelector('[role="option"]') === options[0] && options[0].textContent?.includes('#1'), 'Sidebar retains the Card row and updates the invocation')
  const row = session.timeline[0]
  const width = Number(first.getAttribute('width'))
  change('source', invocation(1n, 1100n, 1300n))
  const second = invocation(2n, 1400n, 1600n)
  second.stages.push(Object.assign(new R.StageTimeT(), {
    phase: D.Phase.execute, outcome: D.StageOutcome.done, start: 1450n, end: 1550n,
  }))
  change('source', second)
  session.changed()
  await wait(120)
  check(chart.querySelectorAll('g rect').length === 3, 'Two invocations with one stage')
  check(session.timeline[1].stages === session.cardStates.get('source')?.stages, 'Stage data shared with the Card')
  check(session.timeline.length === 2 && session.timeline[0] === row, 'Live events update only their invocation')
  check(first === chart.querySelector('g rect') && Number(first.getAttribute('width')) < width, 'Bar retained and resized')
  const label = chart.querySelector<HTMLElement>('.timeline-label')!
  check(label.textContent?.includes('×2'), 'Invocation count')
  label.click()
  check(selected === 'source', 'Timeline selection')
  disposeSidebar()
  session.changed()
  stop()
  await settle()
  check(!sidebar.childElementCount, 'Sidebar cleanup')
  check(!chart.childElementCount, 'Timeline cleanup')
  session.runStatus = Object.assign(new R.RunStatusT(), { runId: 'next' })
  change('source', invocation(1n, 1000n, 1200n))
  check(session.timeline[0] !== row && row.endedAt === 1300, 'New run owns independent records')
  const record = Object.assign(invocation(4n, 1200n, 1400n), { card: Object.assign(new D.CardPathT(), { segments: ['source'] }) })
  const rpc = {
    latestInvocations: async () => ({ records: [record] }),
    invocations: async () => ({ records: [record], nextCursor: null }),
    checkpoints: async () => [],
  }
  Object.defineProperty(session, 'rpc', { value: rpc })
  const history = () => mountTimeline(chart, { session, runId: 'old', onSelect() {} })
  const close = history()
  await wait(70)
  check(chart.querySelectorAll('g rect').length === 1, 'History from RPC')
  close()
  history()()
  await wait(70)
  check(!chart.childElementCount, 'Late pages cannot repopulate a closed tab')
  return true
}

Object.assign(globalThis, { graphBrowserResult: test() })
