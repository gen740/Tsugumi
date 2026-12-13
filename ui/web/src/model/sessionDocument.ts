import { SessionConnection } from './sessionConnection'
import { fileCard, fileComments, fileProject } from '../../shared/gen/document-values'
import { parameterFloat } from './cardParameters'
import { type CardKind, definitionKind } from './cardDefinition'
import { type CardComment, cardComments } from './cardComments'
import { DocumentRevisions } from './documentRevisions'
import { connectionsOf, SavePresence } from './presence'
import { layoutHost } from '../wire/hostLayout'
import { parse, arr, clone, dbl, get, isObj, J, jeq, JObj, num, obj, serialize, str, tryParse } from '../../shared/json'
import { D, R, RPCError, s, segs, sOpt, rpcErrorText } from '../wire/rpc'
import { type CardKey, defEq, type DefinitionDraft, diag, type Diagnostic, type ExternalProject, key, path, type PortInfo, type ResolvedCard } from './documentValues'
import { cardNotes, layoutView, noteId } from './documents'
import { L } from '../i18n'

const mapEq = <V>(a: Map<string, V>, b: Map<string, V>, eq: (x: V, y: V) => boolean) =>
  a.size === b.size && [...a].every(([k, v]) => b.has(k) && eq(v, b.get(k)!))

/** How hostd's project operations name a project prefix ("" or
 *  "externals/<name>/…"): without its final slash. */
export const prefixFolder = (prefix: string) => prefix.replace(/\/$/, '')

// The project as tsugumid confirmed it: its documents, the files it carries
// (nested projects, notes), the resolved Cards and the derived layout, and
// how to read them by scope and Card. Deltas are applied in revision order.
export abstract class SessionDocument extends SessionConnection {
  abstract readonly folderName: string

  readonly presence = new SavePresence()

  // Confirmed document (owned by core)
  rev = 0n
  executionRev = 0n
  confirmedProject: J = obj()
  confirmedLayout: J = obj()
  confirmedDefinitions = new Map<string, J>()
  confirmedDefinitionMeta = new Map<string, J>()
  /** Externals by folder ("externals/<name>/", nested "…/externals/<name>/"). */
  externals = new Map<string, ExternalProject>()
  /** Bytes of the files the core carries: nested projects' documents and the
   *  canvas notes (notes/<id>.md). */
  protected sourceDocuments = new Map<string, Uint8Array>()
  /** The confirmed layout.bin; confirmedLayout is its view with the notes. */
  protected confirmedLayoutBytes: Uint8Array = new Uint8Array()
  sources = new Map<string, { hash: string; size: bigint }>()
  resolution = new Map<CardKey, ResolvedCard>()
  diagnostics: Diagnostic[] = []
  executionServices: R.ExecutionServiceT[] = []

  // Draft
  project: J = obj()
  layout: J = obj()

  protected readonly documentRevisions = new DocumentRevisions()

  get definitions(): Map<string, J> { return this.confirmedDefinitions }
  get definitionMeta(): Map<string, J> { return this.confirmedDefinitionMeta }
  get sourcePaths(): string[] { return [...this.sources.keys()].sort() }

  async refreshExecutionServices() {
    const client = this.client
    if (!client) return
    const snapshot = await client.call<R.ProjectSnapshotT>(R.RequestPayload.ProjectInspectRequest, new R.ProjectInspectRequestT())
    if (this.client !== client || snapshot.rev !== this.rev) return
    this.applyResolution(snapshot.resolution, snapshot.diagnostics)
    this.executionServices = snapshot.executionServices
    this.changed()
  }

  protected readDefinitions(defs: R.DefinitionT[]) {
    for (const d of defs) {
      const id = s(d.id)
      const c = d.card ? fileCard(d.card) : undefined
      if (c !== undefined) this.confirmedDefinitions.set(id, c)
      const m = cardNotes(sOpt(d.readme), d.comments ? fileComments(d.comments) : undefined)
      if (m !== undefined) this.confirmedDefinitionMeta.set(id, m)
      else this.confirmedDefinitionMeta.delete(id)
    }
  }

