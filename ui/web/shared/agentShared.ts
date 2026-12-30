// The Web and native clients use the same wording for external MCP requests.
import shared from '../../../hostd/agent/Shared/agent.json'

/** `{name}` in a text replaced by its value, in one pass (values are not read again). */
function fill(text: string, values: Record<string, string>): string {
  return text.replace(/\{(\w+)\}/g, (m, k: string) => values[k] ?? m)
}

export function cardRequest(project: string, kind: 'draft' | 'comments', scope: string[], cards: string[]): string {
  const request = kind === 'draft' ? shared.draftRequest : shared.commentRequest
  const where = scope.length ? fill(shared.draftRequest.child, { scope: scope.join('/') }) : shared.draftRequest.root
  const open = `Use Tsugumi MCP to open the project at ${JSON.stringify(project)} with tsugumi_open.`
  return open + '\n\n' + fill(request.text, { where, list: cards.map(card => `- ${card}`).join('\n') })
}
