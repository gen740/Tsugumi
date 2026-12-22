// The working copy the Card settings window edits: one Card's settings (its
// `_card.json`), notes and sources. Nothing reaches the project until "Apply".
import { CARD_SYSTEMS, implementedCard } from './cardFields'
import { validName } from './names'
import * as H from '../../shared/gen/tsugumi/host'
import { Observable } from './observable'
import { OutputCatalogResult, parseOutputCatalog } from './outputCatalog'
import { CardKey, path } from './documentValues'
import { ProjectSession } from './session'
import { definitionKind, KIND_ICON } from './cardDefinition'
import { CardEditorCategory } from './workspace'
import { arr, bool, clone, get, isObj, J, jeq, numText, serialize, str } from '../../shared/json'
import { R, s, sha256Hex, rpcErrorText } from '../wire/rpc'
import { L } from '../i18n'
import { splitCardNotes } from './documents'
import { RevisionEdit } from './revisionEdit'

/** Whether a source file's content is known. A file that could not be read
 *  is never shown or treated as an empty file. */
type SourceLoad = { state: 'loading' } | { state: 'loaded' } | { state: 'failed'; error: string }

/** Local working copy of one Card. It follows what changes elsewhere while it
 *  is open (the Agent, the canvas): settings and files not touched here take
 *  the new content; changes on both sides require an explicit overwrite or
 *  reload choice. */
export class CardEditorModel extends Observable {
  definition?: J
  meta?: J
  /** Loaded or edited source text. */
  texts = new Map<string, string>()
  removed = new Set<string>()
  created = new Set<string>()
  renames = new Map<string, string>()
  private renameDestinations = new Map<string, string | undefined>()
  message?: string
  applying = false
  readonly revisionEdit = new RevisionEdit()
  /** Category shown in the window (kept with the model, so edits and the place survive switching). */
  category: CardEditorCategory = 'general'
  loads = new Map<string, SourceLoad>()
  /** Bumped by every reload, so open editors read their file again if needed. */
  generation = 0
  /** Files open as tabs and the one shown (kept across categories and applies). */
  openFiles: string[] = []
  shownFile?: string
  collapsedFolders = new Set<string>()
  private baseDefinition?: J
  private baseMeta?: J
  private baseTexts = new Map<string, string>()
  /** Source hash when each file was read. */
  private baseHashes = new Map<string, string>()

  constructor(readonly session: ProjectSession, readonly cardKey: CardKey) {
    super()
    this.reload()
  }

  /** The execution services that can enforce this Card's CPU and memory limits. */
  get limitWorkers() {
    const def = this.definition
    const folders = arr(get(def, 'grants', 'hostPaths')) ?? []
    const devices = arr(get(def, 'grants', 'devices')) ?? []
    const gui = bool(get(def, 'grants', 'gui'))
    const filesystem = bool(get(def, 'sandbox', 'filesystem'))
    return this.session.executionServices.filter(worker => {
      if (!worker.available || !worker.resourceLimits) return false
      const native = s(worker.nativeSystem)
      if (!worker.systems.map(s).includes(this.systems.includes(native) ? native : this.systems[0])) return false
      if (gui && !worker.sandbox?.gui || folders.length && !(filesystem && worker.sandbox?.hostPaths)) return false
      if (devices.length && !(filesystem && worker.sandbox?.devices)) return false
      return worker.kind === R.ExecutionServiceKind.local ||
        (filesystem && bool(get(def, 'sandbox', 'pid')) && !bool(get(def, 'reuseWorker')))
    })
  }

  /** The Card's definition folder name (its id). */
  get definitionId(): string | undefined {
    return path(this.cardKey).pop()
  }
  get kind() { return definitionKind(this.definition) }
  get systems(): string[] {
    return (arr(get(this.definition, 'systems')) ?? []).map(system => str(system) ?? '')
  }

