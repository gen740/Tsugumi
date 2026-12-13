// Artifact ids are uuid text, shown with their `N.k` label; values say what each
// id resolves to now, and the artifact panel lists available ones.
import assert from 'node:assert/strict'
import { setImmediate } from 'node:timers/promises'
import { Builder } from 'flatbuffers'
import { act, create } from 'react-test-renderer'
import { BaseType } from '../shared/bfbs'
import { ArtifactT } from '../shared/gen/tsugumi/artifact'
import { ArtifactIdT } from '../shared/gen/tsugumi/artifact-id'
import { L } from '../src/i18n'
import { parseEvidence } from '../src/model/evidence'
import { ProjectSession } from '../src/model/session'
import { artifactName, artifactStateText, describeNamedValue, describeValue, uuidText } from '../src/wire/flatjson'
import { Button } from '../src/ui/controls'
import { D, R, cardPath } from '../src/wire/rpc'

const page = globalThis as Record<string, unknown>
page.document ??= { documentElement: { dataset: {}, style: {} }, addEventListener() {} }
page.window ??= globalThis
page.matchMedia ??= () => ({ matches: false, addEventListener() {} })
const { EvidenceView, resolveEvidence } = await import('../src/ui/evidence')
const { CardArtifactsView } = await import('../src/ui/history')

const uuid = '0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0'
const uuidBytes = uuid.replaceAll('-', '').match(/../g)!.map(h => parseInt(h, 16))
assert.equal(uuidText(Uint8Array.from(uuidBytes)), uuid)

/** A reflection schema with `tsugumi.Artifact { id: tsugumi.ArtifactId }` and the 16-byte struct. */
function artifactSchema(): number[] {
  const b = new Builder(256)
  const offsets = (items: number[]) => {
    b.startVector(4, items.length, 4)
    for (const x of [...items].reverse()) b.addOffset(x)
    return b.endVector()
  }
  const type = (base: BaseType, element: BaseType, index: number, fixedLength = 0) => {
    b.startObject(6)
    b.addFieldInt8(0, base, 0); b.addFieldInt8(1, element, 0); b.addFieldInt32(2, index, -1); b.addFieldInt16(3, fixedLength, 0)
    return b.endObject()
  }
  const field = (name: string, t: number, id: number, offset: number) => {
    const n = b.createString(name)
    b.startObject(12)
    b.addFieldOffset(0, n, 0); b.addFieldOffset(1, t, 0); b.addFieldInt16(2, id, 0); b.addFieldInt16(3, offset, 0)
    return b.endObject()
  }
  const object = (name: string, fields: number[], isStruct: boolean, byteSize: number) => {
    const n = b.createString(name)
    const v = offsets(fields)
    b.startObject(8)
    b.addFieldOffset(0, n, 0); b.addFieldOffset(1, v, 0); b.addFieldInt8(2, isStruct ? 1 : 0, 0); b.addFieldInt32(3, 1, 0); b.addFieldInt32(4, byteSize, 0)
    return b.endObject()
  }
  const table = object('tsugumi.Artifact', [field('id', type(BaseType.obj, BaseType.none, 1), 0, 4)], false, 0)
  const struct = object('tsugumi.ArtifactId', [field('bytes', type(BaseType.array, BaseType.ubyte, -1, 16), 0, 0)], true, 16)
  const objects = offsets([table, struct])
  const enums = offsets([])
  b.startObject(2); b.addFieldOffset(0, objects, 0); b.addFieldOffset(1, enums, 0)
  b.finish(b.endObject())
  return Array.from(b.asUint8Array())
}
const value = () => {
  const b = new Builder(64)
  b.finish(new ArtifactT(new ArtifactIdT(uuidBytes)).pack(b))
  return Array.from(b.asUint8Array())
}

// The decoder sees the ArtifactId struct by name and shows its uuid, not a byte array.
{
  const text = describeValue({ name: 'figure', rootType: 'tsugumi.Artifact', sizeBytes: null, inlineBytes: value(), schemaBfbs: artifactSchema() })
  assert.ok(text.includes(`"id": "${uuid}"`), text)
}

