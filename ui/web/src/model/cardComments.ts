import { arr, bool, get, type J, str } from '../../shared/json'
import { L } from '../i18n'

/** What the user and the Agent write about a Card (_comments.json), and the record
 *  of who did what ("agent" or "user"; absent when not recorded). */
export interface CardComment {
  id: string
  text: string
  resolved: boolean
  finding?: boolean
  /** One line on what was done about it. */
  resolution?: string
  author?: string
  editedBy?: string
  stateBy?: string
  /** The Cards the save that resolved it changed. */
  cards: string[]
}

export function cardComments(meta: J | undefined): CardComment[] {
  return (arr(get(meta, 'comments')) ?? []).flatMap((c) => {
    const id = str(get(c, 'id')), text = str(get(c, 'text'))
    return id && text !== undefined ? [{
      id, text, resolved: bool(get(c, 'resolved')) ?? false, finding: bool(get(c, 'finding')) ?? false, resolution: str(get(c, 'resolution')) || undefined,
      author: str(get(c, 'author')), editedBy: str(get(c, 'edited_by')), stateBy: str(get(c, 'state_by')),
      cards: (arr(get(c, 'cards')) ?? []).map((x) => str(x)).filter((x): x is string => !!x),
    }] : []
  })
}

/** Who did something to a comment, for the sentences that say so. */
export const commentActor = (by: string | undefined) => (by === 'agent' ? 'Agent' : by === 'user' ? L('あなた') : undefined)
/** "Resolved by the Agent", or undefined when who did it is not recorded. */
export const commentDone = (by: string | undefined, what: string) => (by === 'agent' ? L('Agent が{0}', what) : by === 'user' ? L('あなたが{0}', what) : undefined)

/** What a version or a save did to a comment, and who did it when that is recorded. */
export function commentChange(change: string, by?: string): string {
  const what = ({ added: L('追加'), edited: L('編集'), resolved: L('解決'), reopened: L('開き直し'), removed: L('削除') } as Record<string, string>)[change] ?? change
  const who = commentActor(by)
  return who ? L('{0}（{1}）', what, who) : what
}