  setSystemEnabled(system: string, enabled: boolean) {
    const systems = this.systems
    if (enabled && !systems.includes(system)) this.setSetting('systems', [...systems, system])
    if (!enabled && systems.length > 1) this.setSetting('systems', systems.filter(value => value !== system))
  }

  setEmulationFallback(system: string) {
    const systems = this.systems
    if (systems.includes(system)) this.setSetting('systems', [system, ...systems.filter(value => value !== system)])
  }

  get exists() {
    return this.session.instance(this.cardKey) !== undefined
  }
  private get prefix(): string {
    return this.session.definitionDir(this.cardKey) ?? ''
  }

  get unapplied(): boolean {
    return !jeq(this.definition, this.baseDefinition) || !jeq(this.meta, this.baseMeta) || this.removed.size > 0 || this.created.size > 0 ||
      [...this.texts].some(([k, v]) => this.baseTexts.get(k) !== v)
  }

  rebindings = new Map<string, string>()

  /** Incident wires; every choice starts empty. */
  get draftEnds() {
    if (this.session.kind(this.cardKey) !== 'draft' || this.kind === 'draft') return []
    const scope = path(this.cardKey).slice(0, -1), id = path(this.cardKey).pop()
    const ends: { id: string; label: string; side: string; index: number }[] = []
    this.session.connections(scope).forEach((c, index) => {
      for (const side of ['from', 'to']) if (str(get(c, side, 'card')) === id) {
        const endpoint = (side: string) => [str(get(c, side, 'card')), str(get(c, side, 'port'))].filter(Boolean).join('.')
        const label = `${endpoint('from')} → ${endpoint('to')}`
        ends.push({ id: `${index}:${side}:${serialize(c, false)}`, label, side, index })
      }
    })
    return ends
  }

  get implementation() { return definitionKind(this.definition) }

  implementAs(value: string) {
    const kind = value as keyof typeof KIND_ICON
    const native = s(this.session.executionServices.find(service => s(service.id) === 'local')?.nativeSystem)
    const symbol = str(get(this.definition, 'symbol')) ?? 'none'
    const system = native.replace(/-darwin$/, '-linux')
    this.definition = implementedCard(kind, symbol, CARD_SYSTEMS.includes(system) ? [system] : [])
    this.changed()
  }

  /** Source files of the definition (documents excluded), with local changes. */
  get files(): string[] {
    const prefix = this.prefix
    if (!prefix) return []
    const docs = new Set([prefix + '_card.json', prefix + 'README.md', prefix + '_comments.json'])
    const all = new Set([...this.session.sourcePaths.filter((p) => p.startsWith(prefix) && !docs.has(p)), ...this.created])
    for (const p of this.removed) all.delete(p)
    return [...all].sort()
  }

  /** Changes whenever what this copy follows changes (the settings, the files' hashes). */
  get followToken(): string {
    const prefix = this.prefix
    const files = this.session.sourcePaths.filter((p) => p.startsWith(prefix)).map((p) => `${p}=${this.session.sources.get(p)?.hash ?? '-'}`)
    const ser = (v: J | undefined) => (v === undefined ? '' : serialize(v, false))
    return [String(this.session.rev), ser(this.session.cardDefinition(this.cardKey)), ser(this.session.cardMeta(this.cardKey))].join('\u0001') + files.join(';')
  }

