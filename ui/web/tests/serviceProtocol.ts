import * as H from '../shared/gen/tsugumi/host'
import { HostConnection } from '../src/wire/host'
import { AcknowledgementT } from '../shared/gen/tsugumi/service/acknowledgement'
import { FailureCode } from '../shared/gen/tsugumi/service/failure-code'
import { EventKind } from '../shared/gen/tsugumi/agent/event-kind'
import { ProjectTrust } from '../shared/gen/tsugumi/host/project-trust'
import { PermissionKinds } from '../shared/gen/tsugumi/host/permission-kinds'
import { Settings } from '../shared/gen/tsugumi/host/settings'
import { EventT as HostEventT } from '../shared/gen/tsugumi/host/event'
import { EventPayload as HostEventPayload } from '../shared/gen/tsugumi/host/event-payload'
import { Reply as HostReply } from '../shared/gen/tsugumi/host/reply'
import { ReplyPayload as HostReplyPayload } from '../shared/gen/tsugumi/host/reply-payload'
import { Payload as HostPayload } from '../shared/gen/tsugumi/host/payload'
import { RecentList } from '../shared/gen/tsugumi/host/recent-list'
import { DemoList } from '../shared/gen/tsugumi/host/demo-list'
import { ExecutionServices } from '../shared/gen/tsugumi/host/execution-services'
// Protocol boundaries are checked without sockets, including exact 64-bit
// correlation/cursors and conversion to the existing HTTP/SSE presentation DTOs.
import assert from 'node:assert/strict'
import * as fb from 'flatbuffers'
import { decodeReply, encodeRequest, hostMethod, CoreHostError } from '../src/host/serviceWire'
import { Message, MessageT } from '../shared/gen/tsugumi/agent/message'
import { Payload } from '../shared/gen/tsugumi/agent/payload'
import { ReplyT } from '../shared/gen/tsugumi/agent/reply'
import { ReplyPayload } from '../shared/gen/tsugumi/agent/reply-payload'
import { RequestT } from '../shared/gen/tsugumi/agent/request'
import { HandoffRequestT } from '../shared/gen/tsugumi/agent/handoff-request'
import { EventsRequestT } from '../shared/gen/tsugumi/agent/events-request'
import { EventsPageT } from '../shared/gen/tsugumi/agent/events-page'
import { SequencedEventT } from '../shared/gen/tsugumi/agent/sequenced-event'
import { EventT } from '../shared/gen/tsugumi/agent/event'
import { FailureT } from '../shared/gen/tsugumi/service/failure'
import { Message as HostMessage, MessageT as HostMessageT } from '../shared/gen/tsugumi/host/message'

const high = (1n << 64n) - 2n
const sent = Message.getRootAsMessage(new fb.ByteBuffer(encodeRequest('HandoffRequest', {
  project_id: 'project', kind: 'draft', cards: ['group/task'],
}, 1n, false))).unpack()
assert.deepEqual((sent.payload as RequestT).value, new HandoffRequestT('project', 'draft', ['group/task']))
const frame = encodeRequest('EventsRequest', { conversation_id: '日本語', after_seq: high }, high, false)
const request = Message.getRootAsMessage(new fb.ByteBuffer(frame)).unpack()
assert.equal(request.requestId, high)
assert.equal(((request.payload as RequestT).value as EventsRequestT).afterSeq, high)
assert.equal(((request.payload as RequestT).value as EventsRequestT).conversationId, '日本語')
const host = encodeRequest('HostRecentListRequest', {}, 1n, true)
assert.equal(HostMessage.bufferHasIdentifier(new fb.ByteBuffer(host)), true)
assert.equal(Message.bufferHasIdentifier(new fb.ByteBuffer(host)), false)
assert.equal(hostMethod('RegisterProjectRequest'), true)
assert.throws(() => encodeRequest('RegisterProjectRequest', {}, 1n, false))

