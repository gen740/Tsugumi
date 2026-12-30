import assert from 'node:assert/strict'
import { DecisionState, EventKind } from '../shared/gen/tsugumi/agent'
import { readActivity, pendingDecisions } from '../src/wire/agentEvents'
import { McpActivity } from '../src/model/toolCall'
import { serverEvent } from './fetchTransport'

const tick = () => new Promise<void>(resolve => setImmediate(resolve))
const realFetch = globalThis.fetch
const high = (1n << 56n) + 1n
const decision = (id: string) => ({ id, project_id: 'p', state: DecisionState.pending, asked: ['sandbox_off analysis'] })
const started = { event: { kind: EventKind.toolStarted, name: 'project_save', id: 'call', input: '{"card":["outer","analysis"]}' } }
const finished = { event: { kind: EventKind.toolFinished, id: 'call', ok: false } }
try {
  // Both cursors must remain exact above Number.MAX_SAFE_INTEGER.
  const cursors: string[] = []
  globalThis.fetch = async (path, init) => {
    const body = JSON.parse(String(init?.body))
    if (path === '/api/mcp/events') {
      cursors.push(body.after_seq)
      return Response.json(body.after_seq === '0'
        ? { events: Array(200).fill(started), busy: true, next_seq: String(high) }
        : { events: [finished], busy: false, next_seq: String(high + 1n) })
    }
    assert.equal(path, '/api/mcp/decisions')
    cursors.push(body.cursor)
    return Response.json(body.cursor === '0'
      ? { decisions: [{ ...decision('other'), project_id: 'other' }, { ...decision('answered'), state: DecisionState.denied }], next_cursor: String(high) }
      : { decisions: [decision('mine')], next_cursor: '0' })
  }
  const page = await readActivity('external-p', 0n)
  assert.equal(page.events.length, 201)
  assert.equal(page.seq, high + 1n)
  assert.deepEqual(await pendingDecisions('p'), [decision('mine')])
  assert.deepEqual(cursors, ['0', String(high), '0', String(high)])

  const reads: string[] = []
  let pending = [decision('deny'), decision('allow')]
  let failed = true
  const gate = Promise.withResolvers<void>()
  const late = Promise.withResolvers<void>()
  globalThis.fetch = async (path, init) => {
    const body = JSON.parse(String(init?.body))
    if (path === '/api/mcp/events') {
      assert.equal(body.conversation_id, 'external-p')
      reads.push(body.after_seq)
      if (reads.length === 1) {
        await gate.promise
        return Response.json({ events: [started], busy: true, next_seq: String(high) })
      }
      if (reads.length === 2) return Response.json({ events: [finished], busy: false, next_seq: String(high + 1n) })
      return Response.json({ events: [], busy: false, next_seq: body.after_seq })
    }
    if (path === '/api/mcp/resolve') {
      if (failed) return Response.json({ error: 'host unavailable' }, { status: 503 })
      assert.equal(body.id, body.allow ? 'allow' : 'deny')
      pending = pending.filter(d => d.id !== body.id)
      return Response.json({ accepted: body.allow })
    }
    assert.equal(path, '/api/mcp/decisions')
    assert.equal(body.project_id, 'p')
    if (pending[0]?.id === 'late') await late.promise
    return Response.json({ decisions: pending, next_cursor: '0' })
  }
  const activity = new McpActivity()
  const off = activity.observe('p')
  await tick()
  assert.equal(activity.decision?.id, 'allow', 'Approvals are visible while the activity read is pending')
  const wake = () => serverEvent({ type: 'mcpChanged', id: 'external-p' })
  wake()
  wake()
  gate.resolve()
  await tick()
  assert.deepEqual(reads, ['0', String(high)], 'Overlapping notifications are coalesced')
  assert.equal(activity.calls.length, 1)
  assert.equal(activity.calls[0].name, 'project_save')
  assert.equal(activity.calls[0].state, 'failed')
  assert.equal(activity.calls[0].card, 'outer/analysis')
  serverEvent({ type: 'mcpChanged', id: 'external-other' })
  await tick()
  assert.equal(reads.length, 2)
  await activity.answer('allow', true)
  await tick()
  assert.ok(activity.answerError)
  assert.equal(activity.decision?.id, 'allow')
  failed = false
  await activity.answer('allow', true)
  await tick()
  assert.equal(activity.decision?.id, 'deny')
  await activity.answer('deny', false)
  await tick()
  assert.equal(activity.decision, undefined)
  assert.equal(activity.answerError, undefined)
  pending = [decision('late')]
  wake()
  off()
  late.resolve()
  await tick()
  assert.deepEqual(activity.decisions, [])
  assert.deepEqual(activity.calls, [])
} finally { globalThis.fetch = realFetch }