  /** Takes the project's current state as the new base. After an apply
   *  (`keepingSources`) the files stay open with the text just saved, which
   *  is now their base; otherwise they are read again. */
  reload(keepingSources = false) {
    const keep = keepingSources ? [...this.texts].filter(([p]) => !this.removed.has(p)) : []
    this.definition = clone(this.session.cardDefinition(this.cardKey))
    this.meta = clone(this.session.cardMeta(this.cardKey))
    this.baseDefinition = clone(this.definition)
    this.baseMeta = clone(this.meta)
    this.texts = new Map()
    this.baseTexts = new Map()
    this.baseHashes = new Map()
    this.loads = new Map()
    for (const [p, t] of keep) {
      this.texts.set(p, t)
      this.baseTexts.set(p, t)
      this.loads.set(p, { state: 'loaded' })
      const h = this.session.sources.get(p)?.hash
      if (h) this.baseHashes.set(p, h)
    }
    this.generation++
    this.removed = new Set()
    this.created = new Set()
    this.renames = new Map()
    this.renameDestinations = new Map()
    this.rebindings.clear()
    this.message = undefined
    this.revisionEdit.reload(this.session.rev)
    this.changed()
  }

  /** Untouched editors may reload; an open working copy is never locally merged. */
  async follow(whileApplying = false) {
    if ((!this.applying || whileApplying) && !this.unapplied) this.reload()
  }

  /** The Nix definition (default.nix), which Source edits. */
  openDefinition() {
    const prefix = this.session.definitionDir(this.cardKey)
    if (prefix === undefined) return
    this.category = 'source'
    this.openFile(prefix + 'default.nix')
  }

  /** The run and invocation the Log category shows; undefined follows this Card's latest. */
  logSelection?: { runId: string; invocation?: bigint }

  openLog(runId: string, invocation?: bigint) {
    this.logSelection = { runId, invocation }
    this.category = 'log'
    this.changed()
  }

  openSource(source: string, line: number) {
    const prefix = this.session.definitionDir(this.cardKey)
    if (!prefix || !Number.isSafeInteger(line) || line < 1 || source.startsWith('/') || source.split('/').some((p) => p === '..' || p === '.')) return
    this.category = 'source'
    this.openFile(prefix + source, line)
  }

  sourceLine?: number

  openFile(p: string, line?: number) {
    if (!this.openFiles.includes(p)) this.openFiles = [...this.openFiles, p]
    this.shownFile = p
    this.sourceLine = line
    this.changed()
  }

  closeFile(p: string) {
    const i = this.openFiles.indexOf(p)
    if (i < 0) return
    this.openFiles = this.openFiles.filter((f) => f !== p)
    if (this.shownFile === p) {
      this.shownFile = this.openFiles.length ? this.openFiles[Math.min(i, this.openFiles.length - 1)] : undefined
      this.sourceLine = undefined
    }
    this.changed()
  }

  /** Reads a source file once (later calls return the working copy).
   *  Throws when it cannot be read; nothing is recorded as its content then. */
  async text(p: string): Promise<string> {
    const have = this.texts.get(p)
    if (have !== undefined) return have
    this.loads.set(p, { state: 'loading' })
    this.changed()
    const source = this.renames.get(p) ?? p
    const hash = this.session.sources.get(source)?.hash
    try {
      const t = await this.session.sourceText(source)
      if (!this.texts.has(p)) {
        this.texts.set(p, t)
        this.baseTexts.set(p, t)
        if (hash) this.baseHashes.set(p, hash)
      }
      this.loads.set(p, { state: 'loaded' })
      this.changed()
      return this.texts.get(p) ?? t
    } catch (e) {
      this.loads.set(p, { state: 'failed', error: rpcErrorText(e) })
      this.changed()
      throw e
    }
  }

  /** The working copy of a file, only once it was read (or created here). */
  loadedText(p: string): string | undefined {
    return this.texts.get(p)
  }

  setText(p: string, t: string) {
    this.texts.set(p, t)
    this.changed()
  }

  /** The file was changed here and not applied yet. */
  isEdited(p: string): boolean {
    return this.texts.has(p) && (this.created.has(p) || this.texts.get(p) !== this.baseTexts.get(p))
  }

  /** `_outputs.fbs` of the definition. */
  get outputsPath(): string | undefined {
    return this.prefix ? this.prefix + '_outputs.fbs' : undefined
  }