function reply(type: ReplyPayload, value: ReplyT['value']) {
  const b = new fb.Builder()
  Message.finishMessageBuffer(b, new MessageT(high, Payload.Reply, new ReplyT(type, value)).pack(b))
  return b.asUint8Array()
}
const event = new EventT(EventKind.toolStarted, '{"x":1}', 'call', 'project_save')
const decoded = decodeReply(reply(ReplyPayload.EventsPage, new EventsPageT([
  new SequencedEventT(high, event),
], high, true)), false)
assert.equal(decoded.id, high)
assert.equal(decoded.value.next_seq, high)
assert.equal(decoded.value.events[0].seq, high)
assert.equal(decoded.value.events[0].event.id, 'call')
assert.equal(decoded.value.events[0].event.name, 'project_save')
assert.equal(decoded.value.events[0].event.input, '{"x":1}')
const failure = decodeReply(reply(ReplyPayload.Failure, new FailureT(FailureCode.decision_required, 'Waiting for the person', 'decision-1')), false)
assert.ok(failure.error instanceof CoreHostError)
assert.equal(failure.error.requestId, 'decision-1')
console.log('Agent/Host binary protocol: exact uint64, separation, typed events and failures passed')

async function browserRequest(type: H.RequestPayload, value: H.RequestT['value']) {
  let request!: H.RequestT
  const client = new HostConnection({
    async call(bytes) {
      const decoded = H.Message.getRootAsMessage(new fb.ByteBuffer(bytes)).unpack()
      request = decoded.payload as H.RequestT
      const builder = new fb.Builder()
      const reply = new H.ReplyT(H.ReplyPayload.Acknowledgement, new AcknowledgementT(true))
      const message = new H.MessageT(decoded.requestId, H.Payload.Reply, reply)
      H.Message.finishMessageBuffer(builder, message.pack(builder))
      return builder.asUint8Array()
    },
    close() {},
  })
  await client.call(type, value, H.ReplyPayload.Acknowledgement)
  return request
}

const service = (await browserRequest(H.RequestPayload.ExecutionServicePutRequest,
  new H.ExecutionServicePutRequestT('compute', 'Compute', 'tls://worker:8765', 'ed25519:test', true))).value as H.ExecutionServicePutRequestT
assert.equal(service.verify, true)
for (const id of ['local', undefined]) {
  const message = H.Message.getRootAsMessage(new fb.ByteBuffer(
    encodeRequest('ExecutionProbeRemeasureRequest', { id }, 1n, true))).unpack()
  assert.equal(((message.payload as H.RequestT).value as H.ExecutionProbeRemeasureRequestT).id, id ?? null)
}

// C++ object packing omits optional empty vectors. Every Host list reader
// must return an empty list even when the vector offset is absent on the wire.
for (const type of [HostReplyPayload.RecentList, HostReplyPayload.DemoList, HostReplyPayload.ExecutionServices, HostReplyPayload.PermissionKinds]) {
  const b = new fb.Builder()
  let value: fb.Offset
  switch (type) {
    case HostReplyPayload.RecentList: value = RecentList.createRecentList(b, 0); break
    case HostReplyPayload.DemoList: value = DemoList.createDemoList(b, 0); break
    case HostReplyPayload.PermissionKinds: value = PermissionKinds.createPermissionKinds(b, 0); break
    default: value = ExecutionServices.createExecutionServices(b, 0, b.createString('ed25519:fixture'))
  }
  const reply = HostReply.createReply(b, type, value)
  HostMessage.finishMessageBuffer(b, HostMessage.createMessage(b, 1n, HostPayload.Reply, reply))
  const decoded = decodeReply(b.asUint8Array(), true).value
  assert.deepEqual(type === HostReplyPayload.ExecutionServices ? decoded.services : type === HostReplyPayload.PermissionKinds ? decoded.kinds : decoded, [])
}
console.log('Host list readers: omitted vectors are empty')

{
  const b = new fb.Builder()
  const value = Settings.createSettings(b, b.createString('host:0'), 0)
  const reply = HostReply.createReply(b, HostReplyPayload.Settings, value)
  HostMessage.finishMessageBuffer(b, HostMessage.createMessage(b, 1n, HostPayload.Reply, reply))
  assert.deepEqual(decodeReply(b.asUint8Array(), true).value.values, [])
}
{
  const b = new fb.Builder()
  const change = new HostEventT(HostEventPayload.ConversationChanged, new H.ConversationChangedT('external-project', 'decision-1'))
  HostMessage.finishMessageBuffer(b, new HostMessageT(0n, HostPayload.Event, change).pack(b))
  assert.deepEqual(decodeReply(b.asUint8Array(), true).event, {
    type: 'ConversationChanged', value: { conversation_id: 'external-project', answeredDecision: 'decision-1' },
  })
}

