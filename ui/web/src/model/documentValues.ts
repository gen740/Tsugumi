import { clone, type J, jeq } from '../../shared/json'
import { D, s, segs, sOpt, uuid } from '../wire/rpc'
import type { CardParameter } from './cardParameters'

export type CardKey = string // "a/b"
export const key = (p: string[]): CardKey => p.join('/')
export const path = (k: CardKey): string[] => (k ? k.split('/') : [])

export interface Diagnostic {
  id: string
  error: boolean
  code: string
  message: string
  card?: string[]
  path?: string
  offset?: bigint
}

export const diag = (d: D.DiagnosticT): Diagnostic => ({
  id: uuid(), error: d.severity !== D.Severity.warning, code: s(d.code), message: s(d.message),
  card: d.card ? segs(d.card) : undefined, path: sOpt(d.path), offset: d.offset ?? undefined,
})

export interface PortInfo {
  name: string
  rootType?: string
  mergeMemberTypes?: string[]
}

export function portTypeName(port?: PortInfo): string | undefined {
  if (port?.mergeMemberTypes?.length) return port.mergeMemberTypes.join(' | ')
  return port?.rootType
}

export interface ResolvedCard {
  path: string[]
  inputs: PortInfo[]
  outputs: PortInfo[]
  diagnostics: Diagnostic[]
  parameters?: CardParameter[]
}

/** Draft of one Card's definition: `_card.json`, and its notes (README.md's
 *  description and body and _comments.json, as {description, content,
 *  comments}; see documents.ts). */
export interface DefinitionDraft {
  card: J
  meta?: J
}

/** A project inside this one (externals/<name>/, nested further): the inner
 *  canvas of a Card in Card. A copy owned by this project, edited here like
 *  the project's own documents (written back as its files). */
export interface ExternalProject {
  project: J
  layout: J
  /** Card id -> its definition files (_card.json, README.md, _comments.json). */
  definitions: Map<string, DefinitionDraft>
}

export const defEq = (a: DefinitionDraft | undefined, b: DefinitionDraft | undefined): boolean =>
  a === b || (!!a && !!b && jeq(a.card, b.card) && jeq(a.meta, b.meta))

export function cloneDef(d: DefinitionDraft): DefinitionDraft {
  return { card: clone(d.card), meta: clone(d.meta) }
}

export function cloneExternal(e: ExternalProject): ExternalProject {
  return { project: clone(e.project), layout: clone(e.layout), definitions: new Map([...e.definitions].map(([k, v]) => [k, cloneDef(v)])) }
}