  protected applyResolution(res: R.ResolvedCardT[], diags: D.DiagnosticT[]) {
    const r = new Map<CardKey, ResolvedCard>()
    const all = diags.map(diag)
    const port = (x: D.PortT): PortInfo => ({
      name: s(x.name), rootType: sOpt(x.rootType),
      mergeMemberTypes: x.mergeMemberTypes.map(s),
    })
    for (const rc of res) {
      const p = segs(rc.card)
      const d = rc.diagnostics.map(diag)
      r.set(key(p), { path: p, inputs: rc.inputs.map(port), outputs: rc.outputs.map(port), diagnostics: d,
        parameters: (rc.parameters ?? []).flatMap<{ name: string; type: string; value: J }>(p => {
          const v = p.value
          const name = s(p.name)
          if (v instanceof R.BoolParameterT) return [{ name, type: 'bool', value: v.value }]
          if (v instanceof R.IntParameterT) return [{ name, type: 'int', value: num(v.value) }]
          if (v instanceof R.FloatParameterT && v.value !== null) return [{ name, type: 'float', value: parameterFloat(v.value) }]
          if (v instanceof R.StringParameterT) return [{ name, type: 'string', value: s(v.value) }]
          if (v instanceof R.BoolListParameterT) return [{ name, type: '[bool]', value: v.value }]
          if (v instanceof R.IntListParameterT) return [{ name, type: '[int]', value: v.value.map(num) }]
          if (v instanceof R.FloatListParameterT) return [{ name, type: '[float]', value: v.value.map(parameterFloat) }]
          if (v instanceof R.StringListParameterT) return [{ name, type: '[string]', value: v.value.map(s) }]
          return []
        }) })
      all.push(...d)
    }
    this.resolution = r
    this.diagnostics = all
  }

  protected applyDelta(d: R.DocumentDeltaT) {
    this.documentRevisions.receive(d, delta => this.applyOrderedDelta(delta))
  }

  protected applyOrderedDelta(d: R.DocumentDeltaT) {
    if (d.baseRev !== this.rev) {
      if (d.rev !== null && d.rev <= this.rev) return // already applied (our own save reply)
      this.reconnect()
      return
    }
    const beforePresence = connectionsOf(this.confirmedProject)
    this.presence.finish()
    this.rev = d.rev ?? this.rev
    this.executionRev = d.executionRev ?? this.executionRev
    if (d.project) this.confirmedProject = fileProject(d.project)
    if (d.layoutChanged) this.confirmedLayoutBytes = Uint8Array.from(d.layout)
    for (const id of d.definitionsRemoved) {
      this.confirmedDefinitions.delete(s(id))
      this.confirmedDefinitionMeta.delete(s(id))
    }
    this.readDefinitions(d.definitionsUpsert)
    this.applySources(d.sourcesUpsert, d.sourcesRemoved.map(s))
    this.confirmedLayout = this.layoutAt('')
    if (d.origin === 'agent') {
      const cards = [...d.definitionsUpsert.map(x => s(x.id)), ...d.sourcesUpsert.flatMap(x => {
        const parts = s(x.path).split('/')
        return parts[0] === 'definitions' && parts.length >= 3 ? [parts[1]] : []
      })]
      this.presence.saved(cards, beforePresence, connectionsOf(this.confirmedProject), Date.now() / 1000)
    }
    this.refreshDerivedLayout()
    this.applyResolution(d.resolution, d.diagnostics)
    this.project = clone(this.confirmedProject)
    this.layout = clone(this.confirmedLayout)
  }

  /** Confirmed definitions as definition files (card, meta, link). */
  get confirmedDefinitionDrafts(): Map<string, DefinitionDraft> {
    const d = new Map<string, DefinitionDraft>()
    for (const [id, c] of this.confirmedDefinitions) d.set(id, { card: c, meta: this.confirmedDefinitionMeta.get(id) })
    return d
  }

