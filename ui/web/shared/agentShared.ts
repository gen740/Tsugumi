// What the Swift and the web Agent share (hostd/agent/Shared/agent.json, the
// FlatBuffers JSON text of protocol/agent_catalog.fbs): the RPC
// requests offered as tools, the fields the Agent fills itself, its own
// reference tool and model options.
import shared from '../../../hostd/agent/Shared/agent.json'

export const AGENT = shared

/** A provider as settings (agent.provider) and the catalog name it: the name
 *  of Tsugumi.Service.ProviderId. */
export type ProviderName = 'anthropic' | 'openai' | 'chatgpt' | 'fixture'

/** What a connection offers for a model (hostd/agent/Shared/agent.json, from the
 *  providers' documents). A model not listed offers nothing: nothing is sent
 *  that the provider might refuse. */
export interface ModelOptions {
  efforts: string[]
  /** The level the model uses when none is sent, when its documents say. */
  defaultEffort?: string
  /** Fast mode's price as a multiple of the normal one; none when not offered. */
  fastPrice?: number
}

export function modelOptions(connection: string, model: string): ModelOptions {
  const connections: { provider: string; effort: { default?: string; levels: string[]; models: string[] }[]; fast: { model: string; price: number }[] }[] = shared.modelOptions.connections
  const c = connections.find((entry) => entry.provider === connection)
  const group = c?.effort.find((g) => g.models.includes(model))
  return { efforts: group?.levels ?? [], defaultEffort: group?.default, fastPrice: c?.fast.find((f) => f.model === model)?.price }
}

/** What goes into the chat's requests: the chosen level if the model takes it,
 *  and Fast mode for the model it was turned on for. */
export function modelChoices(connection: string, model: string, effort: string, fastModel: string): { effort?: string; fast: boolean } {
  const o = modelOptions(connection, model)
  return { effort: o.efforts.includes(effort) ? effort : undefined, fast: o.fastPrice !== undefined && fastModel === model }
}

/** `{name}` in a text replaced by its value, in one pass (values are not read again). */
export function fill(text: string, values: Record<string, string>): string {
  return text.replace(/\{(\w+)\}/g, (m, k: string) => values[k] ?? m)
}

/** A change to a comment, as a save's result and the chat row have it. */
export interface SavedComment { card: string; text: string; change: string; by?: string; resolution?: string; cards?: string[] }

/** The comments a tool row's text says its save changed. */
export function savedComments(rowText: string): SavedComment[] {
  const m = /\n→ comments: (.*)\n/.exec(rowText)
  if (!m) return []
  try {
    return JSON.parse(m[1]) as SavedComment[]
  } catch {
    return []
  }
}

/** Model text for the Mac and Web generation buttons comes from agent.json. */
export function cardRequest(kind: 'draftRequest' | 'commentRequest', scope: string[], cards: string[]): string {
  const request = shared[kind]
  const where = scope.length ? fill(shared.draftRequest.child, { scope: scope.join('/') }) : shared.draftRequest.root
  return fill(request.text, { where, list: cards.map(card => `- ${card}`).join('\n') })
}