// Guide replies expose presentation fields directly; omitted vectors are empty.
const { GuideState } = await import('../shared/gen/tsugumi/host/guide-state')
const { Request: HostRequest } = await import('../shared/gen/tsugumi/host/request')
const { RequestPayload: HostRequestPayload } = await import('../shared/gen/tsugumi/host/request-payload')
const { GuideAdvanceRequest } = await import('../shared/gen/tsugumi/host/guide-advance-request')
{
  const b = new fb.Builder()
  const session = b.createString('web:host')
  GuideState.startGuideState(b)
  GuideState.addSessionId(b, session)
  const value = GuideState.endGuideState(b)
  const reply = HostReply.createReply(b, HostReplyPayload.GuideState, value)
  HostMessage.finishMessageBuffer(b, HostMessage.createMessage(b, 1n, HostPayload.Reply, reply))
  const decoded = decodeReply(b.asUint8Array(), true).value
  assert.deepEqual(decoded.choices, [])
  assert.deepEqual(decoded.actions, [])
  assert.equal(decoded.sessionId, 'web:host')
  assert.equal(decoded.value, undefined)
  const bytes = encodeRequest('GuideAdvanceRequest', { session_id: 'web:host', language: 'en',
    event: { kind: H.GuideInputKind.message, text: 'Next', expected_step: 'report/start', project: '/copy' } }, 2n, true)
  const req = HostMessage.getRootAsMessage(new fb.ByteBuffer(bytes)).payload(new HostRequest())!
  assert.equal(req.valueType(), HostRequestPayload.GuideAdvanceRequest)
  const guide = req.value(new GuideAdvanceRequest())!
  assert.equal(guide.event()?.expectedStep(), 'report/start')
  assert.equal(guide.event()?.kind(), H.GuideInputKind.message)
  assert.equal(hostMethod('GuideGetRequest'), true)
}
console.log('Guide Host adapter: events, direct presentation and omitted vectors passed')

// Settings changes travel on the existing Host event stream.
{
  const { SettingsChangedT } = await import('../shared/gen/tsugumi/host/settings-changed')
  const { EventT } = await import('../shared/gen/tsugumi/host/event')
  const { EventPayload } = await import('../shared/gen/tsugumi/host/event-payload')
  const { MessageT } = await import('../shared/gen/tsugumi/host/message')
  const b = new fb.Builder()
  const message = new MessageT(0n, HostPayload.Event, new EventT(EventPayload.SettingsChanged, new SettingsChangedT('host:42')))
  HostMessage.finishMessageBuffer(b, message.pack(b))
  assert.deepEqual(decodeReply(b.asUint8Array(), true).event, { type: 'SettingsChanged', value: { revision: 'host:42' } })
}

// A decision's answer names the one request it answers.
{
  const bytes = encodeRequest('DecisionResolveRequest', { request_id: 'first-decision', allow: true }, 5n, false)
  const message = Message.getRootAsMessage(new fb.ByteBuffer(bytes)).unpack()
  const value = (message.payload as any).value
  assert.equal(value.allow, true)
  assert.equal(value.requestId, 'first-decision')
}

// Formatting and version reads use the same generated Host request objects.
const format = new H.FileFormatRequestT('x.json', '{"a":1}')
assert.deepEqual((await browserRequest(H.RequestPayload.FileFormatRequest, format)).value, format)

