import assert from 'node:assert/strict'
import { pageRoutes } from '../src/host/routes'
import { CoreHost } from '../src/host/coreHost'
import { PermissionRequests } from '../src/ui/toolCall'
import { permissionCatalog } from '../src/model/permissions'
import { act, create } from 'react-test-renderer'
import { createElement } from 'react'

const core = new CoreHost()
const calls: [string, unknown][] = []
core.user.call = async (method, fields) => { calls.push([method, fields]); return {} as any }
const { call } = pageRoutes(() => {}, core)
assert.deepEqual(calls, [])
const project_id = 'p'
const cursor = String((1n << 56n) + 1n)
const request = { project_id, kind: 'draft', cards: ['group/draft'] }
const events = { conversation_id: 'external-p', after_seq: cursor, limit: 200 }
await call('POST', '/api/mcp/handoff', request)
await call('POST', '/api/mcp/events', events)
await call('POST', '/api/mcp/decisions', { project_id, cursor })
await call('POST', '/api/mcp/resolve', { id: 'request', allow: false })
await call('POST', '/api/mcp/resolve', { id: 'next', allow: true })
assert.deepEqual(calls, [
  ['HandoffRequest', request],
  ['EventsRequest', events],
  ['DecisionListRequest', { project_id, cursor, pending_only: true }],
  ['DecisionResolveRequest', { request_id: 'request', allow: false }],
  ['DecisionResolveRequest', { request_id: 'next', allow: true }],
])

// Permission descriptions can be retried if hostd was unavailable on startup.
const originalRead = permissionCatalog.read
const sandboxRequest = 'sandbox_off Collatz'
const sandboxLabel = 'Run outside the sandbox'
try {
  permissionCatalog.read = async () => { throw new Error('Host unavailable at startup') }
  await permissionCatalog.load()
  let requested = false
  permissionCatalog.read = async () => {
    requested = true
    return [{ kind: 'sandbox_off', label: sandboxLabel, icon: 'hand.raised' }]
  }
  const props = { asked: [sandboxRequest], selected: [], onSelect() {} }
  const refreshed = Promise.withResolvers<void>()
  const unsubscribe = permissionCatalog.subscribe(refreshed.resolve)
  let prompt!: ReturnType<typeof create>
  act(() => { prompt = create(createElement(PermissionRequests, props)) })
  try {
    assert.ok(requested)
    await refreshed.promise
    assert.ok(prompt.root.findByType('input').props['aria-label'].includes(sandboxLabel))
  } finally { unsubscribe(); prompt.unmount() }
} finally { permissionCatalog.read = originalRead }
