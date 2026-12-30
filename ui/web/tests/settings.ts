import assert from 'node:assert/strict'
import { pageRoutes } from '../src/host/routes'
import { CoreHost } from '../src/host/coreHost'
import { SkillStatus } from '../shared/gen/tsugumi/host'

// An explicit revision needs no extra read. Unrelated writes preserve values
// held by the host, including those changed in another browser.
const host = new CoreHost()
let reads = 0, current = 0
let store = 'first'
const revision = (seq = current) => `${store}:${seq}`
const values: Record<string, unknown> = { 'agent.animateWork': true, 'app.language': 'ja' }
const snapshot = () => ({ revision: revision(), values: Object.entries(values).map(([key, value]) => ({ key, value })) })
const writes: any[] = []
const notices: unknown[] = []
host.user.call = async <T>(method: string, fields: any = {}): Promise<T> => {
  if (method === 'SkillsListRequest') {
    return { skills: [{ name: 'example', status: SkillStatus.ready }, { status: SkillStatus.unreadable }],
      folders: fields.folders.map((path: string) => ({ path, status: path === '/skills' ? SkillStatus.ready : SkillStatus.unreadable })) } as T
  }
  assert.equal(fields.profile, 'desktop')
  if (method === 'SettingsGetRequest') {
    reads++
    return snapshot() as T
  }
  assert.equal(method, 'SettingsUpdateRequest')
  if (fields.revision !== revision()) throw new Error('conflict')
  writes.push(fields)
  for (const change of fields.changes) values[change.key] = change.value
  current++
  return snapshot() as T
}
const { call } = pageRoutes(event => notices.push(event), host)
const update = (changes: unknown) => call('POST', '/api/settings', changes)
const skillFolders = [{ path: '/skills', enabled: true }]
const result: any = await update({ revision: revision(), trustedFolders: ['/project'], skillFolders, vmCpus: 2 })
assert.equal(reads, 0)
assert.equal(writes.length, 1)
assert.deepEqual(Object.fromEntries(writes[0].changes.map((s: any) => [s.key, s.value])),
  { 'agent.trustedFolders': ['/project'], 'agent.skillFolders': skillFolders, 'vm.cpus': 2 })
assert.deepEqual(result.skillFolders, skillFolders)
assert.equal(result.vmCpus, 2)
assert.equal(result.revision, revision(1))
await assert.rejects(update({ revision: revision(0), trustedFolders: [] }), /conflict/)
assert.deepEqual(values['agent.trustedFolders'], ['/project'])
await update({ revision: revision(1), skillFolders: [] })
assert.equal((await call('GET', '/api/settings', {}) as any).revision, revision(2))
await assert.rejects(update({ revision: result.revision, skillFolders }), /conflict/)
assert.deepEqual(values['agent.skillFolders'], [])

// A restart can replace the settings store at the same sequence.
const stale = revision()
store = 'second'
await assert.rejects(update({ revision: stale, skillFolders }), /conflict/)
host.event({ type: 'Connected', value: {} })
assert.deepEqual(notices, [{ type: 'reconnected' }, { type: 'settingsChanged' }])
assert.deepEqual(await call('POST', '/api/agent/appearance', { animateWork: false }), { animateWork: false })
assert.equal(writes.at(-1).revision, revision(2))
assert.equal(values['app.language'], 'ja')
assert.deepEqual(await call('GET', '/api/agent/appearance', {}), { animateWork: false })
assert.deepEqual(await call('POST', '/api/skills', { folders: skillFolders }), [{ name: 'example', status: SkillStatus.ready }])
assert.deepEqual(await call('POST', '/api/settings/skillFolderStatus', { paths: ['/skills', '/gone'] }), { '/skills': true, '/gone': false })

// An editor may carry an older list than another settings panel. Preserve its
// explicit revision so hostd can reject it instead of resurrecting removed roots.
// A single-value write without one is checked against the host's current revision.
{
  const { api } = await import('../src/api')
  const originalFetch = globalThis.fetch
  const requests: any[] = []
  let reads = 0
  globalThis.fetch = (async (url, init) => {
    if (url !== "/api/settings") return new Response("{}")
    if (init?.body) requests.push(JSON.parse(String(init.body)))
    else reads++
    return new Response(JSON.stringify({ revision: 'host:0' }))
  }) as typeof fetch
  try {
    await api('/api/settings')
    await api('/api/settings', { language: 'ja' })
    await api('/api/settings', { trustedFolders: ['/stale'], revision: 'host:3' })
    await api('/api/settings', { skillFolders: [], revision: 'host:2' })
    assert.equal(reads, 1)
    assert.equal(requests[0].revision, undefined)
    assert.equal(requests[1].revision, 'host:3')
    assert.equal(requests[2].revision, 'host:2')
  } finally { globalThis.fetch = originalFetch }
}
