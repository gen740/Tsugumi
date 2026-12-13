// What a view asks of its window, and the view ABI's window options on the
// page: PLACE, UNDECORATED, the edge handles, requestSize, drag regions, the
// notification budget, the frame's permissions and paste into a dawn view.
// The Mac app checks the same in ViewWindowingTests.
import { ViewType } from '../shared/gen/tsugumi/data/view-type'
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { join } from 'node:path'
import { renderToStaticMarkup } from 'react-dom/server.browser'

const page = globalThis as Record<string, unknown>
page.document ??= { documentElement: { dataset: {}, style: {} }, addEventListener() {} }
page.window ??= globalThis
page.matchMedia ??= () => ({ matches: false, addEventListener() {} })
page.EventSource ??= class { addEventListener() {} close() {} }
Object.assign(globalThis, { innerWidth: 1000, innerHeight: 800 })
const requests = await import('../src/model/viewRequests')
const { LiveView, ViewMode } = await import('../src/model/liveViews')
const { ViewFrame, windowChrome } = await import('../src/ui/cardViews')
const { HtmlViewFrame, viewFrameAllow } = await import('../src/ui/htmlViewFrame')
const { observeInput } = await import('../src/dawn/browserInput')

const area = { x: 0, y: 0, width: 1000, height: 800 }
{
  // PLACE: the window's own point at the fractions goes there; it stays inside.
  const size = { width: 400, height: 300 }
  assert.deepEqual(requests.placedRect(size, 0, 0, area), { x: 0, y: 0, width: 400, height: 300 })
  assert.deepEqual(requests.placedRect(size, 0.5, 0.5, area), { x: 300, y: 250, width: 400, height: 300 })
  assert.deepEqual(requests.placedRect(size, 1, 1, area), { x: 600, y: 500, width: 400, height: 300 })
  assert.deepEqual(requests.placedRect({ width: 5000, height: 5000 }, 1, 0.5, area), area)
  // requestSize: the content size plus the title line, top left kept, inside.
  assert.deepEqual(requests.sizedRect({ x: 900, y: 700, width: 100, height: 100 }, { width: 640, height: 480 }, 30, area),
    { x: 360, y: 290, width: 640, height: 510 })
  assert.deepEqual(requests.sizedRect({ x: 10, y: 10, width: 100, height: 100 }, { width: 9999, height: 9999 }, 0, area), area)
  // Edge handles resize from any side, never below the minimum.
  const start = { x: 100, y: 100, width: 400, height: 300 }
  assert.deepEqual(requests.edgeResized(start, 'nw', -50, -20), { x: 50, y: 80, width: 450, height: 320 })
  assert.deepEqual(requests.edgeResized(start, 'se', 30, 40), { x: 100, y: 100, width: 430, height: 340 })
  assert.deepEqual(requests.edgeResized(start, 'w', 300, 0), { x: 260, y: 100, width: 240, height: 300 })
}
{
  // An undecorated placed WINDOW: no title line in its size, at its place.
  const placed = new LiveView('s', 'card', 'view', ViewType.html, ViewMode.window, 400, 300, 4 | 8, 1, 1)
  assert.ok(placed.undecorated && placed.placed)
  assert.equal(windowChrome(placed, 'window'), 0)
  assert.equal(windowChrome(placed, 'panel'), 30)
  assert.deepEqual(new ViewFrame('window', placed, 0, area).rect, { x: 600, y: 500, width: 400, height: 300 })
  const decorated = new LiveView('t', 'card', 'view', ViewType.html, ViewMode.window, 400, 300, 8, 0.5, 0)
  assert.deepEqual(new ViewFrame('window', decorated, 0, area).rect, { x: 300, y: 0, width: 400, height: 330 })
  // A panel ignores them.
  const panel = new LiveView('u', 'card', 'view', ViewType.html, ViewMode.panel, 0, 0, 4 | 8, 1, 1)
  assert.ok(!panel.undecorated && !panel.placed)
}
{
  // Requests are checked the way the dawn host checks them.
  assert.deepEqual(requests.notifyRequest({ title: 'Done', body: 'b' }), { kind: 'notify', title: 'Done', body: 'b', sound: '' })
  assert.equal(requests.notifyRequest({ title: '' }), undefined)
  assert.equal(requests.notifyRequest({ title: 'x'.repeat(257) }), undefined)
  assert.equal(requests.notifyRequest({ title: 'x', sound: 3 }), undefined)
  assert.deepEqual(requests.dragRects([[0, 0, 120, 30]]), [{ x: 0, y: 0, width: 120, height: 30 }])
  assert.equal(requests.dragRects([[0, 0, -1, 30]]), undefined)
  assert.equal(requests.dragRects(Array(65).fill([0, 0, 1, 1])), undefined)
  assert.ok(requests.insideRects([{ x: 0, y: 0, width: 120, height: 30 }], 10, 10))
  assert.ok(!requests.insideRects([{ x: 0, y: 0, width: 120, height: 30 }], 10, 40))
  // At most 3 notifications in 30 seconds per view.
  const budget = new requests.NotificationBudget()
  assert.deepEqual([0, 1, 2, 3].map(t => budget.allow(t * 1000)), [true, true, true, false])
  assert.ok(budget.allow(30_000))
}
{
  // The view's frames may write the clipboard and read gamepads.
  assert.equal(viewFrameAllow, 'clipboard-write *; gamepad *')
  const view = new LiveView('h', 'card', 'view', ViewType.html, ViewMode.window, 0, 0)
  const html = renderToStaticMarkup(<HtmlViewFrame view={view} read={async () => ''} send={async () => {}} />)
  assert.match(html, /<iframe sandbox="allow-scripts" allow="clipboard-write \*; gamepad \*"/)
  const viewer = readFileSync(join(process.argv[2], 'ui/web/src/viewer/viewer.js'), 'utf8')
  assert.match(viewer, /frame\.setAttribute\('allow', 'clipboard-write \*; gamepad \*'\)/)
  assert.match(viewer, /notify\(notice\)/)
  assert.match(viewer, /requestSize\(width, height\)/)
  assert.match(viewer, /\[data-tsugumi-drag\]/)
}
{
  // Paste (Cmd-V / Ctrl-V) reaches a dawn view as committed text while text
  // input is active, and not otherwise.
  const target = () => Object.assign(new EventTarget(), {
    setAttribute() {}, removeAttribute() {}, focus() {}, style: {}, hidden: true, value: '',
  })
  const canvas = Object.assign(target(), {
    clientWidth: 400, clientHeight: 260,
    getBoundingClientRect: () => ({ left: 50, top: 20, width: 200, height: 130 }),
  }), textarea = target()
  const sent: unknown[] = []
  const saved = page.document
  page.document = { activeElement: null, pointerLockElement: null }
  try {
    const input = observeInput(canvas as unknown as HTMLCanvasElement, textarea as unknown as HTMLTextAreaElement, 0,
      { pointer: true, key: false, gamepad: false, composition: false, audio: false }, event => sent.push(event))
    const paste = () => {
      const event = Object.assign(new Event('paste', { cancelable: true }),
        { clipboardData: { getData: (type: string) => type === 'text/plain' ? '貼り付け' : '' } })
      textarea.dispatchEvent(event)
      return event.defaultPrevented
    }
    assert.ok(paste())
    assert.deepEqual(sent, [])
    input.textArea({ x: 0, y: 0, width: 100, height: 20 })
    paste()
    assert.deepEqual(sent, [{ type: 'text', text: '貼り付け' }])
    canvas.dispatchEvent(Object.assign(new Event('pointermove'), { clientX: 150, clientY: 85, buttons: 0 }))
    assert.deepEqual(sent.at(-1), { type: 'pointer', kind: 0, x: 200, y: 130, buttons: 0, wheelX: 0, wheelY: 0, modifiers: 0 })
    input.dispose()
  } finally {
    page.document = saved
  }
}
console.log('view windows: place, undecorated, edges, requestSize, drag regions, budget, frame permissions and paste passed')