// Each artifact of a value carries its label and its state now.
{
  const named = (state: D.ArtifactState, label: string | null) => Object.assign(new D.NamedValueT(), {
    name: 'figure', rootType: 'tsugumi.Artifact', sizeBytes: 20n, inlineBytes: value(), schemaBfbs: artifactSchema(),
    artifacts: [new D.ValueArtifactT(uuid, 4096n, label, state)],
  })
  const available = describeNamedValue(named(D.ArtifactState.available, '3.1'))
  assert.ok(available.includes(L('成果物 {0}', artifactName(uuid, '3.1'))), available)
  assert.ok(available.includes(`${uuid} (3.1)`))
  assert.ok(available.includes(artifactStateText(D.ArtifactState.available)))
  assert.ok(available.includes('4096 bytes'))
  const unavailable = describeNamedValue(named(D.ArtifactState.unavailable, null))
  assert.ok(unavailable.includes(L('成果物 {0}', uuid)))
  assert.ok(unavailable.includes(artifactStateText(D.ArtifactState.unavailable)))
}

// The panel lists kept artifacts and artifacts that will expire.
{
  const info = (id: string, label: string, keep: boolean) => Object.assign(new R.ArtifactInfoT(), {
    artifactId: id, runId: 'run', card: cardPath(['plot']), invocation: 3n, label, keep,
    sizeBytes: 10n, members: [Object.assign(new R.ArtifactMemberT(), { path: 'plot.txt', sizeBytes: 10n })],
  })
  const kept = info(uuid, '3.1', true)
  const scratch = info('11111111-2222-3333-4444-555555555555', '3.2', false)
  kept.broken = true
  const reads: [string, boolean][] = []
  const deleted: [string, R.RunRecordCategory][] = []
  const session = {
    subscribe: () => () => {}, connected: true, runActive: false, lastFinished: 0, recordingRevision: 0,
    deleteRunCategory: async (id: string, category: R.RunRecordCategory) => { deleted.push([id, category]) },
    rpc: {
      history: async () => Object.assign(new R.RunPageT(), { runs: [Object.assign(new R.RunSummaryT(), { status: Object.assign(new R.RunStatusT(), { runId: 'run', acceptedAt: 0n, state: D.RunState.succeeded }) })] }),
      artifacts: async () => [kept, scratch],
      readArtifact: async (id: string, _member: string, _prefix: number | undefined, openAnyway: boolean) => { reads.push([id, openAnyway]); return new Uint8Array([104, 105]) },
    },
  } as unknown as ProjectSession
  let view!: ReturnType<typeof create>
  act(() => { view = create(<CardArtifactsView session={session} cardKey="plot" />) })
  await setImmediate()
  await setImmediate()
  try {
    const texts = () => view.root.findAll(node => typeof node.type === 'string').flatMap(node => node.children.filter((c): c is string => typeof c === 'string'))
    const all = texts().join('\n')
    for (const a of [kept, scratch]) assert.ok(all.includes(artifactName(String(a.artifactId), String(a.label))), all)
    assert.ok(all.includes(L('残さない（実行の終了時に削除）')))
    assert.ok(all.includes(L('壊れています')))
    const choose = (a: R.ArtifactInfoT) => act(() => {
      view.root.findAll(node => node.props.role === 'option' && node.findAllByType('b').some(b =>
        b.children.includes(artifactName(String(a.artifactId), String(a.label)))))[0].props.onClick()
    })
    const click = (label: string) => act(() => {
      view.root.findByProps({ role: 'alertdialog' }).findAllByType(Button).find(b => b.props.children === label)!.props.onClick()
    })
    assert.deepEqual(reads, [], 'automatic selection cannot open a broken artifact')
    choose(kept)
    click(L('キャンセル'))
    assert.deepEqual(reads, [])
    assert.deepEqual(deleted, [])
    choose(kept)
    click(L('開く'))
    await setImmediate()
    assert.deepEqual(reads, [[kept.artifactId, true]])
    choose(scratch)
    await setImmediate()
    assert.deepEqual(reads.at(-1), [scratch.artifactId, false])
    choose(kept)
    click(L('削除'))
    await setImmediate()
    assert.deepEqual(deleted, [['run', R.RunRecordCategory.Artifacts]])
    assert.equal(reads.length, 2)
  } finally { view.unmount() }
}

