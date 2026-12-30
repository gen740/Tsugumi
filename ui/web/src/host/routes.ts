// The page's local routes: what the Node Web host answered over HTTP, now
// assembled in the page from Host and Agent RPC. hostd owns all state; the
// route names stay so the screens keep one call shape (api() in ../api.ts).
import { CoreHost, CoreHostError } from './coreHost'
import { SkillStatus } from '../../shared/gen/tsugumi/host/skill-status'
import { hostProjectErrorText } from './hostProjects'
import type { FailureCode } from '../../shared/gen/tsugumi/service/failure-code'
import { RuntimeCommand } from '../../shared/gen/tsugumi/host/runtime-command'
import { language } from '../i18n'

type Handler = (b: any, url: URL) => unknown | Promise<unknown>

export class RouteError extends Error {
  constructor(readonly status: number, message: string, readonly code?: FailureCode) { super(message) }
}

interface Home {
  home: string; documents: string; repo?: string; hostFolders: boolean; vm: boolean; nix: boolean
  tsugumid?: { path: string; ok: boolean }; worker?: { path: string; ok: boolean }
}

type Listener = (event: unknown) => void

// hostd is the authority for settings values and revisions. Preserve the
// revision an editor loaded so a stale list cannot overwrite a newer one.
const PROFILE = 'desktop'
const SETTINGS_KEYS = {
  trustedFolders: 'agent.trustedFolders', skillFolders: 'agent.skillFolders',
  animateAgentWork: 'agent.animateWork', language: 'app.language',
  vmCpus: 'vm.cpus', vmMemoryGiB: 'vm.memoryGiB', vmStoreGiB: 'vm.storeGiB',
}

function settingsView(reply: Awaited<ReturnType<CoreHost['getSettings']>>) {
  const values = new Map(reply.values.map(s => [s.key, s.value]))
  return { ...Object.fromEntries(Object.entries(SETTINGS_KEYS).map(([name, key]) => [name, values.get(key)])),
    revision: reply.revision } as Record<keyof typeof SETTINGS_KEYS, unknown> & { revision: string }
}

export interface Skill { name: string; description: string; path: string; source_folder: string; status: SkillStatus }
interface SkillListing { skills: Skill[]; folders: { path: string; status: SkillStatus }[] }

export function pageRoutes(broadcast: Listener, core = new CoreHost()) {
  const hostRequest = core.user.call
  const home = () => hostRequest<Home>('HostHomeRequest')
  const settings = async () => settingsView(await core.getSettings(PROFILE))
  const update = async (change: Record<string, unknown>) => {
    const changes = Object.entries(SETTINGS_KEYS).filter(([name]) => name in change)
      .map(([name, key]) => ({ key, value: change[name] }))
    if (!changes.length) return settings()
    return settingsView(await hostRequest('SettingsUpdateRequest', {
      profile: PROFILE, revision: change.revision ?? (await settings()).revision, changes,
    }))
  }
  core.observeHost(({ type }) => {
    if (type === 'Connected') broadcast({ type: 'reconnected' })
    if (type === 'SettingsChanged' || type === 'Connected') broadcast({ type: 'settingsChanged' })
  })
  const routes: Record<string, Handler> = {
    'GET /api/settings': settings,
    'POST /api/settings': update,
    'GET /api/agent/appearance': async () => ({ animateWork: (await settings()).animateAgentWork }),
    'POST /api/agent/appearance': async b => ({ animateWork: (await update({ animateAgentWork: b.animateWork })).animateAgentWork }),
    'POST /api/skills': async b => {
      const folders = (b.folders as { path: string; enabled: boolean }[]).filter(f => f.enabled).map(f => f.path)
      const result = await hostRequest<SkillListing>('SkillsListRequest', { folders })
      return result.skills.filter(skill => skill.status === SkillStatus.ready)
    },
    'POST /api/settings/skillFolderStatus': async b => {
      const result = await hostRequest<SkillListing>('SkillsListRequest', { folders: b.paths })
      return Object.fromEntries(result.folders.map(f => [f.path, f.status === SkillStatus.ready]))
    },
    'POST /api/guide/get': () => hostRequest('GuideGetRequest', { session_id: PROFILE, language: language() }),
    'POST /api/guide/advance': async b => {
      const state = await hostRequest('GuideAdvanceRequest', { session_id: PROFILE, language: language(), event: b.event })
      broadcast({ type: 'guideChanged', origin: b.origin })
      return state
    },
    'POST /api/mcp/events': b => hostRequest('EventsRequest', b),
    'POST /api/mcp/decisions': b => hostRequest('DecisionListRequest', { project_id: b.project_id, cursor: b.cursor, pending_only: true }),
    'POST /api/mcp/resolve': b => hostRequest('DecisionResolveRequest', { request_id: b.id, allow: b.allow === true }),
    'POST /api/mcp/handoff': b => hostRequest('HandoffRequest', { project_id: b.project_id, kind: b.kind, cards: b.cards }),
    'GET /api/runtime': () => hostRequest('HostRuntimeRequest'),
    'POST /api/runtime/cache-usage': async () => (await home()).vm ? hostRequest('HostRuntimeRequest', { action: 'Command', command: RuntimeCommand.cache_usage }) : {},
    'POST /api/runtime/verify-store': () => hostRequest('HostRuntimeRequest', { action: 'VerifyStore' }),
    'POST /api/runtime/reset': () => hostRequest('HostRuntimeRequest', { action: 'Reset' }),
    'GET /api/status': async () => {
      const now = await home()
      const ok = { path: '', ok: true }
      return {
        setup: { tsugumid: now.tsugumid ?? ok, worker: now.worker ?? ok, nix: { ok: now.nix }, repo: now.repo ?? '' },
        demos: await hostRequest('HostDemoListRequest', { language: language() }),
        recents: await hostRequest('HostRecentListRequest'), home: now.home, launchProject: null,
        ...await hostRequest('HostProjectDefaultsRequest'),
        hostFolders: now.hostFolders, documents: now.documents,
      }
    },
    'POST /api/project/open': async (b) => {
      const recent = await hostRequest('HostRecentRememberRequest', { path: b.path })
      return { path: recent.path, key: recent.path, name: recent.name }
    },
    'POST /api/project/create': (b) => hostRequest('HostProjectCreateRequest', { parent: b.parent, name: b.name }),
    'POST /api/project/duplicate': (b) => hostRequest('HostProjectDuplicateRequest', { path: b.path, parent: b.parent, name: b.name }),
    'POST /api/recents/forget': (b) => hostRequest('HostRecentForgetRequest', { paths: b.paths }),
    'POST /api/reveal': async (b) => { await hostRequest('HostRevealRequest', { path: String(b.path) }); return { ok: true } },
    'POST /api/demo/copy': async (b) => hostRequest('HostDemoCopyRequest', { id: b.id, parent: (await home()).documents, language: language() }),
    'GET /api/fs': (_b, url) => hostRequest('HostFolderListRequest', { path: url.searchParams.get('path') || undefined }),
    'POST /api/fs/mkdir': (b) => hostRequest('HostFolderCreateRequest', { parent: String(b.parent), name: String(b.name) }),
  }
  return {
    core,
    async call(method: string, path: string, body: unknown): Promise<unknown> {
      const url = new URL(path, 'http://localhost')
      const handler = routes[`${method} ${url.pathname}`]
      if (!handler) throw new RouteError(404, 'not found')
      try {
        return await handler(body ?? {}, url)
      } catch (e) {
        if (e instanceof CoreHostError) throw new RouteError(400, hostProjectErrorText(e.code, e.message), e.code)
        throw e
      }
    },
  }
}