  private isSubgraph(prefix: string, id: string): boolean {
    const card = prefix === '' ? this.definitions.get(id) : this.external(prefix)?.definitions.get(id)?.card
    return definitionKind(card) === 'subgraph'
  }

  /** The project a scope's Cards are written in: "" for this project,
   *  "externals/<name>/" (nested further) inside a Card in Card; undefined
   *  when the scope is not a Card in Card. */
  projectPrefix(scope: string[]): string | undefined {
    let prefix = ''
    for (const id of scope) {
      if (!this.isSubgraph(prefix, id)) return undefined
      prefix += `externals/${id}/`
    }
    return prefix
  }

  /** An external's documents with the draft applied. */
  external(prefix: string): ExternalProject | undefined {
    return this.externals.get(prefix)
  }

  private graph(scope: string[]): J | undefined {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined) return undefined
    return prefix === '' ? get(this.project, 'canvas') : get(this.external(prefix)?.project, 'canvas')
  }

  /** Cards of a scope: this project's, or (inside a Card in Card) the external's. */
  cards(scope: string[]): J[] {
    return arr(get(this.graph(scope), 'cards')) ?? []
  }

  connections(scope: string[]): J[] {
    return arr(get(this.graph(scope), 'connections')) ?? []
  }

  /** The layout a scope's Cards, notes and groups are kept in. */
  layoutOf(scope: string[]): J {
    const prefix = this.projectPrefix(scope)
    if (!prefix) return this.layout
    return this.external(prefix)?.layout ?? obj()
  }

  /** A Card's key in the layout of its scope (inside a Card in Card: its id). */
  layoutKey(k: CardKey): string {
    const p = path(k)
    return p.length > 1 ? p[p.length - 1] : k
  }

  instance(k: CardKey): JObj | undefined {
    const p = path(k)
    const last = p[p.length - 1]
    if (last === undefined) return undefined
    const c = this.cards(p.slice(0, -1)).find((c) => str(get(c, 'id')) === last)
    return isObj(c) ? c : undefined
  }

  private split(k: CardKey): { id: string; prefix: string } | undefined {
    const p = path(k)
    const id = p[p.length - 1]
    const prefix = this.projectPrefix(p.slice(0, -1))
    return id === undefined || prefix === undefined ? undefined : { id, prefix }
  }

  /** The Card's definition files with the draft applied (its own project's, or the external's). */
  cardDefinitionDraft(k: CardKey): DefinitionDraft | undefined {
    const sp = this.split(k)
    if (!sp) return undefined
    if (sp.prefix) return this.external(sp.prefix)?.definitions.get(sp.id)
    const card = this.confirmedDefinitions.get(sp.id)
    return card === undefined ? undefined : { card, meta: this.confirmedDefinitionMeta.get(sp.id) }
  }

  /** The Card's settings (its _card.json). */
  cardDefinition(k: CardKey): J | undefined {
    return this.cardDefinitionDraft(k)?.card
  }

  /** The Card's notes: {title, description, content, comments}. */
  cardMeta(k: CardKey): J | undefined {
    return this.cardDefinitionDraft(k)?.meta
  }

  /** The external project of a Card in Card ("externals/<name>/…"), if it is one. */
  cardExternal(k: CardKey): string | undefined {
    const sp = this.split(k)
    if (!sp) return undefined
    return this.isSubgraph(sp.prefix, sp.id) ? `${sp.prefix}externals/${sp.id}/` : undefined
  }

  /** The folder of the Card's definition, project relative ("definitions/<id>/"). */
  definitionDir(k: CardKey): string | undefined {
    const sp = this.split(k)
    return sp ? `${sp.prefix}definitions/${sp.id}/` : undefined
  }

  /** A Card in Card's ports: its external's boundary. */
  boundary(k: CardKey): J | undefined {
    const ext = this.cardExternal(k)
    const boundary = ext ? get(this.external(ext)?.project, 'boundary') : undefined
    if (!boundary) return undefined
    return obj(['inputs', 'outputs'].map(side => [side, obj((arr(get(boundary, side)) ?? []).flatMap(port => {
      const name = str(get(port, 'name'))
      return name ? [[name, port]] : []
    }))]))
  }

  /** What the user asks of this Card, in the order written. */
  comments(k: CardKey): CardComment[] {
    return cardComments(this.cardMeta(k))
  }

  /** Comments not resolved yet. */
  openComments(k: CardKey): CardComment[] {
    return this.comments(k).filter((c) => !c.resolved)
  }

  changeRequests(k: CardKey): CardComment[] { return this.openComments(k).filter(c => !c.finding) }

  /** The Cards of a scope with change requests not resolved yet. */
  cardsWithOpenComments(scope: string[]): CardKey[] {
    return this.cards(scope).map((c) => str(get(c, 'id'))).filter((x): x is string => !!x)
      .map((id) => key([...scope, id])).filter((k) => this.changeRequests(k).length > 0)
  }

  derivedLayouts = new Map<string, J>()
  protected layoutTasks = new Map<string, Promise<void>>()

  refreshDerivedLayout(prefix = '') {
    const graph = prefix ? this.externals.get(prefix)?.project ?? obj() : this.confirmedProject
    const saved = prefix ? this.externals.get(prefix)?.layout ?? obj() : this.confirmedLayout
    const definitions = prefix ? this.externals.get(prefix)?.definitions ?? new Map<string, DefinitionDraft>() : this.confirmedDefinitionDrafts
    const task = this.layoutHost.complete(serialize(graph), serialize(saved),
      Object.fromEntries([...definitions].map(([id, d]) => [id, serialize(d.card)])))
      .then(text => {
        const currentGraph = prefix ? this.externals.get(prefix)?.project ?? obj() : this.confirmedProject
        const currentLayout = prefix ? this.externals.get(prefix)?.layout ?? obj() : this.confirmedLayout
        const currentDefinitions = prefix ? this.externals.get(prefix)?.definitions ?? new Map<string, DefinitionDraft>() : this.confirmedDefinitionDrafts
        if (this.layoutTasks.get(prefix) !== task || !jeq(graph, currentGraph) || !jeq(saved, currentLayout) || !mapEq(definitions, currentDefinitions, defEq)) return
        this.derivedLayouts.set(prefix, parse(text))
        this.changed()
      }).catch(error => {
        if (this.layoutTasks.get(prefix) !== task) return
        this.derivedLayouts.delete(prefix)
        this.notice = rpcErrorText(error)
        this.changed()
      })
    this.layoutTasks.set(prefix, task)
    return task
  }

  /** Waits for the placement inputs currently shown in this scope. */
  async waitForPlacement(k: CardKey): Promise<boolean> {
    const scope = path(k).slice(0, -1)
    while (true) {
      const prefix = this.projectPrefix(scope)
      if (prefix === undefined || !this.instance(k)) return false
      const saved = get(this.layoutOf(scope), 'cards', this.layoutKey(k))
      if (dbl(get(saved, 'x')) !== undefined && dbl(get(saved, 'y')) !== undefined) return true
      const layout = this.layoutTasks.get(prefix)
      await layout
      if (layout !== this.layoutTasks.get(prefix)) continue
      return this.projectPrefix(scope) === prefix && this.instance(k) !== undefined &&
        get(this.derivedLayouts.get(prefix), 'cards', this.layoutKey(k)) !== undefined
    }
  }

  position(k: CardKey): { x: number; y: number } {
    const scope = path(k).slice(0, -1)
    const key = this.layoutKey(k)
    const saved = get(this.layoutOf(scope), 'cards', key)
    const x = dbl(get(saved, 'x')), y = dbl(get(saved, 'y'))
    if (x !== undefined && y !== undefined) return { x, y }
    const derived = get(this.derivedLayouts.get(this.projectPrefix(scope) ?? ''), 'cards', key)
    return { x: dbl(get(derived, 'x')) ?? 0, y: dbl(get(derived, 'y')) ?? 0 }
  }

  /** The text of a carried file. */
  private carriedText(path: string): string | undefined {
    const bytes = this.sourceDocuments.get(path)
    return bytes ? new TextDecoder().decode(bytes) : undefined
  }

  /** The layout view of a project ("" or "externals/<p>/…"): its layout.bin
   *  and the text of its notes. */
  protected layoutAt(prefix: string): JObj {
    const notes = new Map<string, string>()
    for (const path of this.sourceDocuments.keys()) {
      const id = noteId(prefix, path)
      if (id !== undefined && path.slice(prefix.length).split('/').length === 2) notes.set(id, this.carriedText(path) ?? '')
    }
    try {
      return layoutView(prefix ? this.sourceDocuments.get(prefix + 'layout.bin') : this.confirmedLayoutBytes, notes)
    } catch (error) {
      this.notice = `${prefix}layout.bin: ${rpcErrorText(error)}`
      return obj()
    }
  }

  protected applySources(upserts: R.SourceInfoT[], removed: string[]) {
    let changed = false
    for (const path of removed) {
      this.sources.delete(path)
      changed = this.sourceDocuments.delete(path) || changed
    }
    for (const src of upserts) {
      const path = s(src.path)
      this.sources.set(path, { hash: s(src.hash), size: src.sizeBytes ?? 0n })
      // A carried file: a nested project's documents or a note (which may be empty).
      if (!src.document.length && noteId(path.slice(0, path.lastIndexOf('notes/')), path) === undefined) continue
      changed = true
      this.sourceDocuments.set(path, Uint8Array.from(src.document))
    }
    if (!changed) return
    const json = (path: string): J | undefined => {
      const text = this.carriedText(path)
      if (text === undefined) return undefined
      try { return parse(text) } catch (error) {
        this.notice = `${path}: ${rpcErrorText(error)}`
        return undefined
      }
    }
    const found = new Map<string, ExternalProject>()
    for (const path of this.sourceDocuments.keys()) {
      if (!path.endsWith('/tsugumi.json')) continue
      const prefix = path.slice(0, -'tsugumi.json'.length)
      const project = json(path)
      if (project === undefined) continue
      found.set(prefix, { project, layout: this.layoutAt(prefix), definitions: new Map() })
    }
    for (const path of this.sourceDocuments.keys()) {
      if (!path.endsWith('/_card.json')) continue
      const card = json(path)
      if (card === undefined) continue
      const dir = path.slice(0, -'_card.json'.length)
      const split = dir.lastIndexOf('/', dir.length - 2) + 1
      const id = dir.slice(split, -1)
      const prefix = dir.slice(0, split - 'definitions/'.length)
      found.get(prefix)?.definitions.set(id, {
        card, meta: cardNotes(this.carriedText(dir + 'README.md'), tryParse(this.carriedText(dir + '_comments.json') ?? '')),
      })
    }
    const previous = this.externals
    this.externals = found
    for (const prefix of previous.keys()) if (!found.has(prefix)) {
      this.derivedLayouts.delete(prefix)
      this.layoutTasks.delete(prefix)
    }
    for (const [prefix, next] of found) {
      const old = previous.get(prefix)
      if (!old || !jeq(old.project, next.project) || !jeq(old.layout, next.layout) ||
        !mapEq(old.definitions, next.definitions, defEq)) void this.refreshDerivedLayout(prefix)
    }
  }

  kind(k: CardKey): CardKind {
    return definitionKind(this.cardDefinitionDraft(k)?.card)
  }

  /** A human-facing title from the Card's README. */
  displayName(k: CardKey): string {
    return str(get(this.cardMeta(k), 'title')) ?? (path(k).pop() || k)
  }

  /** A human-readable path. Pass the original segments to tools and links. */
  displayPath(segments: string[]): string {
    return segments.map((_, i) => this.displayName(key(segments.slice(0, i + 1)))).join('/')
  }

  scopeName(scope: string[]): string {
    return scope.length === 0 ? str(get(this.project, 'name')) || this.folderName : this.displayName(key(scope))
  }

  /** The Cards in Card of a scope, for the hierarchy. */
  childScopes(scope: string[]): string[][] {
    return this.cards(scope).flatMap((c) => {
      const id = str(get(c, 'id'))
      return id && this.cardExternal(key([...scope, id])) !== undefined ? [[...scope, id]] : []
    })
  }

  /** Definition folders of this project that no Card uses. */
  get unplacedDefinitions(): string[] {
    const used = new Set(this.cards([]).map((c) => str(get(c, 'id'))))
    return [...this.definitions.keys()].filter((id) => !used.has(id)).sort()
  }

  /** A project file's bytes at this revision (a sound to preview). */
  async readSource(p: string): Promise<Uint8Array> {
    if (!this.client) throw new RPCError('disconnected', L('接続していません'))
    return this.client.readFile(p, this.rev)
  }

  /** Source text as the draft sees it. */
  async sourceText(p: string): Promise<string> {
    if (!this.client) throw new RPCError('disconnected', L('接続していません'))
    return new TextDecoder().decode(await this.client.readFile(p, this.rev))
  }

  notes(scope: string[]): J[] {
    return (arr(get(this.layoutOf(scope), 'notes')) ?? []).filter((n) => (str(get(n, 'scope')) ?? '') === '')
  }

  /** The scope whose layout holds a note or group (ids are unique). */
  scopeHolding(field: string, id: string): string[] | undefined {
    const has = (l: J) => (arr(get(l, field)) ?? []).some((x) => str(get(x, 'id')) === id)
    if (has(this.layout)) return []
    const queue = this.childScopes([])
    while (queue.length) {
      const sc = queue.shift()!
      if (has(this.layoutOf(sc))) return sc
      queue.push(...this.childScopes(sc))
    }
    return undefined
  }

  note(id: string): JObj | undefined {
    const sc = this.scopeHolding('notes', id)
    if (!sc) return undefined
    const n = (arr(get(this.layoutOf(sc), 'notes')) ?? []).find((n) => str(get(n, 'id')) === id)
    return isObj(n) ? n : undefined
  }

  groups(scope: string[]): JObj[] {
    return (arr(get(this.layoutOf(scope), 'groups')) ?? []).filter((g): g is JObj => isObj(g) && (str(g.get('scope')) ?? '') === '')
  }

  /** Where a scope's boundary ports are drawn (inside a Card in Card). */
  boundaryPosition(scope: string[], side: string): { x: number; y: number } | undefined {
    const v = get(this.layoutOf(scope), 'boundary', side)
    const x = dbl(get(v, 'x')), y = dbl(get(v, 'y'))
    return x !== undefined && y !== undefined ? { x, y } : undefined
  }

  layoutHost = layoutHost

  nixPathLock(prefix: string): J | undefined {
    const text = this.carriedText(prefix + 'tsugumi.lock')
    try { return text === undefined ? undefined : parse(text) }
    catch { return undefined }
  }

  /** The inner endpoint exported as a port of a Card in Card. */
  boundaryEndpoint(k: CardKey, port: string, output: boolean): [CardKey, string] | undefined {
    const ep = get(this.boundary(k), output ? 'outputs' : 'inputs', port)
    const c = str(get(ep, 'card')), p = str(get(ep, 'port'))
    return c && p ? [key([...path(k), c]), p] : undefined
  }

  boundaryInputSource(scope: string[], port: string): [CardKey, string] | undefined {
    const container = scope.at(-1)
    if (!container) return
    const parent = scope.slice(0, -1)
    const links = this.connections(parent).filter((c) => str(get(c, 'to', 'card')) === container && str(get(c, 'to', 'port')) === port)
    if (links.length !== 1) return
    const from = str(get(links[0], 'from', 'card')), output = str(get(links[0], 'from', 'port'))
    return from && output ? [key([...parent, from]), output] : undefined
  }
}