// Flatc goldens are shared with Swift and C++ so union renumbering cannot
// silently send a moved Host method to the external Agent listener.
const fs = await import('node:fs')
const path = await import('node:path')
const { BFBS } = await import('../shared/bfbs')
const serviceVectors = JSON.parse(fs.readFileSync(path.join(process.argv[2], 'tests/fixtures/service-contract.json'), 'utf8'))
const directHost: Record<string, (fields: any) => H.RequestT['value']> = {
  VersionNoteRequest: (f) => new H.VersionNoteRequestT(f.project_id, f.commit, H.Language[f.language as keyof typeof H.Language]),
  IdentifierReserveRequest: (f) => new H.IdentifierReserveRequestT(f.project_id, H.IdentifierKind[f.kind as keyof typeof H.IdentifierKind], f.scope, f.occupied),
}
for (const c of serviceVectors.requests) {
  assert.equal(hostMethod(c.method), c.host, c.method)
  const native = (bytes: Uint8Array) => c.host
    ? HostMessage.getRootAsMessage(new fb.ByteBuffer(bytes)).unpack()
    : Message.getRootAsMessage(new fb.ByteBuffer(bytes)).unpack()
  const golden = native(Buffer.from(c.hex, 'hex'))
  const direct = directHost[c.method]
  if (direct) {
    const type = H.RequestPayload[c.method as keyof typeof H.RequestPayload] as H.RequestPayload
    assert.deepEqual(await browserRequest(type, direct(c.fields)), golden.payload, c.method)
  } else assert.deepEqual(native(encodeRequest(c.method, c.fields, 7n, c.host)), golden, c.method)
  assert.throws(() => encodeRequest(c.method, c.fields, 7n, !c.host))
}
for (const c of serviceVectors.replies) {
  const decoded = decodeReply(Buffer.from(c.hex, 'hex'), c.host).value
  if (Array.isArray(c.expect)) assert.deepEqual(decoded, c.expect)
  else for (const [key, value] of Object.entries(c.expect)) assert.deepEqual(decoded[key], value)
}
const agentSchema = new BFBS(new Uint8Array(fs.readFileSync(path.join(process.argv[2], 'ui/web/shared/gen/agent.bfbs'))))
const agentRequests = agentSchema.enums.find(e => e.name === 'Tsugumi.Agent.RequestPayload')!.values
  .filter(v => v.value && v.unionType && !['HelloRequest', 'ToolCallCancelRequest'].includes(v.name)).map(v => v.name)
assert.deepEqual(new Set(agentRequests), new Set(serviceVectors.agentRequests))
console.log('Separate Host/Agent contracts: shared goldens and routes passed')

// Reset confirmations survive the host adapter.
{
  const { HostRuntimeT } = await import('../shared/gen/tsugumi/host/host-runtime')
  const runtime = new HostRuntimeT()
  runtime.vmState = H.VMState.stopped
  runtime.resetDeletesVmFolder = true
  const b = new fb.Builder()
  const offset = runtime.pack(b)
  const reply = HostReply.createReply(b, HostReplyPayload.HostRuntime, offset)
  HostMessage.finishMessageBuffer(b, HostMessage.createMessage(b, 1n, HostPayload.Reply, reply))
  const decoded = decodeReply(b.asUint8Array(), true).value
  assert.equal(decoded.vmState, H.VMState.stopped)
  assert.equal(decoded.resetDeletesVmFolder, true)
}

const { ExecutionServiceT } = await import('../shared/gen/tsugumi/host/execution-service')
const { ExecutionCapabilitiesT } = await import('../shared/gen/tsugumi/host/execution-capabilities')
const { ExecutionServicesT } = await import('../shared/gen/tsugumi/host/execution-services')
{
  const b = new fb.Builder()
  const entry = new ExecutionServiceT('compute', 'Compute', 'tls://worker:8765', 'ed25519:test', new ExecutionCapabilitiesT('server', 'x86_64-linux'))
  const services = new ExecutionServicesT([entry], 'ed25519:host').pack(b)
  const reply = HostReply.createReply(b, HostReplyPayload.ExecutionServices, services)
  HostMessage.finishMessageBuffer(b, HostMessage.createMessage(b, 1n, HostPayload.Reply, reply))
  const state = decodeReply(b.asUint8Array(), true).value
  assert.equal(state.services[0].id, 'compute')
}

// Match the native adapter: inherited trust identifies the host registration.
{
  const b = new fb.Builder()
  const folder = b.createString('/trials')
  const value = ProjectTrust.createProjectTrust(b, 1, folder)
  const reply = HostReply.createReply(b, HostReplyPayload.ProjectTrust, value)
  HostMessage.finishMessageBuffer(b, HostMessage.createMessage(b, 1n, HostPayload.Reply, reply))
  assert.deepEqual(decodeReply(b.asUint8Array(), true).value, { decision: 1, trusted_folder: '/trials' })
}
