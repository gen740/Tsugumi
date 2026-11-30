import { get, type J, str } from '../../shared/json'
import { L } from '../i18n'
import { H } from '../wire/hostLayout'

/** What a Card is, for choosing what the canvas and the editor offer.
 *  `invalid`: its _card.json has no type or one this build does not know (or
 *  one that does not match `external`), a definition error the core reports. */
export type CardKind = 'trigger' | 'checkpoint' | 'merge' | 'collect' | 'draft' | 'subgraph' | 'code' | 'invalid'
/** The _card.json "type" names. */
const KINDS: CardKind[] = ['trigger', 'checkpoint', 'merge', 'collect', 'draft', 'subgraph', 'code']

export const KIND_LABEL: Record<CardKind, string> = {
  trigger: L('開始'), checkpoint: L('チェックポイント'), merge: L('合流'), collect: L('収集'),
  draft: 'Draft', subgraph: 'Card in Card', code: L('処理'), invalid: L('定義エラー'),
}

export const KIND_ICON: Record<CardKind, string> = {
  trigger: 'play.circle', checkpoint: 'flag',
  merge: 'arrow.triangle.merge', collect: 'line.3.horizontal.decrease', draft: 'pencil.and.outline', subgraph: 'link',
  code: 'chevron.left.forwardslash.chevron.right', invalid: 'xmark.octagon',
}

export function cardIcon(kind: CardKind, symbol?: string): string {
  return kind === 'invalid' || !symbol || symbol === 'none' ? KIND_ICON[kind] : symbol
}

export function definitionIcon(def: J | undefined): string {
  return cardIcon(definitionKind(def), str(get(def, 'symbol')))
}

/** A kind by its _card.json "type" name (also VersionCanvasCard.kind, empty
 *  for a definition the daemon cannot read). Anything else is `invalid`: the
 *  Card shows as a definition error, with no ports and no run. */
export const cardKindNamed = (name: string | undefined): CardKind =>
  name !== undefined && (KINDS as string[]).includes(name) ? name as CardKind : 'invalid'

/** A Card’s kind comes from its _card.json type. */
export function definitionKind(def: J | undefined): CardKind {
  return cardKindNamed(str(get(def, 'type')))
}

export const BUILTIN_CARDS = {
  draft: H.BuiltinCard.Draft,
  trigger: H.BuiltinCard.Trigger,
  merge: H.BuiltinCard.Merge,
  collect: H.BuiltinCard.Collect,
  checkpoint: H.BuiltinCard.Checkpoint,
}
export type DefinitionTemplate = keyof typeof BUILTIN_CARDS
export const TEMPLATES: { id: DefinitionTemplate; label: string }[] = [
  { id: 'draft', label: L('Draft') },
  { id: 'trigger', label: L('トリガー') },
  { id: 'merge', label: L('合流') },
  { id: 'collect', label: L('収集') },
  { id: 'checkpoint', label: L('チェックポイント') },
]
export const templateBaseName = (t: DefinitionTemplate) => t === 'trigger' ? 'start' : t

export const NOTE_COLORS: { id: string; label: string }[] = [
  { id: 'yellow', label: L('黄') }, { id: 'blue', label: L('青') }, { id: 'green', label: L('緑') }, { id: 'pink', label: L('桃') }, { id: 'gray', label: L('灰') },
]
