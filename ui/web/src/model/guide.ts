// A fixed tutorial. hostd chooses the next step from a demo, a button the
// user pressed and observed run state. Only a person's action starts a run.
import { api, onServerEvent } from '../api'
import { D } from '../wire/rpc'
import { Observable } from './observable'
import type { ProjectSession } from './session'
import type { WorkflowTab } from './workspace'
import { L } from '../i18n'
import { GuideInputKind } from '../../shared/gen/tsugumi/host'
import { ActionKind } from '../../shared/gen/tsugumi/guide-script'

type GuideActionKind = 'open_demo' | 'show_demos' | 'run' | 'stop' | 'open_card' | 'open_settings' | 'new_project' | 'home'
const KINDS: GuideActionKind[] = ['open_demo', 'show_demos', 'run', 'stop', 'open_card', 'open_settings', 'new_project', 'home']
export interface GuideAction { kind: GuideActionKind; label: string; demo?: string; card?: string }
export interface GuideTour { demo: string; title: string; path: string; started: boolean }
export interface GuideBubble {
  say: string
  text: string
  choices: string[]
  actions: GuideAction[]
  target?: string
  local?: boolean
}

export type OfferStep = { kind: 'start' } | { kind: 'fields' } | { kind: 'field'; field: string } | { kind: 'drafts' }
const OTHER_DEMOS = L('ほかのデモ')
export const OPEN_PANELS: Record<string, 'log' | 'timeline' | 'terminal' | undefined> = { logs: 'log', timeline: 'timeline', terminal: 'terminal' }

interface GuideState {
  revision: number; answerRevision: number; demoAnswered: boolean; tour?: GuideTour
  step?: string; project?: string; text: string; present: boolean; say?: string; highlight?: string; open?: string
  choices: string[]; actions: { kind: ActionKind; label: string; demo?: string; card?: string }[]; endTour?: boolean
}
interface GuideInput {
  kind: GuideInputKind; text?: string; project?: string; demo?: string; title?: string; connected?: boolean
  active?: boolean; run?: string; state?: D.RunState; expected_step?: string
}

export class GuideController extends Observable {
  available = false
  demoAnswered = true
  tour?: GuideTour
  status?: string
  open = false
  bubble?: GuideBubble
  get highlight() { return this.bubble?.target }
  contextSession?: ProjectSession
  contextTab?: WorkflowTab
  away = false
  /** During a visible MCP operation the bird can point to its Card. */
  work?: { card: string; line: string }
  openRequest?: string
  scopeRequest?: string[]
  demosRequested = false
  offerStep: OfferStep = { kind: 'start' }
  asksAgain = false
  private observed?: string
  private resumeRequested = false
  private origin = Math.random().toString(36)
  private revision = 0
  private answerRevision = 0
  private step?: string
  private pending: Promise<unknown> = Promise.resolve()

  constructor() {
    super()
    onServerEvent((e) => {
      if (e.type === 'guideChanged' && e.origin !== this.origin) void this.refresh(true)
      if (e.type === 'reconnected') void this.refresh()
    })
  }

  set<K extends 'open' | 'demosRequested'>(k: K, v: GuideController[K]) {
    ;(this as GuideController)[k] = v
    this.changed()
  }

  get offersDemo() { return this.available && !this.demoAnswered }
  get asksDemo() { return this.offersDemo || this.asksAgain }

  setOfferStep(step: OfferStep) {
    this.offerStep = step
    this.changed()
  }

  setContext(session?: ProjectSession, tab?: WorkflowTab) {
    if (session !== this.contextSession) {
      this.bubble = undefined
      this.work = undefined
      this.open = false
      this.openRequest = undefined
      this.scopeRequest = undefined
      this.observed = undefined
      this.changed()
    }
    this.contextSession = session
    this.contextTab = tab
  }

  /** Serialize screen facts and button presses with reads from other pages. */
  private request(event?: GuideInput, sync = false) {
    const operation = this.pending.then(async () => {
      const r = event
        ? await api<GuideState>('/api/guide/advance', { origin: this.origin, event })
        : await api<GuideState>('/api/guide/get', {})
      if (sync && r.revision <= this.revision) return
      const freshAnswer = r.answerRevision > this.answerRevision
      this.status = undefined
      this.available = true
      this.revision = r.revision
      this.answerRevision = r.answerRevision
      this.demoAnswered = r.demoAnswered
      this.tour = r.tour
      this.step = r.step
      const here = this.contextSession ? r.project === this.contextSession.dir : !r.project
      if (here && (r.present || sync && freshAnswer)) this.present(r)
      this.changed()
    }).catch((e) => {
      this.available = true
      this.status = String(e.message ?? e)
      this.changed()
    })
    this.pending = operation
    return operation
  }

  refresh(sync = false) { return this.request(undefined, sync) }

