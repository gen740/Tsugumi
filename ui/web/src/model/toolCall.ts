import { api, onServerEvent } from '../api'
import { EventKind } from '../../shared/gen/tsugumi/agent/event-kind'
import { readActivity, pendingDecisions, type Decision, type McpEvent } from '../wire/agentEvents'
import { Observable } from './observable'
import { L } from '../i18n'
import { cardRequest } from '../../shared/agentShared'
import type { ProjectSession } from './session'

export interface ToolCall {
  id: string
  name: string
  input?: string
  card?: string
  state: 'running' | 'completed' | 'failed' | 'unknown'
}

/** Only point at an explicitly named Card. Other calls stay in the panel. */
function target(input?: string): string | undefined {
  if (!input) return
  try {
    const value = JSON.parse(input)
    const card = value?.card?.segments ?? value?.card
    if (typeof card === 'string') return card
    if (Array.isArray(card) && card.every(s => typeof s === 'string')) return card.join('/')
  } catch { /* a redacted or abbreviated input may be plain text */ }
}

/** An activity feed for one project. Every wake reads the durable decision
 * list independently of the transient tool events. A late previous read
 * cannot replace a new project's pending requests. */
export class McpActivity extends Observable {
  calls: ToolCall[] = []
  decisions: Decision[] = []
  answering?: string
  answerError?: string
  decisionError?: string
  activityError?: string
  private wake?: () => void
  private decisionRevision = 0

  get decision() { return this.decisions.at(-1) }
  get running() { return this.calls.find(call => call.state === 'running') }

  private apply(events: McpEvent[], busy: boolean) {
    for (const e of events) {
      if (e.kind !== EventKind.toolStarted && e.kind !== EventKind.toolFinished) continue
      const previous = this.calls.find(c => c.id === e.id)
      const input = e.input || previous?.input
      this.calls = this.calls.filter(c => c.id !== e.id)
      this.calls.unshift({ id: e.id, name: e.name || previous?.name || e.id, input, card: target(input),
        state: e.kind === EventKind.toolStarted ? 'running' : e.ok ? 'completed' : 'failed' })
    }
    this.calls.length = Math.min(256, this.calls.length)
    if (!busy) for (const call of this.calls) if (call.state === 'running') call.state = 'unknown'
  }

  private answered(id: string) {
    // A list requested before the answer must not bring the prompt back.
    this.decisionRevision++
    if (this.decision?.id === id) this.answerError = undefined
    this.decisions = this.decisions.filter(d => d.id !== id)
  }

  observe(project: string) {
    const id = 'external-' + project
    let active = true
    let dirty = false
    let reading = false
    let seq = 0n
    let reset = true
    const refresh = async () => {
      dirty = true
      if (reading || !active) return
      reading = true
      try {
        while (active && dirty) {
          dirty = false
          if (reset) {
            reset = false
            this.calls = []
            seq = 0n
          }
          const revision = this.decisionRevision
          const refreshDecisions = pendingDecisions(project).then(decisions => {
            if (!active || revision !== this.decisionRevision) return
            if (this.decision?.id !== decisions.at(-1)?.id) this.answerError = undefined
            this.decisions = decisions
            this.decisionError = undefined
            this.changed()
          }, error => {
            if (!active) return
            this.decisionError = error.message
            this.changed()
          })
          const refreshCalls = readActivity(id, seq).then(page => {
            if (!active || reset) return
            seq = page.seq
            this.apply(page.events, page.busy)
            this.activityError = undefined
            this.changed()
          }, error => {
            if (!active) return
            this.activityError = error.message
            this.changed()
          })
          await Promise.all([refreshDecisions, refreshCalls])
        }
      } finally { reading = false }
    }
    const off = onServerEvent(e => {
      if (e.type === 'reconnected') reset = true
      else if (e.type !== 'mcpChanged' || e.id !== id && !e.id?.startsWith(id + '-helper-')) return
      if (e.answered) this.answered(e.answered)
      this.changed()
      void refresh()
    })
    this.wake = refresh
    void refresh()
    return () => {
      active = false
      off()
      this.wake = undefined
      this.calls = []
      this.decisions = []
      this.answering = this.answerError = this.decisionError = this.activityError = undefined
      this.changed()
    }
  }

  retry() { this.wake?.() }

  async answer(id: string, allow: boolean) {
    if (this.answering || id !== this.decision?.id) return
    this.answering = id
    this.answerError = undefined
    this.changed()
    try {
      await api('/api/mcp/resolve', { id, allow })
      if (this.answering === id) this.answered(id)
    } catch (error) {
      if (this.decision?.id === id) this.answerError = (error as Error).message
    } finally {
      if (this.answering === id) {
        this.answering = undefined
        this.changed()
        this.retry()
      }
    }
  }
}

export type HandoffKind = 'draft' | 'comments'

/** Preparing a preview never contacts an external client. Submitted Card
 * paths are project-relative, including the parent Cards of a child scope. */
export class Handoff extends Observable {
  readonly prompt: string
  submitting = false
  submitted = false
  error?: string

  constructor(private session: ProjectSession, readonly kind: HandoffKind, scope: string[], readonly cards: string[]) {
    super()
    this.prompt = cardRequest(session.dir, kind, scope, cards)
  }

  get canSubmit() {
    const s = this.session
    return !!s.projectId && s.connected && !s.dirty && !(this.kind === 'draft' && s.runActive) &&
      !!this.cards.length && !this.submitting && !this.submitted
  }

  async submit() {
    if (!this.canSubmit) return
    this.submitting = true
    this.error = undefined
    this.changed()
    try {
      const reply = await api<{ accepted: boolean }>('/api/mcp/handoff', { project_id: this.session.projectId, kind: this.kind, cards: this.cards })
      this.submitted = reply.accepted
      if (!this.submitted) this.error = L('MCP に依頼を登録できませんでした。')
    } catch (error) { this.error = (error as Error).message }
    finally { this.submitting = false; this.changed() }
  }
}
