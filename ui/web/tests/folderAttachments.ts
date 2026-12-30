import assert from 'node:assert/strict'
import { LiveViews } from '../src/model/liveViews'

// Concurrent environment changes cannot close each other's replacement socket.
const page = globalThis as Record<string, unknown>
page.document ??= { documentElement: { dataset: {}, style: {} }, addEventListener() {} }
page.window ??= globalThis
page.matchMedia ??= () => ({ matches: false, addEventListener() {} })
page.EventSource ??= class { addEventListener() {} close() {} }
const { ProjectSession } = await import('../src/model/session')
const { hasProblem, loadingContent } = await import('../src/ui/workbench')
const session = Object.create(ProjectSession.prototype) as any
const order: string[] = []
let release!: () => void
const held = new Promise<void>(resolve => { release = resolve })
Object.assign(session, { connected: true, closed: false, liveViews: new LiveViews(), changed() {},
  client: { close() { order.push('close') } },
  async openConnection() { order.push('connect'); this.connected = true; this.client = { close() { order.push('close') } } },
})
let changes = 0
session.changed = () => { changes++ }
assert.ok(!session.restartingEnvironment)
const first = session.withEnvironmentChange(async () => {
  assert.equal(session.connected, false)
  // The restart is a status: the canvas stays visible.
  assert.equal(session.restartingEnvironment, true)
  assert.equal(loadingContent(session), undefined)
  assert.equal(hasProblem(session), false)
  session.environment = { state: 'stopped' }
  assert.equal(hasProblem(session), false)
  session.environment = { state: 'starting', message: '' }
  order.push('first')
  await held
  return 'registered'
})
let returned = false
void first.then(() => { returned = true })
const second = session.withEnvironmentChange(async () => {
  assert.equal(session.connected, false)
  order.push('second')
  return 'registered-again'
})
await Promise.resolve()
assert.equal(returned, false)
assert.deepEqual(order, ['close', 'first'])
release()
assert.deepEqual(await Promise.all([first, second]), ['registered', 'registered-again'])
assert.deepEqual(order, ['close', 'first', 'connect', 'close', 'second', 'connect'])
assert.equal(session.connected, true)
assert.ok(!session.restartingEnvironment)
assert.ok(changes > 0, 'The end of the restart is announced')
await assert.rejects(session.withEnvironmentChange(async () => { throw new Error('Host restored old shares') }), /Host restored/)
assert.equal(session.connected, true, 'A host failure reconnects the view to the restored environment')

// A ready host operation can outlive one transient socket failure. Once the
// view recovers, its successful registration must reach the caller as success.
let connections = 0
session.openConnection = async function () { this.connected = ++connections > 1 }
assert.equal(await session.withEnvironmentChange(async () => 'registered-after-restart'), 'registered-after-restart')
assert.equal(connections, 2)
assert.equal(session.connected, true)

console.log('concurrent environment changes: passed')