// An `artifact:` link resolves by uuid: available in this project.
{
  const found = (runId = '12') => Object.assign(new R.ArtifactInfoT(), {
    artifactId: uuid, runId, card: cardPath(['plot']), members: [Object.assign(new R.ArtifactMemberT(), { path: 'plot.png' })],
  })
  const lookups: string[][] = []
  const session = (artifact?: R.ArtifactInfoT) => ({
    rpc: {
      call: async () => Object.assign(new R.RunStatusT(), { runId: '12' }),
      artifactsById: async (ids: string[]) => { lookups.push(ids); return artifact ? [artifact] : [] },
    },
  }) as unknown as ProjectSession
  const link = parseEvidence(`artifact:${uuid}?path=plot.png`)!
  assert.equal(await resolveEvidence(session(found()), link), true)
  assert.deepEqual(lookups.at(-1), [uuid])
  assert.equal(await resolveEvidence(session(found('13')), link), true, 'the UUID is independent of the run')
  assert.equal(await resolveEvidence(session(), link), false, 'an unknown or not-kept id')
}
// A citation must also wait before reading the member for its automatic preview.
{
  const artifact = Object.assign(new R.ArtifactInfoT(), {
    artifactId: uuid, runId: '12', card: cardPath(['plot']), broken: true,
    members: [Object.assign(new R.ArtifactMemberT(), { path: 'plot.txt' })],
  })
  const requests: R.ArtifactReadRequestT[] = []
  const session = {
    subscribe: () => () => {}, displayPath: () => 'plot', connected: true, recordingRevision: 0,
    rpc: {
      artifactsById: async () => [artifact],
      call: async (type: R.RequestPayload, request: R.ArtifactReadRequestT) => {
        assert.equal(type, R.RequestPayload.ArtifactReadRequest)
        requests.push(request)
        return Object.assign(new R.FileContentT(), { bytes: new Uint8Array([104, 105]), eof: true, broken: true })
      },
    },
  } as unknown as ProjectSession
  let view!: ReturnType<typeof create>
  act(() => { view = create(<EvidenceView session={session} href={`artifact:${uuid}?path=plot.txt`} />) })
  try {
    await setImmediate()
    assert.equal(requests.length, 0)
    const dialog = view.root.findByProps({ role: 'alertdialog' })
    act(() => { dialog.findAllByType(Button).find(b => b.props.children === L('開く'))!.props.onClick() })
    await setImmediate()
    assert.equal(requests.length, 1)
    assert.equal(requests[0].openAnyway, true)
    assert.equal(requests[0].artifactId, uuid)
    assert.equal(requests[0].member, 'plot.txt')
    assert.ok(view.root.findByType('pre').children.includes('hi'))
  } finally { view.unmount() }
}
console.log('artifact ids, states and panel: passed')

// Earlier runs stay selectable even if the pages overlap. A failed list is
// distinct from an empty run, and retry keeps the selected run.
{
  const row = (runId: string) => Object.assign(new R.RunSummaryT(), {
    status: Object.assign(new R.RunStatusT(), { runId, acceptedAt: 0n, state: D.RunState.succeeded }),
  })
  let fail = true
  const history: (string | null)[] = []
  const session = {
    subscribe: () => () => {},
    rpc: {
      history: async (_card: string[], only: boolean, _limit: number, cursor: string | null) => {
        assert.ok(only)
        history.push(cursor)
        return cursor ? { runs: [row('new'), row('old')] } : { runs: [row('new')], nextCursor: 'more' }
      },
      artifacts: async (run: string) => {
        if (run === 'old' && fail) throw new Error('fixture unavailable')
        return []
      },
    },
  } as unknown as ProjectSession
  let view!: ReturnType<typeof create>
  const tick = async () => { await setImmediate(); await setImmediate() }
  act(() => { view = create(<CardArtifactsView session={session} cardKey="plot" />) })
  try {
    await tick()
    const click = (label: string) => act(() => {
      view.root.findAllByType(Button).find(b => b.props.children === label)!.props.onClick()
    })
    click(L('さらに表示'))
    await tick()
    assert.deepEqual(history, [null, 'more'])
    assert.deepEqual(view.root.findAllByType('option').map(o => o.props.value), ['new', 'old'])
    act(() => view.root.findByType('select').props.onChange({ target: { value: 'old' } }))
    await tick()
    assert.ok(JSON.stringify(view.toJSON()).includes('fixture unavailable'))
    fail = false
    click(L('再試行'))
    await tick()
    assert.ok(JSON.stringify(view.toJSON()).includes(L('この実行の Artifacts にファイルはありません')))
  } finally { view.unmount() }
}
