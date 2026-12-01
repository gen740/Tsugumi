import type { ChatRowKind } from './gen/tsugumi/agent/chat-row-kind'
import type { ChatRowState } from './gen/tsugumi/agent/chat-row-state'
import type { Role } from './gen/tsugumi/agent/role'

/** A helper's Cards to read, change and run; a missing list is unrestricted. */
export interface HelperScope { read?: string[]; write?: string[]; run?: string[] }

// Host-owned structure. Clients only select the language and draw these rows.
export interface ChatRow {
  id: string; kind: ChatRowKind; role: Role; text: string; name: string
  arguments: string; result: string; state: ChatRowState; archived: boolean
  summaryJa: string; summaryEn: string; scope?: HelperScope
  instruction: string; failed: number; recovered: number
  links: { title: string; url: string }[]; children: ChatRow[]
}
