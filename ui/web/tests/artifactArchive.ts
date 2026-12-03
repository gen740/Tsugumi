import assert from 'node:assert/strict'
import { execFileSync } from 'node:child_process'
import { mkdtemp, rm, writeFile } from 'node:fs/promises'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { cardArtifactArchive } from '../src/model/artifactArchive'
import { R } from '../src/wire/rpc'

const scope = ['group', 'source']
const signal = new AbortController().signal
const run = (id: string) => Object.assign(new R.RunSummaryT(), { status: { runId: id } })
const artifact = (id: string, member?: string) => Object.assign(new R.ArtifactInfoT(), {
  artifactId: id, members: member ? [Object.assign(new R.ArtifactMemberT(), { path: member, hash: 'hash-' + id })] : [],
})
const broken = Object.assign(artifact('bad', 'ignored'), { broken: true })
const source = {
  async history(card: string[] | null = null, only = false, _limit = 100, cursor: string | null = null) {
    assert.deepEqual(card, scope)
    assert.equal(only, true)
    return Object.assign(new R.RunPageT(), cursor ? { runs: [run('1')] } : { runs: [run('2')], nextCursor: 'older' })
  },
  async artifacts(id: string, card: string[] | null = null) {
    assert.deepEqual(card, scope)
    return id === '1' ? [broken, artifact('a', 'table/data.csv')] : [artifact('b', 'table/data.csv'), artifact('empty')]
  },
  async *artifactChunks(id: string, file: string | null, openAnyway = false, _prefix?: number, hash?: string) {
    assert.equal(file, 'table/data.csv')
    assert.equal(openAnyway, false)
    assert.equal(hash, 'hash-' + id)
    yield Uint8Array.of(65)
    yield new TextEncoder().encode(id)
  },
}
const result = await cardArtifactArchive(source, scope, signal)
assert.equal(result.skipped, 1)
assert.ok(result.blob)
const dir = await mkdtemp(join(tmpdir(), 'artifact-zip-'))
try {
  const zip = join(dir, 'artifacts.zip')
  await writeFile(zip, new Uint8Array(await result.blob.arrayBuffer()))
  const names = execFileSync('unzip', ['-Z1', zip], { encoding: 'utf8' }).trim().split('\n').sort()
  assert.deepEqual(names, ['1/a/', '1/a/table/data.csv', '2/b/', '2/b/table/data.csv', '2/empty/'])
  assert.equal(execFileSync('unzip', ['-p', zip, '1/a/table/data.csv'], { encoding: 'utf8' }), 'Aa')
  assert.equal(execFileSync('unzip', ['-p', zip, '2/b/table/data.csv'], { encoding: 'utf8' }), 'Ab')
} finally {
  await rm(dir, { recursive: true, force: true })
}
const unavailable = await cardArtifactArchive({ ...source, artifacts: async () => [broken] }, scope, signal)
assert.equal(unavailable.blob, undefined)
assert.equal(unavailable.skipped, 2)
await assert.rejects(cardArtifactArchive({ ...source, artifacts: async () => [artifact('a', '../escape')] }, scope, signal))
await assert.rejects(cardArtifactArchive({ ...source, async *artifactChunks() {
  yield Uint8Array.of(65)
  throw new Error('connection lost')
} }, scope, signal), /connection lost/)
