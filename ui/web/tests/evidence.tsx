import assert from 'node:assert/strict'
import fs from 'node:fs'
import path from 'node:path'
import { renderToStaticMarkup } from 'react-dom/server.browser'
import { EvidenceSource, evidenceExists, parseEvidence, findings } from '../src/model/evidence'
import { Markdown } from '../src/ui/markdown'

const cases = JSON.parse(fs.readFileSync(path.join(process.argv[2], 'tests/fixtures/evidence-links.json'), 'utf8'))
for (const c of cases) {
  const target = parseEvidence(c.href)
  assert.equal(target?.kind, c.kind, c.href)
  if (c.kind) for (const field of ['run', 'card', 'invocation', 'offset', 'artifact', 'member', 'file', 'lineStart', 'lineEnd']) {
    const value = target![field as keyof typeof target]
    assert.deepEqual(typeof value === 'bigint' ? String(value) : value, c[field], `${c.href} ${field}`)
  }
}
const artifactId = '0f8c2a4e-5b1d-4c3e-9a7f-2d6b8e1c4f90'
const run = 'b8f65325-3c3c-4415-bd77-0bea910f4b27'
const calls: string[] = []
const source: EvidenceSource = {
  cardExists: card => card.join('/') === 'spectrum',
  runExists: async id => { calls.push(`run:${id}`); return id === run },
  recordExists: async (_, card, invocation) => card.join('/') === 'spectrum' && (invocation === undefined || invocation === 2n),
  logExists: async target => target.offset === 128n && target.stream === 'output',
  artifactExists: async target => target.artifact === artifactId && target.member === 'plot.png',
}
assert.equal(await evidenceExists(parseEvidence('card:spectrum')!, source), true)
assert.equal(await evidenceExists(parseEvidence('card:missing')!, source), false)
assert.equal(await evidenceExists(parseEvidence(`run:${run}/spectrum#2`)!, source), true)
assert.equal(await evidenceExists(parseEvidence(`run:${run}/spectrum#3`)!, source), false)
assert.equal(await evidenceExists(parseEvidence(`run:${run}/deleted#2`)!, source), false)
assert.equal(await evidenceExists(parseEvidence(`log:${run}/spectrum?invocation=2&stream=output&offset=128`)!, source), true)
assert.equal(await evidenceExists(parseEvidence(`log:${run}/spectrum?offset=129`)!, source), false)
assert.equal(await evidenceExists(parseEvidence(`artifact:${artifactId}?path=plot.png`)!, source), true)
assert.equal(await evidenceExists(parseEvidence(`artifact:11111111-2222-4333-8444-555555555555`)!, source), false)
assert.equal(await evidenceExists(parseEvidence(`run:${run}`)!, { ...source, runExists: async () => { throw Error('offline') } }), false)
assert.ok(calls.every(value => value === `run:${run}`))
let touchedOtherRecord = false
assert.equal(await evidenceExists(parseEvidence('run:b8f65325-3c3c-4415-bd77-0bea910f4b28/spectrum#2')!, {
  ...source, recordExists: async () => { touchedOtherRecord = true; return true },
}), false)
assert.equal(touchedOtherRecord, false, 'A run outside the current project is rejected before any record lookup')
const html = renderToStaticMarkup(<Markdown text="[Card](card:spectrum) [missing](card:missing) [web](https://example.com)" renderLink={(href, label) => href === 'card:spectrum' ? <button>{label}</button> : href.startsWith('card:') ? <span aria-disabled="true">{label}</span> : undefined} />)
assert.match(html, /<button>Card<\/button>/)
assert.match(html, /aria-disabled="true">missing/)
assert.match(html, /href="https:\/\/example.com"/)
assert.doesNotMatch(html, /href="card:/)
console.log('evidence links: passed')

const report = 'Read only: [source](card:outer/inner?file=src%2Fmain.py&lines=12-18) uses a clock.\n\nUnrelated prose.\n\nRun and observed: [other](card:b?file=main.cc&lines=1-3) differs.'
assert.equal(findings(report).length, 2)
assert.deepEqual(findings(report)[0].target.card, ['outer', 'inner'])
assert.equal(findings(report)[0].target.lineStart, 12)
