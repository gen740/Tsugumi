import type { ChatRow } from '../../shared/chatPresentation'
import type { HelperState } from '../../shared/gen/tsugumi/agent/helper-state'
import type { Role } from '../../shared/gen/tsugumi/agent/role'
import type { ToolState } from '../../shared/gen/tsugumi/agent/tool-state'
import type { ModelPurpose } from '../../shared/gen/tsugumi/service/model-purpose'
// Presentation DTOs of the Agent the page's host adapter assembles.
type ContentBlock =
  | { type: 'text'; text: string }
  | { type: 'tool_use'; id: string; name: string; input: string }
  | { type: 'tool_result'; tool_use_id: string; content: string; is_error: boolean; images?: ToolImage[] }
  /** A search the provider ran: what was asked and what came back. */
  | { type: 'web_search'; id: string; query: string; sources: WebSource[]; error?: string }

interface WebSource { url: string; title?: string }

/** An image in a tool's result (a PNG read from
 *  the project or an artifact), which the model sees as an image, never as text. */
interface ToolImage { media_type: string; data: string }

interface ChatMessage {
  role: Role
  content: ContentBlock[]
  /** What the chat shows for a request the app wrote for the model (the
   *  model gets `content`; this is never sent). */
  display?: string
}

interface ToolRecord {
  id: string
  name: string
  arguments: string
  opId?: string
  state: ToolState
  result?: string
}

export interface Conversation {
  id: string
  title?: string
  updatedAt: number
  messages: ChatMessage[]
  /** Messages replaced by the summary when the context was compacted. */
  archive: ChatMessage[]
  tools: ToolRecord[]
  rows: ChatRow[]
  helpers?: { call_id: string; task: number; messages: ChatMessage[]; state: HelperState }[]
  /** inputTokens: context of the last request (uncached, cache read and cache
   *  written); the cache counts add up over the conversation. */
  usage: { inputTokens: number; outputTokens: number; cacheReadTokens?: number; cacheWriteTokens?: number }
  summary?: string
}


// ---- Provider ------------------------------------------------------------------

export interface ProviderConfig {
  purpose?: ModelPurpose
  name: string
  model: string
  /** Wire protocol of the endpoint. */
  api: 'anthropicMessages' | 'openAIResponses'
  /** How requests are authorized: none (the local fixture), an API key, or
   *  the user's ChatGPT plan (Sign in with ChatGPT). */
  auth: 'none' | 'apiKey' | 'chatgpt'
  /** Opaque references to settings, accounts in hostd. */
  profile?: string
  accountProfile?: string
  /** The chat's choices in the model menu, already checked against the model
   *  (modelChoices). None for the requests that are not the Agent's work. */
  usesChoices?: boolean
  effort?: string
  fast?: boolean
}