  /** Output ports from the edited, unapplied `_outputs.fbs` (undefined: not
   *  edited, the resolved ports apply). */
  get editedOutputs(): OutputCatalogResult | undefined {
    const p = this.outputsPath
    if (!p) return undefined
    const nix = this.prefix + 'default.nix'
    if (this.kind === 'code' && (this.removed.has(p) || this.created.has(nix))) {
      const files = this.files
      if (!files.includes(p) && files.includes(nix)) return { ports: [{ name: 'out', typeName: 'tsugumi.builtin.Empty' }] }
    }
    if (this.removed.has(p)) return { ports: [] }
    const t = this.texts.get(p)
    if (!this.isEdited(p) || t === undefined) return undefined
    return parseOutputCatalog(t)
  }

  createFile(rel: string, text = '') {
    const prefix = this.prefix
    if (!prefix || !rel) return
    const p = prefix + rel
    this.removed.delete(p)
    this.created.add(p)
    const hash = this.session.sources.get(p)?.hash
    if (hash) this.baseHashes.set(p, hash)
    this.texts.set(p, text)
    this.loads.set(p, { state: 'loaded' })
    this.changed()
  }

  /** Stage a guarded move; renaming never decodes the source bytes. */
  async rename(p: string, rel: string): Promise<boolean> {
    const target = this.prefix + rel
    if (target === p) return true
    const origin = this.renames.get(p) ?? p
    const hash = this.baseHashes.get(p) ?? this.session.sources.get(origin)?.hash
    const text = this.texts.get(p), base = this.baseTexts.get(p), load = this.loads.get(p)
    const fresh = this.created.has(p) && !this.renames.has(p)
    this.created.delete(p); this.renames.delete(p); this.renameDestinations.delete(p)
    this.texts.delete(p); this.baseTexts.delete(p); this.loads.delete(p)
    if (!fresh) this.removed.add(origin)
    if (target === origin) this.removed.delete(origin)
    else { this.created.add(target); if (!fresh) this.renames.set(target, origin) }
    if (fresh) this.created.add(target)
    if (text !== undefined) this.texts.set(target, text)
    if (base !== undefined) this.baseTexts.set(target, base)
    if (load) this.loads.set(target, load)
    if (hash) { this.baseHashes.set(target, hash); this.baseHashes.set(origin, hash) }
    this.renameDestinations.set(target, this.session.sources.get(target)?.hash)
    this.changed()
    return true
  }

  removeFile(p: string) {
    this.renames.delete(p)
    this.renameDestinations.delete(p)
    const hash = this.session.sources.get(p)?.hash
    if (hash && !this.baseHashes.has(p)) this.baseHashes.set(p, hash)
    if (this.created.has(p)) this.created.delete(p)
    else this.removed.add(p)
    this.texts.delete(p)
    this.loads.delete(p)
    this.changed()
  }

  /** Mutates the working copy (definition, meta). */
  update(fn: (m: this) => void) {
    fn(this)
    this.changed()
  }

  /** Sets a setting of the working copy's `_card.json` (undefined removes it). */
  setSetting(name: string, v: J | undefined) {
    if (!isObj(this.definition)) return
    this.definition.set(name, v)
    this.changed()
  }

  get recoveryText(): string {
    const notes = splitCardNotes(this.meta)
    return `_card.json\n${this.definition === undefined ? '' : serialize(this.definition)}\nREADME.md\n${notes.readme ?? ''}\n_comments.json\n${notes.comments === undefined ? '' : serialize(notes.comments)}` +
      [...this.texts].map(([p, t]) => `\n${p}\n${t}`).join('') + [...this.removed].map((p) => `\n- ${p}`).join('')
  }

