// A view whose run ended stays in its place as a picture: this page freezes a
// Dawn view it can capture and sends the picture for the run's record, takes a
// recorded picture for an html view, and a new run's live view replaces it.
import { ViewType } from '../shared/gen/tsugumi/data/view-type'
import assert from 'node:assert/strict'
import { Builder, ByteBuffer } from 'flatbuffers'
import { D, R, RPCClient, RequestPayload, cardPath, type Transport } from '../src/wire/rpc'

const page = globalThis as Record<string, unknown>
page.document ??= { documentElement: { dataset: {}, style: {} }, addEventListener() {} }
page.window ??= globalThis
page.matchMedia ??= () => ({ matches: false, addEventListener() {} })
page.EventSource ??= class { addEventListener() {} close() {} }
const { ProjectSession } = await import('../src/model/session')

function frame(message: R.MessageT): Uint8Array {
  const builder = new Builder(256)
  builder.finish(message.pack(builder), 'TSG0')
  return builder.asUint8Array().slice()
}

const run = '00000000000000000000000001'
const dawn = '00000000-0000-4000-8000-0000000000d1'
const html = '00000000-0000-4000-8000-0000000000d2'
const next = '00000000-0000-4000-8000-0000000000d3'
const card = cardPath(['plot'])
const captured = Uint8Array.of(0x89, 0x50, 0x4e, 0x47, 1)
const recordedPng = [0x89, 0x50, 0x4e, 0x47, 2]

const session = new ProjectSession('/p', 'k', 'p')
const inner = session as unknown as { subscription: string; listen(client: RPCClient): void }
inner.subscription = 'sub'
session.runStatus = Object.assign(new R.RunStatusT(), { runId: run, state: D.RunState.succeeded })
const sent: R.ViewPictureRequestT[] = []
const lists: string[] = []
const wire: Transport = { close() {}, async call(bytes) {
  const request = R.Message.getRootAsMessage(new ByteBuffer(bytes)).unpack()
  const { valueType, value } = request.payload as R.RequestT
  const reply = (type: R.ReplyPayload, value: R.ReplyT['value']) =>
    frame(new R.MessageT(request.requestId, R.Payload.Reply, new R.ReplyT(type, value)))
  switch (valueType) {
    case RequestPayload.ViewPictureRequest: sent.push(value as R.ViewPictureRequestT); break
    case RequestPayload.RunViewPicturesRequest:
      lists.push((value as R.RunViewPicturesRequestT).runId as string)
      return reply(R.ReplyPayload.RunViewPictures, new R.RunViewPicturesT([
        Object.assign(new R.RunViewPictureT(), { session: html, card, name: 'table', mode: 0 }),
      ]))
    case RequestPayload.RunViewPictureReadRequest:
      return reply(R.ReplyPayload.RunViewPictureContent, new R.RunViewPictureContentT(recordedPng))
    default: assert.fail(`Unexpected call ${valueType}`)
  }
  return reply(R.ReplyPayload.Ack, new R.AckT())
} }
const client = new RPCClient(wire)
session.client = client
const loop: (() => void)[] = []
page.requestAnimationFrame = (fn: () => void) => { loop.push(fn); return loop.length }
page.cancelAnimationFrame = () => {}
inner.listen(client)
let seq = 0n
const notify = (type: R.NotificationPayload, value: R.NotificationT['value']) => {
  wire.onEvent!(frame(new R.MessageT(null, R.Payload.Notification, new R.NotificationT('sub', ++seq, type, value))))
  loop.shift()?.()
}
const settle = () => new Promise(resolve => setTimeout(resolve, 0))
const open = (id: string, name: string, type: ViewType) =>
  notify(R.NotificationPayload.ViewOpened, new R.ViewOpenedT(id, card, name, type, 1, 640, 480))

open(dawn, 'chart', ViewType.dawn)
open(html, 'table', ViewType.html)
let disposed = false
session.liveViews.get(dawn)!.attachRenderer({
  setRecipient() {}, sendInput: async () => {}, snapshot: async () => captured.slice(),
  dispose() { disposed = true },
})

// The run ends: the Dawn view becomes its picture in the same place.
notify(R.NotificationPayload.ViewClosed, new R.ViewClosedT(dawn, true, true))
notify(R.NotificationPayload.ViewClosed, new R.ViewClosedT(html, true, true))
await settle()
const frozen = session.liveViews.get(dawn)!
assert.ok(frozen.picture && !frozen.live && disposed, 'the Dawn view is frozen and its renderer released')
assert.equal(frozen.pictureRun, run)
assert.deepEqual(sent.map(r => [r.subscriptionId, r.session, [...r.png]]), [['sub', dawn, [...captured]]])
assert.equal(session.liveViews.get(html), undefined, 'an html view has no picture of its own')

// Another UI recorded the html view: its picture takes the view's place.
notify(R.NotificationPayload.ViewPictureRecorded, new R.ViewPictureRecordedT(run, html))
await settle()
await settle()
const recorded = session.liveViews.get(html)!
assert.ok(recorded.picture && recorded.recorded && !recorded.live)
assert.deepEqual(lists, [run])

// A Card that does not record its views still freezes them, sending nothing.
open(next, 'other', ViewType.dawn)
session.liveViews.get(next)!.attachRenderer({
  setRecipient() {}, sendInput: async () => {}, snapshot: async () => captured.slice(), dispose() {},
})
notify(R.NotificationPayload.ViewClosed, new R.ViewClosedT(next, true, false))
await settle()
assert.ok(session.liveViews.get(next)?.picture)
assert.equal(sent.length, 1)

// A new run that opens the same view replaces the picture with the live view.
const again = '00000000-0000-4000-8000-0000000000d4'
open(again, 'chart', ViewType.dawn)
assert.equal(session.liveViews.get(dawn), undefined)
assert.ok(session.liveViews.get(again)?.live)

// Deleting the run's pictures takes the recorded ones away; a Card's own close leaves none.
notify(R.NotificationPayload.RunCategoryDeleteResult, new R.RunCategoryDeleteResultT(run, R.RunRecordCategory.Views))
assert.equal(session.liveViews.get(html), undefined)
assert.equal(session.liveViews.get(next), undefined)
notify(R.NotificationPayload.ViewClosed, new R.ViewClosedT(again))
await settle()
assert.equal(session.liveViews.get(again), undefined)
assert.equal(sent.length, 1)
// A new live renderer wins even if a previous run's PNG is still downloading.
let finish!: (png: Uint8Array<ArrayBuffer>) => void
let started!: () => void
const reading = new Promise<void>(resolve => { started = resolve })
client.readRunViewPicture = () => new Promise(resolve => { finish = resolve; started() })
const showing = session.showRunPictures(run)
await reading
open(again, 'table', ViewType.html)
finish(captured.slice())
await showing
assert.equal(session.liveViews.has(html), false)
assert.equal(session.liveViews.get(again)?.live, true)
session.liveViews.reset()
console.log('view pictures: run-end freeze, recorded pictures, replacement and deletion passed')
