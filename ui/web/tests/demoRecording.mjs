import assert from 'node:assert/strict'
import fs from 'node:fs'
import os from 'node:os'
import path from 'node:path'
import { buildDemo, demosDir, sourceHash } from '../../../docs/site/player/build.mjs'

const assets = path.join(process.env.TSUGUMI_SITE_PLAYER_DIR, 'player-data', 'assets')
const ports = JSON.parse(fs.readFileSync(path.join(assets, 'en-ports.json')))
const root = fs.mkdtempSync(path.join(os.tmpdir(), 'tsg-recording-'))
try {
  const source = path.join(demosDir(), 'en/report')
  fs.cpSync(source, root, { recursive: true })
  const recording = {
    sourceHash: sourceHash(source),
    run: { id: 'fixture', state: 'succeeded' },
    timeline: { start: { count: 1, lastState: 'succeeded', startMs: 0, endMs: 1, stages: [], sent: ['out'] } },
    outputs: {},
  }
  const build = (record) => buildDemo({ id: 'report' }, root, ports, {}, record)
  assert.equal(build(recording).run?.id, recording.run.id)
  const notRun = (demo) => {
    assert.equal(demo.run, undefined)
    assert.deepEqual(demo.steps, [])
    assert.deepEqual(demo.final, {})
    assert.deepEqual(demo.outputs, {})
  }
  notRun(build(undefined))
  notRun(build({ ...recording, run: { ...recording.run, state: 'failed' } }))
  for (const relative of ['tsugumi.lock', 'definitions/generate/params.nix', 'definitions/generate/src/main.py', 'externals/archive/tsugumi.json']) {
    const file = path.join(root, relative)
    const original = fs.readFileSync(file)
    fs.chmodSync(file, 0o644)
    fs.appendFileSync(file, '\n')
    notRun(build(recording))
    fs.writeFileSync(file, original)
    assert.equal(build(recording).run?.id, recording.run.id)
  }
} finally {
  for (const entry of fs.readdirSync(root, { recursive: true, withFileTypes: true })) {
    if (entry.isDirectory()) fs.chmodSync(path.join(entry.parentPath, entry.name), 0o755)
  }
  fs.chmodSync(root, 0o755)
  fs.rmSync(root, { recursive: true, force: true })
}