  /** Copies the working copy into the project as one undoable edit (saved at once). */
  async apply(overwrite = false): Promise<boolean> {
    const session = this.session
    if (this.applying) return false
    if (!session.isEditable) {
      this.message = L('実行中は Card を変更できません。実行が終わってから適用してください。')
      this.changed()
      return false
    }
    this.applying = true
    this.changed()
    const ends = this.draftEnds
    if (ends.some(e => !validName(this.rebindings.get(e.id) ?? ''))) {
      this.message = L('各 wire の実ポート名を指定してください（ポート欄）。')
      this.applying = false
      this.changed()
      return false
    }
    const inputNames = (arr(get(this.definition, 'inputs')) ?? []).map(input => str(get(input, 'name')) ?? '')
    const title = str(get(this.meta, 'title'))
    const secrets = arr(get(this.definition, 'secrets')) ?? []
    const definition = this.definition
    const executable = this.kind === 'code'
    const hasMaxRuns = executable || this.kind === 'merge' || this.kind === 'collect' || this.kind === 'checkpoint'
    const limits = get(definition, 'sandbox', 'limits')
    const uint = (value: J | undefined, min = 0n, max = 18446744073709551615n) => {
      const text = numText(value)
      return text !== undefined && /^\d+$/.test(text) && BigInt(text) >= min && BigInt(text) <= max
    }
    const cpu = Number(numText(get(limits, 'cpu')))
    const invalidNumber = hasMaxRuns && !uint(get(definition, 'maxRuns'), 1n)
      || executable && (!uint(get(definition, 'timeoutSeconds')) || !uint(get(definition, 'buildTimeoutSeconds'))
        || !(cpu >= 0 && cpu <= 256) || !uint(get(limits, 'memoryMiB'), 0n, 1048576n))
    const systems = this.systems
    const error = title !== undefined && !title.trim() ? L('Card 名を入力してください。')
      : inputNames.some(name => !validName(name)) || new Set(inputNames).size !== inputNames.length || this.kind === 'merge' && !inputNames.length ? L('有効な入力ポート名を指定してください。')
      : secrets.some(name => !validName(str(name) ?? '')) ? L('有効なシークレット名を指定してください。')
      : executable && (!systems.length || new Set(systems).size !== systems.length ||
        systems.some(system => !CARD_SYSTEMS.includes(system))) ? L('対応システムを重複なしで 1 つ以上選択してください。')
      : invalidNumber ? L('設定の数値を有効な範囲で入力してください。')
      : executable && !jeq(limits, get(this.baseDefinition, 'sandbox', 'limits')) &&
        (cpu > 0 || BigInt(numText(get(limits, 'memoryMiB'))!) > 0n) &&
        !this.limitWorkers.some(w => Math.ceil(cpu * 1000) <= w.cpuCapacityMillis &&
          (BigInt(numText(get(limits, 'memoryMiB'))!) << 20n) <= w.memoryCapacityBytes)
        ? L('この CPU とメモリの上限を適用できるワーカーがありません。')
      : undefined
    if (error) {
      this.message = error
      this.applying = false
      this.changed()
      return false
    }
    const bindings = new Map(this.rebindings)
    const def = clone(this.definition), m = clone(this.meta), k = this.cardKey, prefix = this.prefix
    const sentTexts = new Map(this.texts), sentCreated = new Set(this.created)
    const moves = new Map(this.renames), destinations = new Map(this.renameDestinations)
    const changedTexts = [...this.texts].filter(([p, v]) => this.baseTexts.get(p) !== v || this.created.has(p) && !moves.has(p))
    const gone = [...this.removed].filter(p => !moves.has(p) && ![...moves.values()].includes(p))
    const bases = new Map(this.baseHashes)
    const ok = await this.revisionEdit.apply(session, (x) => {
      const edits: H.ProjectEditT[] = []
      if (def !== undefined) edits.push(x.jsonEdit(prefix + '_card.json', this.revisionEdit.jsonBase(prefix + '_card.json', this.baseDefinition, overwrite), def))
      edits.push(...x.notesEdits(prefix, this.revisionEdit.jsonBase(prefix + '#notes', this.baseMeta, overwrite), m))
      for (const [to, from] of moves) {
        const hash = this.revisionEdit.hashBase(from, bases.get(to), overwrite)
        if (!hash) throw new Error('Missing source hash: ' + from)
        const destination = this.revisionEdit.hashBase(to, destinations.get(to), overwrite)
        edits.push(new H.ProjectEditT(H.ProjectEditValue.ProjectFileMove,
          new H.ProjectFileMoveT(from, hash, to, destination ?? null, !destination)))
      }
      for (const [p, text] of changedTexts) {
        const hash = this.revisionEdit.hashBase(moves.get(p) ?? p, bases.get(p), overwrite)
        edits.push(new H.ProjectEditT(H.ProjectEditValue.ProjectFilePut,
          new H.ProjectFilePutT(p, hash ?? null, !hash, Array.from(new TextEncoder().encode(text)))))
      }
      for (const p of gone) {
        const hash = this.revisionEdit.hashBase(p, bases.get(p), overwrite)
        if (!hash) throw new Error('Missing source hash: ' + p)
        edits.push(new H.ProjectEditT(H.ProjectEditValue.ProjectFileRemove, new H.ProjectFileRemoveT(p, hash)))
      }
      x.appendEdits(edits)
      const scope = path(k).slice(0, -1)
      if (ends.length) x.updateGraph(scope, g => {
        const conns = arr(g.get('connections')) ?? []
        for (const e of ends) {
          const ep = get(conns[e.index], e.side)
          if (isObj(ep)) ep.set('port', bindings.get(e.id)!.trim())
        }
      })
    })
    if (!ok) { this.applying = false; this.changed(); return false }
    const laterDef = clone(this.definition), laterMeta = clone(this.meta)
    const laterMoves = new Map(this.renames), laterDestinations = new Map(this.renameDestinations)
    const laterTexts = new Map(this.texts), laterRemoved = new Set(this.removed), laterCreated = new Set(this.created)
    const savedCurrent = this.revisionEdit.savedRev === session.rev
    // Reload the confirmed base, then put only edits made after Send back on it.
    this.reload(false)
    if (!jeq(laterDef, def)) { this.definition = laterDef; this.baseDefinition = def }
    if (!jeq(laterMeta, m)) { this.meta = laterMeta; this.baseMeta = m }
    for (const [p, t] of laterTexts) {
      const sent = sentTexts.get(p)
      if (savedCurrent || t !== sent) {
        this.texts.set(p, t)
        if (sent !== undefined) this.baseTexts.set(p, sent)
        this.loads.set(p, { state: 'loaded' })
        const hash = sent !== undefined && changedTexts.some(([path]) => path === p) ? await sha256Hex(new TextEncoder().encode(sent)) : bases.get(p)
        if (hash) this.baseHashes.set(p, hash)
      }
    }
    const savedOrigins = new Set(moves.values())
    this.removed = new Set([...laterRemoved].filter(p => !gone.includes(p) && !savedOrigins.has(p)))
    for (const [to, from] of laterMoves) {
      if (moves.get(to) === from) continue
      const savedFrom = [...moves].find(([, origin]) => origin === from)?.[0] ?? from
      this.renames.set(to, savedFrom); this.renameDestinations.set(to, laterDestinations.get(to)); this.removed.add(savedFrom)
      const hash = session.sources.get(savedFrom)?.hash ?? bases.get(to)
      if (hash) this.baseHashes.set(to, hash)
    }
    for (const [to, from] of moves) {
      if (![...laterMoves.values()].includes(from) && !laterCreated.has(to)) this.removed.add(to)
    }
    this.created = new Set([...laterCreated].filter(p => !sentCreated.has(p)))
    for (const p of sentTexts.keys()) if (!laterTexts.has(p) && !gone.includes(p)) this.removed.add(p)
    this.applying = false
    this.message = L('適用しました。')
    this.changed()
    return true
  }
}
