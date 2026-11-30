import type { ChatRowKind } from './gen/tsugumi/agent/chat-row-kind'
import type { ChatRowState } from './gen/tsugumi/agent/chat-row-state'
import type { Role } from './gen/tsugumi/agent/role'

// Host-owned structure. Clients only select the language and draw these rows.
export interface ChatRow {
  id: string; kind: ChatRowKind; role: Role; text: string; name: string
  arguments: string; result: string; state: ChatRowState; archived: boolean
  summaryJa: string; summaryEn: string; scopeJa: string; scopeEn: string
  instruction: string; failed: number; recovered: number
  links: { title: string; url: string }[]; children: ChatRow[]
}
