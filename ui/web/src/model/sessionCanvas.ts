import { SessionRuns } from './sessionRuns'
import { prefixFolder } from './sessionDocument'
import { cardState, executionActivityText, livenessText, remoteExecutionLabel } from './cardRunState'
import { cardIcon, definitionKind } from './cardDefinition'
import { cardComments } from './cardComments'
import { JUNCTION_INPUTS, junctionPlace, type JunctionPlace } from './junctions'
import { H, sceneRequest } from '../wire/hostLayout'
import { arr, dbl, get, isObj, J, obj, real, str } from '../../shared/json'
import { D } from '../wire/rpc'
import { CardGeometry, CardNodeData, currentStage, orderedPorts, PortData, Pt, snapToGrid, stageOfPhase, Stage, STAGE_INFO } from './canvasKit'
import type { LayoutBar, LayoutScene } from '../../shared/layoutScene'
import { type CardKey, key, path, portTypeName } from './documentValues'
import { noteRect } from './noteGeometry'
import { prefs } from './prefs'
import { runMark } from './runMark'
import { cardPermissions } from './permissions'
import { L } from '../i18n'

interface CardWires {
  inputs: Set<string>
  outputs: Set<string>
  sources: (CardKey | undefined)[]
}

// What the canvas draws of a ProjectSession: each Card's node (ports, state,
// summary), where it is placed, the shown order of its ports and the
// junctions where wires split; and the layout operations made from that
// scene (arrange, move). Presentation is worked out here, in the UI.
export abstract class SessionCanvas extends SessionRuns {
  /** True once the arranged layout is applied. */
  async arrange(scope: string[]): Promise<boolean> {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined) return false
    try {
      await this.operate(H.ProjectOperationBody.ProjectLayout, new H.ProjectLayoutT(prefixFolder(prefix), H.ProjectLayoutAction.Arrange, sceneRequest(this.layoutScene(scope))))
      return true
    } catch (error) {
      this.cardEditFailed(error)
      return false
    }
  }

  /** What the canvas draws in a scope, for tsugumi-hostd to lay out. Sizes and port
   *  positions are those of `CardGeometry`, and Cards are where they are drawn. */
  layoutScene(scope: string[]): LayoutScene {
    const ids = this.cards(scope).map((c) => str(get(c, 'id'))).filter((x): x is string => !!x)
    const cards = ids.map((id) => {
      const k = key([...scope, id]), g = this.geometry(k)
      const ports = (names: string[], output: boolean) => names.map((name) => ({ name, ...g.port(name, output) }))
      return { id, ...this.placedPosition(k), ...g.size, reorderable: ['code', 'subgraph', 'merge'].includes(this.kind(k)),
        // Unnamed visual anchors locate Draft wires without declaring Card ports.
        inputs: ports(this.kind(k) === 'draft' ? [''] : g.inputs, false), outputs: ports(this.kind(k) === 'draft' ? [''] : g.outputs, true) }
    })
    const wires = this.connections(scope).flatMap((c) => {
      const from = str(get(c, 'from', 'card')), to = str(get(c, 'to', 'card'))
      const fromPort = str(get(c, 'from', 'port')) ?? '', toPort = str(get(c, 'to', 'port')) ?? ''
      return from && to ? [{ from, fromPort, to, toPort }] : []
    })
    const notes = this.notes(scope).flatMap((n) => {
      const id = str(get(n, 'id'))
      return id ? [{ id, ...noteRect(n) }] : []
    })
    const bar = (side: string): LayoutBar | undefined => {
      if (!scope.length) return undefined
      const list = get(this.boundary(key(scope)), side)
      return {
        ends: isObj(list) ? list.entries().flatMap(([name, v]) => {
          const card = str(get(v, 'card')), port = str(get(v, 'port'))
          return card && port ? [{ name, card, port }] : []
        }) : [],
        at: this.boundaryPosition(scope, side),
      }
    }
    return { grid: prefs.gridSize, snap: prefs.showGrid, cards, wires, notes, inputs: bar('inputs'), outputs: bar('outputs') }
  }

  /** Ports for drawing: resolved ports when available, else declared inputs. */
  ports(k: CardKey): { inputs: string[]; outputs: string[] } {
    const d = this.portData(k)
    return { inputs: d.inputs.map((p) => p.name), outputs: d.outputs.map((p) => p.name) }
  }

  portData(k: CardKey, definition?: J): { inputs: PortData[]; outputs: PortData[] } {
    const def = definition ?? this.cardDefinition(k)
    const r = this.resolution.get(k)
    if (definitionKind(def) === 'collect') return {
      inputs: [{ name: 'in', typeName: portTypeName(r?.inputs.find((p) => p.name === 'in')) }],
      outputs: [{ name: 'out', typeName: portTypeName(r?.outputs.find((p) => p.name === 'out')) }],
    }
    const kind = definitionKind(def)
    const draft = kind === 'draft'
    if (draft || kind === 'invalid') return { inputs: [], outputs: [] }
    if (definition === undefined && r && !draft) {
      return {
        inputs: r.inputs.map((p) => ({ name: p.name, typeName: portTypeName(p) })),
        outputs: r.outputs.map((p) => ({ name: p.name, typeName: portTypeName(p) })),
      }
    }
    // Not resolved yet (unsaved) or a working copy: declared ports.
    const ins = (arr(get(def, 'inputs')) ?? []).flatMap((i) => {
      const n = str(get(i, 'name'))
      return n ? [{ name: n, typeName: portTypeName(r?.inputs.find((p) => p.name === n)) }] : []
    })
    const outs: PortData[] = (r?.outputs ?? []).map((p) => ({ name: p.name, typeName: portTypeName(p) }))
    return { inputs: ins, outputs: outs }
  }

  cardDescription(k: CardKey): string | undefined {
    return str(get(this.cardMeta(k), 'description')) || undefined
  }

  /** What a Card says about itself on hover: a Draft's summary and content. */
  cardDetails(k: CardKey) {
    const desc = this.cardDescription(k)
    const content = this.kind(k) === 'draft' ? str(get(this.cardMeta(k), 'content')) : undefined
    const lines = [content, ...this.openComments(k).map((c) => L('{0}: {1}', c.author === 'agent' ? L('コメント（Agent）') : L('コメント'), c.text))].filter((x): x is string => !!x)
    const id = this.layoutKey(k)
    const names = this.groups(path(k).slice(0, -1))
      .filter(g => arr(get(g, 'cards'))?.some(c => str(c) === id))
      .map(g => str(get(g, 'name')) ?? L('グループ'))
    if (names.length) lines.unshift(L('所属グループ　{0}', names.join(' / ')))
    return { description: desc, lines }
  }

  /** Whether a Card does not run because it needs a Draft's output. */
  private waitsOnDraft(k: CardKey, waiting?: ReadonlySet<string>): boolean {
    const parts = path(k)
    return (waiting ?? this.draftWaiting(parts.slice(0, -1))).has(parts.at(-1) ?? k)
  }

  /** Card ids of a scope that do not run because of a Draft. */
  draftWaiting(scope: string[]): Set<string> {
    const ids = this.cards(scope).map((c) => str(get(c, 'id'))).filter((x): x is string => !!x)
    const waits = new Set(ids.filter((id) => this.kind(key([...scope, id])) === 'draft'))
    if (!waits.size) return waits
    const conns = this.connections(scope)
    let changed = true
    while (changed) {
      changed = false
      for (const id of ids) {
        if (waits.has(id)) continue
        const sources = conns.filter((c) => str(get(c, 'to', 'card')) === id)
          .map((c) => str(get(c, 'from', 'card')) ?? '')
        const blocked = this.kind(key([...scope, id])) === 'merge'
          ? sources.length > 0 && sources.every((f) => waits.has(f))
          : sources.some((f) => waits.has(f))
        if (blocked) {
          waits.add(id)
          changed = true
        }
      }
    }
    return waits
  }

  private recordsValues(k: CardKey, def = this.cardDefinition(k)): boolean {
    if (['draft', 'invalid', 'subgraph'].includes(definitionKind(def))) return false
    const setting = str(get(def, 'recordIO'))
    if (setting && setting !== 'project') return setting === 'on'
    const prefix = this.projectPrefix(path(k).slice(0, -1))
    return prefix !== undefined && get(prefix ? this.external(prefix)?.project : this.project, 'recordIO') === true
  }

  /** A subgraph port carries the value of its inner endpoint. */
  private valueEndpoint(k: CardKey, port: string, output: boolean): [CardKey, string] | undefined {
    if (this.kind(k) !== 'subgraph') return [k, port]
    const inner = this.boundaryEndpoint(k, port, output)
    return inner && this.valueEndpoint(inner[0], inner[1], output)
  }

  recordedPort(k: CardKey, port: string, output: boolean): boolean {
    const endpoint = this.valueEndpoint(k, port, output)
    if (!endpoint) return false
    const [card, name] = endpoint
    const batch = this.executionBatch(card)
    if (batch?.executionList && batch.complete && !batch.failed && batch.invocationCount === 0) return false
    const state = this.cardStates.get(card)
    return state?.[output ? 'recordedOutputs' : 'recordedInputs']?.has(name) === true
  }

  private boundaryProducer(scope: string[], name: string): CardKey | undefined {
    const source = this.boundaryInputSource(scope, name)
    if (source) return this.valueEndpoint(source[0], source[1], true)?.[0]
    const outer = scope.slice(0, -1)
    if (!outer.length) return
    const inputs = get(this.boundary(key(outer)), 'inputs')
    if (!isObj(inputs)) return
    const exported = inputs.entries().find(([, ep]) => str(get(ep, 'card')) === scope.at(-1) && str(get(ep, 'port')) === name)
    return exported && this.boundaryProducer(outer, exported[0])
  }

  /** Index the wires drawn in this scope once per scene, including the boundary bars. */
  canvasWiring(scope: string[]): Map<CardKey, CardWires> {
    const map = new Map<CardKey, CardWires>()
    const wires = (k: CardKey): CardWires => {
      let entry = map.get(k)
      if (!entry) {
        entry = { inputs: new Set(), outputs: new Set(), sources: [] }
        map.set(k, entry)
      }
      return entry
    }
    for (const c of this.connections(scope)) {
      const from = str(get(c, 'from', 'card')), to = str(get(c, 'to', 'card'))
      if (!from || !to) continue
      const output = str(get(c, 'from', 'port')) ?? '', input = str(get(c, 'to', 'port')) ?? ''
      const source = key([...scope, from]), target = wires(key([...scope, to]))
      wires(source).outputs.add(output)
      target.inputs.add(input)
      target.sources.push(this.valueEndpoint(source, output, true)?.[0])
    }
    if (scope.length) {
      const boundary = this.boundary(key(scope))
      for (const side of ['inputs', 'outputs'] as const) {
        const ports = get(boundary, side)
        if (!isObj(ports)) continue
        for (const [name, ep] of ports.entries()) {
          const id = str(get(ep, 'card')), port = str(get(ep, 'port'))
          if (!id || !port) continue
          const entry = wires(key([...scope, id]))
          entry[side].add(port)
          if (side === 'inputs') entry.sources.push(this.boundaryProducer(scope, name))
        }
      }
    }
    return map
  }

  nodeData(k: CardKey, opts: {
    definition?: J; meta?: J; outputs?: PortData[]
    wiring?: Map<CardKey, CardWires>; waiting?: ReadonlySet<string>
  } = {}): CardNodeData {
    const kind = opts.definition === undefined ? this.kind(k) : definitionKind(opts.definition)
    const state = this.cardStates.get(k)
    const batch = this.executionBatch(k)
    const executionList = batch?.executionList === true
    const empty = executionList && batch.complete && !batch.failed && batch.invocationCount === 0
    const diags = this.resolution.get(k)?.diagnostics ?? []
    const ports = this.portData(k, opts.definition)
    const def = opts.definition ?? this.cardDefinition(k)
    const m = opts.meta ?? this.cardMeta(k)
    let summary = str(get(m, 'description'))
    // What a Draft shows on its Card is what it says it will do; a Card whose
    // definition cannot be read, what the core says about it.
    if (kind === 'draft') summary = str(get(m, 'content')) || summary
    if (kind === 'invalid') summary = diags.find((x) => x.error)?.message ?? L('Card の定義を読めません')
    const title = str(get(m, 'title'))
    const wires = (opts.wiring ?? this.canvasWiring(path(k).slice(0, -1))).get(k)
    const allSourcesRecord = () => (wires?.sources ?? []).every(source => source !== undefined && this.recordsValues(source))
    const recordingSurface = !this.recordsValues(k, def) ? 'normal'
      : !allSourcesRecord() ? 'unrecordedUpstream'
      : get(def, 'reuseWorker') === true ? 'residentWorker' : 'recordedUpstream'
    const visualPorts = (list: PortData[], output: boolean) => this.visualPorts(k, list, output).map(port => ({
      ...port, connected: wires?.[output ? 'outputs' : 'inputs'].has(port.name) === true,
      recorded: this.recordedPort(k, port.name, output),
    }))
    const editing = kind === 'draft' && this.inlineDraft?.card === k
    const stage = empty ? undefined : this.stageProgress(k)
    const pending = state?.executionState === D.RemoteExecutionState.queued || state?.executionState === D.RemoteExecutionState.disconnected ||
      state?.executionState === D.RemoteExecutionState.cancelling ? remoteExecutionLabel(state.executionState) : undefined
    const phase = state && (state.state === D.CardState.running || state.state === D.CardState.preparing) ? stageOfPhase(state.phase) : undefined
    const detail = state?.transfer ?? executionActivityText(state)?.short ?? pending
    const shown = currentStage(stage)?.stage
    const activity = detail ?? (phase === Stage.prepare ? L('実行環境を準備中')
      : phase === Stage.evaluate ? L('Nix を評価中') : phase === Stage.build || shown === Stage.build ? L('ビルド中')
      : phase !== undefined ? STAGE_INFO[phase].active : undefined)
    return {
      title: title?.trim() ? title : this.displayName(k), kind, runMark: state || batch ? runMark(this.runStatus) : undefined, symbol: cardIcon(kind, str(get(def, 'symbol'))), summary: summary || undefined,
      inputs: visualPorts(ports.inputs, false), outputs: visualPorts(opts.outputs ?? ports.outputs, true),
      result: !state && kind !== 'draft' && this.waitsOnDraft(k, opts.waiting) ? L('Draft のため実行しない') : undefined,
      reusedOutput: !!state?.reusedRun,
      activity,
      state: kind === 'subgraph' ? this.compositeState(k) : this.canvasCardState(k), stage, executionList,
      invocation: empty ? 0n : state?.invocation ?? 0n, runContinues: this.runActive,
      failure: state && (state.state === D.CardState.failed || state.state === D.CardState.blocked) ? state.failure ?? cardState(state.state).label : undefined,
      notStarted: state?.state === D.CardState.failed ? state.notStarted : undefined,
      // The core's clock, on this machine's.
      endedAt: state?.endedAt !== undefined ? state.endedAt + (this.coreClockOffset ?? 0) : undefined,
      seconds: state?.endedAt !== undefined && state.startedAt !== undefined ? Math.max(0, state.endedAt - state.startedAt) / 1000 : undefined,
      errors: diags.filter((x) => x.error).map((x) => x.message), warnings: diags.filter((x) => !x.error).map((x) => x.message),
      permissions: cardPermissions(def),
      recordingSurface,
      draftEditing: editing, openComments: cardComments(m).filter((c) => !c.resolved).length,
      liveness: state ? livenessText(state, () => this.coreNow()) : undefined,
      activityDetail: state?.reusedRun ? L('Run {0} の出力を再利用', state.reusedRun) : executionActivityText(state)?.text,
      worker: state?.executionService ? (state.executionService === 'local' ? L('プロジェクトの実行環境') : state.executionService) : undefined,
      portGrid: prefs.showGrid ? prefs.gridSize : undefined,
    }
  }

  /** Where a Card is drawn: with the grid on, one saved off the grid (placed
   *  before the grid was on, or under another spacing) is shown on the nearest
   *  line, so its ports are on the grid too. Nothing is saved until it is moved. */
  placedPosition(k: CardKey): Pt {
    const p = this.position(k)
    return prefs.showGrid ? { x: snapToGrid(p.x, prefs.gridSize), y: snapToGrid(p.y, prefs.gridSize) } : p
  }

  // Shown ports and their order (the layout's inputOrder / outputOrder) are
  // presentation: each UI works them out itself rather than asking hostd.
  private visualPorts(k: CardKey, ports: PortData[], output: boolean): PortData[] {
    if (!['code', 'draft', 'subgraph', 'merge'].includes(this.kind(k))) return ports
    const saved = arr(get(this.layoutOf(path(k).slice(0, -1)), 'cards', this.layoutKey(k), output ? 'outputOrder' : 'inputOrder')) ?? []
    return orderedPorts(ports, saved.flatMap(v => typeof v === 'string' ? [v] : []))
  }

  async moveSelection(scope: string[], cards: Set<CardKey>, notes: Set<string>, dx: number, dy: number, snap = 0): Promise<void> {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined) return
    const local = (keys: Set<CardKey>) => [...keys].map(k => this.layoutKey(k)).sort()
    try {
      await this.operate(H.ProjectOperationBody.ProjectMove, new H.ProjectMoveT(prefixFolder(prefix), local(cards), [...notes].sort(), dx, dy, snap, sceneRequest(this.layoutScene(scope))))
    } catch (e) { this.cardEditFailed(e) }
  }

  /** Whether the canvas shows this Card's ports in an order of its own. */
  hasPortOrder(k: CardKey): boolean {
    const entry = get(this.layoutOf(path(k).slice(0, -1)), 'cards', this.layoutKey(k))
    return !!(arr(get(entry, 'inputOrder'))?.length || arr(get(entry, 'outputOrder'))?.length)
  }

  /** Back to the declared order of the ports, in one undo step. */
  async resetPortOrder(keys: Iterable<CardKey>) {
    const targets = [...keys].filter(k => this.hasPortOrder(k))
    if (!targets.length) return
    const edits: H.ProjectEditT[] = []
    for (const k of targets) {
      const scope = path(k).slice(0, -1), prefix = this.projectPrefix(scope)
      if (prefix === undefined) continue
      const entry = get(this.layoutOf(scope), 'cards', this.layoutKey(k))
      for (const field of ['inputOrder', 'outputOrder']) {
        const value = get(entry, field)
        if (value !== undefined) edits.push(this.fieldEdit(`${prefix}layout.bin`, ['cards', this.layoutKey(k), field], value, undefined))
      }
    }
    try { await this.operateFields(edits) } catch (error) { this.cardEditFailed(error) }
  }

  /** The inputs an output of a Card is connected to, each once. */
  fanout(k: CardKey, port: string): number {
    const scope = path(k).slice(0, -1), id = path(k).at(-1)
    const seen = new Set<string>()
    for (const c of this.connections(scope))
      if (str(get(c, 'from', 'card')) === id && str(get(c, 'from', 'port')) === port)
        seen.add(`${str(get(c, 'to', 'card')) ?? ''}\0${str(get(c, 'to', 'port')) ?? ''}`)
    return seen.size
  }

  private savedJunction(k: CardKey, port: string): J | undefined {
    return (arr(get(this.layoutOf(path(k).slice(0, -1)), 'cards', this.layoutKey(k), 'junctions')) ?? [])
      .find(j => str(get(j, 'port')) === port)
  }

  /** Where an output's wires split (world units), when it has a junction and enough inputs for one. */
  junction(k: CardKey, port: string): { x: number; y: number } | undefined {
    if (this.fanout(k, port) < JUNCTION_INPUTS) return undefined
    const j = this.savedJunction(k, port)
    const x = dbl(get(j, 'x')), y = dbl(get(j, 'y'))
    return x !== undefined && y !== undefined ? { x, y } : undefined
  }

  /** The junctions drawn in a scope: of the outputs with enough inputs. */
  junctions(scope: string[]): JunctionPlace[] {
    const inputs = new Map<string, { from: string; port: string; to: Set<string> }>()
    for (const c of this.connections(scope)) {
      const from = str(get(c, 'from', 'card')), port = str(get(c, 'from', 'port'))
      if (from === undefined || port === undefined) continue
      const id = `${from}\0${port}`
      const entry = inputs.get(id) ?? { from, port, to: new Set<string>() }
      entry.to.add(`${str(get(c, 'to', 'card')) ?? ''}\0${str(get(c, 'to', 'port')) ?? ''}`)
      inputs.set(id, entry)
    }
    const out: JunctionPlace[] = []
    for (const { from, port, to } of inputs.values()) {
      if (to.size < JUNCTION_INPUTS) continue
      const card = key([...scope, from]), j = this.savedJunction(card, port)
      const x = dbl(get(j, 'x')), y = dbl(get(j, 'y'))
      if (x !== undefined && y !== undefined) out.push({ card, port, at: { x, y } })
    }
    return out
  }

  /** The outputs of a Card whose wires can branch at a junction. */
  junctionOutputs(k: CardKey): string[] {
    return this.geometry(k).outputs.filter(p => this.fanout(k, p) >= JUNCTION_INPUTS)
  }

  /** Puts an output's junction where Arrange would (hostd's layout::junctions, `junctionPlace`). */
  addJunction(k: CardKey, port: string) {
    const scope = path(k).slice(0, -1), id = path(k).at(-1)
    const world = (c: CardKey, name: string, output: boolean) => {
      const o = this.placedPosition(c), p = this.geometry(c).port(name, output)
      return { x: o.x + p.x, y: o.y + p.y }
    }
    const source = world(k, port, true)
    const inputs = this.connections(scope).flatMap(c => {
      const to = str(get(c, 'to', 'card')), tp = str(get(c, 'to', 'port'))
      if (str(get(c, 'from', 'card')) !== id || str(get(c, 'from', 'port')) !== port || to === undefined || tp === undefined) return []
      const tk = key([...scope, to])
      return this.instance(tk) ? [world(tk, tp, false)] : []
    })
    if (!inputs.length) return
    const cards = this.cards(scope).flatMap(c => {
      const cid = str(get(c, 'id'))
      if (cid === undefined) return []
      const ck = key([...scope, cid])
      return [{ ...this.placedPosition(ck), ...this.geometry(ck).size }]
    })
    this.setJunction(k, port, junctionPlace(source, inputs, cards,
      prefs.gridSize > 0 ? prefs.gridSize : 20, prefs.showGrid))
  }

  /** Moves an output's junction, or removes it (undefined), in one undo step. */
  setJunction(k: CardKey, port: string, p: { x: number; y: number } | undefined) {
    const scope = path(k).slice(0, -1), prefix = this.projectPrefix(scope)
    if (prefix === undefined) return
    void this.operateFields(() => {
      const old = this.savedJunction(k, port)
      const value = p && obj([['port', port], ['x', real(Math.round(p.x * 10) / 10)], ['y', real(Math.round(p.y * 10) / 10)]])
      if (old === undefined && value === undefined) return []
      return [this.fieldEdit(`${prefix}layout.bin`, ['cards', this.layoutKey(k), 'junctions', obj([['port', port]])], old, value)]
    }).catch(e => this.cardEditFailed(e))
  }

  geometry(k: CardKey): CardGeometry {
    return new CardGeometry(this.nodeData(k))
  }
}