  private present(r: GuideState) {
    const open = r.open
    if (open && (open.startsWith('card:') || open === 'versions' || OPEN_PANELS[open])) this.openRequest = open
    const target = r.highlight
    if (target?.startsWith('demo:')) this.demosRequested = true
    if (target?.startsWith('card:')) {
      const parts = target.slice(5).split('/')
      if (parts.length > 1) this.scopeRequest = parts.slice(0, -1)
    }
    const actions = (r.actions ?? []).flatMap((a): GuideAction[] => {
      const kind = ActionKind[a.kind] as GuideActionKind | undefined
      return kind && KINDS.includes(kind) ? [{ ...a, kind }] : []
    })
    const bubble = { say: r.say || r.text, text: r.text, choices: r.choices ?? [], actions, target }
    this.bubble = bubble
    if (r.endTour) setTimeout(() => { if (this.bubble === bubble) this.dismissBubble() }, 7000)
  }

  resetIntroduction() {
    this.offerStep = { kind: 'start' }
    return this.request({ kind: GuideInputKind.introduction })
  }

  answerDemoOffer() {
    this.demoAnswered = true
    this.asksAgain = false
    this.changed()
    void this.request({ kind: GuideInputKind.offered })
  }

  pickDemo(d: { id: string; title: string; field?: string }) {
    this.answerDemoOffer()
    const say = d.field ? L('「{0}」を開くと、Card の動きと結果を確認できます。', d.title)
      : L('「{0}」には Draft があります。開いたら、実装の依頼文をコピーして MCP クライアントに貼り付けてください。', d.title)
    this.open = false
    this.demosRequested = true
    this.bubble = { target: `demo:${d.id}`, say, text: say, choices: [OTHER_DEMOS], local: true,
      actions: [{ kind: 'open_demo', label: L('このデモを開く'), demo: d.id }] }
    this.changed()
  }

  answerInterest(q: string) {
    if (!q.trim()) return
    this.asksAgain = false
    this.open = false
    return this.request({ kind: GuideInputKind.interest, text: q.trim() })
  }

  choose(text: string) {
    if (this.bubble?.local && text === OTHER_DEMOS) {
      this.asksAgain = true
      this.dismissBubble()
      return
    }
    const session = this.contextSession
    return this.request({ kind: GuideInputKind.message, text, expected_step: this.step,
      project: session?.dir, title: session?.scopeName([]), connected: session?.connected,
      active: session?.runActive, run: session?.currentRunId, state: session?.runStatus?.state })
  }

  dismissBubble() {
    this.bubble = undefined
    this.changed()
  }

  actionFinished(action: string, project?: string) {
    void this.request({ kind: GuideInputKind.action_finished, text: action, project })
  }

  same(p: string, s: ProjectSession) {
    return p.replace(/\/+$/, '') === s.dir.replace(/\/+$/, '')
  }

  startTour(demo: { id: string; title: string }, copy: string) {
    this.observed = undefined
    this.open = false
    this.asksAgain = false
    void this.request({ kind: GuideInputKind.start, demo: demo.id, title: demo.title, project: copy })
  }

  endTour() {
    this.dismissBubble()
    this.observed = undefined
    void this.request({ kind: GuideInputKind.end })
  }

  resumeTour(): string | undefined {
    if (!this.tour) return undefined
    this.observed = undefined
    this.resumeRequested = true
    return this.tour.path
  }

  observe(s: ProjectSession) {
    if (!this.tour || !this.same(this.tour.path, s)) return
    const snapshot = `${s.dir}:${this.runKey(s)}:${s.runActive}:${this.tour.started}`
    if (snapshot === this.observed && !this.resumeRequested) return
    this.observed = snapshot
    const resume = this.resumeRequested && s.connected
    if (resume) this.resumeRequested = false
    void this.request({ kind: resume ? GuideInputKind.resume : GuideInputKind.observe, project: s.dir, title: this.tour.title,
      connected: s.connected, active: s.runActive, run: s.currentRunId ?? '-', state: s.runStatus?.state })
  }

  runKey(s: ProjectSession) {
    if (!s.connected) return 'offline'
    return `${s.currentRunId ?? '-'}:${s.runStatus?.state ?? '-'}`
  }
}

export const guide = new GuideController()

/** The rectangle already includes the camera transform. Apply only local
 * world offsets for the bird's feet at the current zoom. */
export function canvasBirdBox(rect: { x: number; y: number }, zoom: number) {
  const scale = 0.075 * zoom
  return { left: rect.x + 25.4 * zoom - 370 * scale, top: rect.y - 16.95 * zoom - 210 * scale,
    width: 680 * scale, height: 470 * scale, flip: false, zoom }
}

export const perchScale = (canvasZoom?: string) => canvasZoom === undefined ? 1 : Math.max(0.45, Math.min(1, Number(canvasZoom)))
