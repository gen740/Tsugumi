import { cardFixture, wireProjectFixture } from './documentFixture'
import { Builder, ByteBuffer } from 'flatbuffers'
import { Card } from '../shared/gen/tsugumi/document'
import { wireCard, fileCard } from '../shared/gen/document-values'
// A Card whose _card.json has no type or an unknown one is drawn as a failure with
// the core's diagnostic, no ports and no run. The Mac app checks the same
// (UILogicTests: cardsWithoutAKnownTypeAreDefinitionErrors).
import assert from 'node:assert/strict'
import { renderToStaticMarkup } from 'react-dom/server.browser'
import * as R from '../shared/gen/tsugumi/rpc'
import * as DT from '../shared/gen/tsugumi/data'

const page = globalThis as Record<string, unknown>
page.document ??= { documentElement: { dataset: {}, style: {} }, addEventListener() {} }
page.window ??= globalThis
page.matchMedia ??= () => ({ matches: false, addEventListener() {} })
page.EventSource ??= class { addEventListener() {} close() {} }
const { ProjectSession } = await import('../src/model/session')
const { cardKindNamed, definitionKind } = await import('../src/model/cardDefinition')
const { CardGeometry } = await import('../src/model/canvasKit')
const { CardNodeView, idleText } = await import('../src/ui/cardNode')
const { miniMapLayout } = await import('../src/ui/versions')
const { parse, get, numText } = await import('../shared/json')

// Round-trip the same document edge cases as the macOS editor.
{
  const card = wireCard(parse('{"type":"code","inputs":[],"maxRuns":18446744073709551615,"recordIO":"off","sandbox":{"limits":{"cpu":0.0001220703125}},"grants":{"hostPaths":[]}}'))
  const builder = new Builder()
  builder.finish(card.pack(builder))
  const file = fileCard(Card.getRootAsCard(new ByteBuffer(builder.asUint8Array())).unpack())
  assert.equal(numText(get(file, 'maxRuns')), '18446744073709551615')
  assert.equal(get(file, 'recordIO'), 'off')
  assert.equal(numText(get(file, 'sandbox', 'limits', 'cpu')), '0.000122070312')
  assert.deepEqual(get(file, 'inputs'), [])
  assert.deepEqual(get(file, 'grants', 'hostPaths'), [])
  assert.equal(get(file, 'secrets'), undefined)
}

const missing = 'definitions/old/_card.json: "type" is required (one of code, draft, trigger, merge, collect, subgraph)'
const diagnostic = (id: string, message: string) => Object.assign(new DT.DiagnosticT(), {
  severity: DT.Severity.error, code: DT.DiagnosticCode.invalid_graph, message, card: Object.assign(new DT.CardPathT(), { segments: [id] }),
  path: `definitions/${id}/_card.json`,
})
const resolved = (id: string, diagnostics: DT.DiagnosticT[] = []) =>
  ({ card: { segments: [id] }, inputs: [], outputs: [Object.assign(new DT.PortT(), { name: 'out' })], diagnostics, nixReferences: [] }) as unknown as R.ResolvedCardT
const definition = (id: string, card: string) => Object.assign(new R.DefinitionT(), { id, card: wireCard(parse(card)) })

const s = new ProjectSession('/p', 'k', 'p')
const inner = s as unknown as { apply(snapshot: R.ProjectSnapshotT, reset: boolean): void }
inner.apply(Object.assign(new R.ProjectSnapshotT(), {
  rev: 1n, layout: [],
  project: wireProjectFixture({"name":"t","canvas":{"cards":[{"id":"old"},{"id":"future"},{"id":"plan"},{"id":"step"}],"connections":[]}}),
  definitions: [
    definition('old', '{"inputs":[{"name":"in"}]}'),
    definition('future', '{"type":"something new","inputs":[{"name":"in"}]}'),
    definition('plan', cardFixture('draft')),
    definition('step', cardFixture('code')),
  ],
  resolution: [resolved('old', [diagnostic('old', missing)]), resolved('future'), resolved('plan'), resolved('step')],
}), true)

assert.equal(s.kind('old'), 'invalid')
assert.equal(s.kind('future'), 'invalid')
assert.equal(s.kind('plan'), 'draft', 'a Draft stays a Draft')
assert.equal(s.kind('step'), 'code')
assert.equal(definitionKind(undefined), 'invalid', 'a Card without a definition')
assert.equal(definitionKind(parse('{"type":"subgraph","symbol":"link"}')), 'subgraph')

for (const id of ['old', 'future']) {
  const d = s.nodeData(id)
  assert.equal(d.kind, 'invalid')
  assert.deepEqual([d.inputs, d.outputs], [[], []], `${id}: no ports, declared or resolved`)
  const g = new CardGeometry(d)
  assert.deepEqual([g.inputs, g.outputs, g.draft, g.stages], [[], [], false, false])
  assert.equal(g.newPort(false), undefined, 'nothing to draw a wire from')
  assert.equal(idleText(d), '定義エラー')
}
// The core's diagnostic (file and message) is what the Card says.
const old = s.nodeData('old')
assert.equal(old.summary, missing)
assert.deepEqual(old.errors, [missing])
assert.ok(new CardGeometry(old).summary, 'the diagnostic has its row')
assert.equal(s.nodeData('future').summary, 'Card の定義を読めません', 'without a diagnostic yet')

// Drawn as a failure, not as a Draft's dashed outline.
const html = renderToStaticMarkup(<CardNodeView data={old} />)
assert.ok(html.includes('定義エラー') && html.includes(missing.replace(/"/g, '&quot;')))
assert.match(html, /style="[^"]*color:var\(--stage-failed\)/)
assert.ok(!html.includes('stroke-dasharray'))
assert.ok(!html.includes('cv-port'))

// A version from before `type` (or one this build cannot read) has no kind.
assert.equal(cardKindNamed(''), 'invalid')
assert.equal(cardKindNamed('something new'), 'invalid')
const map = miniMapLayout([{ id: 'old', x: 0, y: 0, kind: cardKindNamed(''), fan: 0 },
  { id: 'step', x: 300, y: 0, kind: 'code', fan: 0 }], 284, 132)
assert.deepEqual(map.cards.map((c) => c.invalid), [true, false])

console.log('definition errors: passed')
