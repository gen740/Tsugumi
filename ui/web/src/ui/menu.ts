import { TEMPLATES, type DefinitionTemplate } from '../model/cardDefinition'
import { L } from '../i18n'

export type MenuItem =
  | { label: string; action?: () => void; disabled?: boolean; destructive?: boolean; checked?: boolean; shortcut?: string; submenu?: MenuItem[] }
  | 'divider'
  | null
  | false
  | undefined

export type TemplatePlacement = { scope: string[]; at: { x: number; y: number } }

export function newCardItems(add: (kind: DefinitionTemplate) => void, pickTemplate: () => void): MenuItem[] {
  return [
    ...TEMPLATES.map(({ id, label }) => ({ label, action: () => add(id) })),
    'divider',
    { label: L('テンプレートから…'), action: pickTemplate },
  ]
}
