// The chat composer's slash commands: what `/` offers and how a line names one.
import { L } from '../i18n'

export interface SlashCommand {
  name: 'compact' | 'run' | 'model'
  /** The command with its optional argument, as the picker shows it. */
  usage: string
  description: string
}

export function slashCommands(): SlashCommand[] {
  return [
    { name: 'compact', usage: L('/compact [焦点]'), description: L('会話を要約して短くする。焦点を書くと、要約で重く扱う点になる') },
    { name: 'run', usage: L('/run [workflow|experiment]'), description: L('開始 Card から実行する。experiment は保存済みの入出力を再利用する') },
    { name: 'model', usage: L('/model [名前]'), description: L('モデルの一覧を出す。名前を書くとこの会話のモデルに切り替える') },
  ]
}

/** The command a sent line names, with its argument; undefined for other text
 *  (a path such as /Users/... is a message, not a command). */
export function parseSlash(text: string): { command: SlashCommand['name']; argument: string } | undefined {
  const match = /^\/([a-z]+)(?:\s+([\s\S]*))?$/.exec(text.trim())
  if (!match) return undefined
  const command = slashCommands().find((c) => c.name === match[1])
  return command && { command: command.name, argument: (match[2] ?? '').trim() }
}

/** The commands offered while the first word of the input is being typed after `/`. */
export function slashCandidates(text: string): SlashCommand[] {
  const match = /^\/([a-z]*)$/.exec(text)
  return match ? slashCommands().filter((c) => c.name.startsWith(match[1])) : []
}
