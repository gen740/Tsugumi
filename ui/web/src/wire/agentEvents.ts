import { api } from '../api'
import { DecisionState } from '../../shared/gen/tsugumi/agent/decision-state'
import type { EventKind } from '../../shared/gen/tsugumi/agent/event-kind'

export interface McpEvent {
  id: string
  kind: EventKind
  name?: string
  input?: string
  ok: boolean
}

export interface Decision {
  id: string
  project_id: string
  state: DecisionState
  call_id?: string
  asked: string[]
}

interface EventsPage { events: { event: McpEvent }[]; next_seq: bigint; busy: boolean }
interface DecisionPage { decisions: Decision[]; next_cursor: string }

/** hostd retains a bounded activity window. A reconnect can reach a fresh
 * host whose sequence starts at zero. */
export async function readActivity(id: string, after: bigint) {
  const limit = 200
  const events: McpEvent[] = []
  for (;;) {
    const page = await api<EventsPage>('/api/mcp/events', { conversation_id: id, after_seq: String(after), limit })
    events.push(...page.events.map(row => row.event))
    const seq = BigInt(page.next_seq)
    if (page.events.length < limit || seq <= after) return { events, seq, busy: page.busy }
    after = seq
  }
}

/** Pending decisions outlive activity history. Ask for the whole project,
 * including scoped MCP sessions, and keep the cursor as an exact integer. */
export async function pendingDecisions(project: string) {
  const pending: Decision[] = []
  let cursor = '0'
  do {
    const page = await api<DecisionPage>('/api/mcp/decisions', { project_id: project, cursor })
    pending.push(...page.decisions.filter(d => d.project_id === project && d.state === DecisionState.pending))
    cursor = page.next_cursor
  } while (cursor && cursor !== '0')
  return pending
}
