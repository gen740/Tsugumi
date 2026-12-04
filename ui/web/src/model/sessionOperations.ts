import { SessionEditing } from './sessionEditing'
import { prefixFolder } from './sessionDocument'
import { structuredValue } from "../../shared/structuredValue"
import { BUILTIN_CARDS, type DefinitionTemplate, templateBaseName } from './cardDefinition'
import { validName } from './names'
import { H } from '../wire/hostLayout'
import { hostCall } from '../wire/host'
import { arr, clone, get, isObj, J, JObj, obj, real, str } from '../../shared/json'
import { cardPath, RPCError, s } from '../wire/rpc'
import { type CardKey, cloneDef, key, path } from './documentValues'
import { L } from '../i18n'

// What changes the project's structure: Cards (new, copied, imported,
// placed, removed), wires, Cards in Card, comments, canvas notes and groups.
// Each is one hostd operation; identifiers come from the core.
export abstract class SessionOperations extends SessionEditing {
  abstract get isEditable(): boolean
  protected abstract forgetResult(k: CardKey): void

  /** Changes comments through the common definition setter. */
  private changeComments(k: CardKey, fn: (list: J[]) => J[]) {
    const d = this.cardDefinitionDraft(k)
    if (!d) return
    const n = cloneDef(d)
    const meta: JObj = isObj(n.meta) ? n.meta : obj()
    const list = fn((arr(meta.get('comments')) ?? []).map((c) => clone(c)))
    meta.set('comments', list.length ? list : undefined)
    n.meta = meta.size ? meta : undefined
    this.setCardDefinition(k, n)
  }

  /** Immediate comment actions have no open working copy. */
  private editComments(k: CardKey, fn: (list: J[]) => J[]) {
    this.edit((x) => x.changeComments(k, fn))
  }

  async addComment(k: CardKey, text: string, finding = false) {
    const t = text.trim()
    if (!t) return
    const id = await this.reserveReference('comment', k)
    await this.applyMutation(x => x.changeComments(k, list => [...list, obj([['id', id], ['text', t], ['author', 'user'], ['finding', finding]])]))
  }

  /** Marks a comment by hand. Opening one again takes back what was said about it. */
  setCommentResolved(k: CardKey, id: string, resolved: boolean) {
    this.editComments(k, (list) => list.map((c) => {
      if (str(get(c, 'id')) === id && isObj(c)) {
        c.set('resolved', resolved ? true : undefined)
        c.set('state_by', 'user')
        if (!resolved) {
          c.set('resolution', undefined)
          c.set('cards', undefined)
        }
      }
      return c
    }))
  }

  removeComment(k: CardKey, id: string) {
    this.editComments(k, (list) => list.filter((c) => str(get(c, 'id')) !== id))
  }

  /** Places a definition folder no Card uses as its Card (the same name). */
  placeDefinition(id: string, at: { x: number; y: number }): CardKey {
    this.selectOperation(H.ProjectSelectionAction.Place, [], [key([id])], [], undefined, at)
    return key([id])
  }

  private selectOperation(action: H.ProjectSelectionAction, scope: string[], cards: Iterable<CardKey>, notes: Iterable<string> = [], connections?: J[], at = { x: 0, y: 0 }) {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined) return
    void this.operate(H.ProjectOperationBody.ProjectSelection, new H.ProjectSelectionT(prefixFolder(prefix), action,
      [...cards].map(k => this.layoutKey(k)).sort(), [...notes].sort(),
      (connections ?? []).map(w => structuredValue(w)), at.x, at.y)).catch(e => this.cardEditFailed(e))
  }

  deleteSelection(cards: Set<CardKey>, notes: Set<string>, scope: string[]) {
    this.selectOperation(H.ProjectSelectionAction.Delete, scope, cards, notes)
  }

  /** A replaceable RPC boundary for clients that embed the session. */
  cardIdProvider?: (name: string, projectPath: string) => Promise<string>

  /** All new identifiers come from the core, including unsaved nested projects. */
  async newCardId(name: string, scope: string[] = []): Promise<string> {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined) throw new Error('unknown Card scope')
    let id: string
    if (this.cardIdProvider) id = await this.cardIdProvider(name, prefix)
    else {
      if (!this.client) throw new RPCError('disconnected', L('接続していません'))
      id = (await this.client.cardId(name, prefix)).id as string
    }
    if (!validName(id)) throw new Error('Invalid Card id from allocator')
    if (this.projectPrefix(scope) !== prefix) throw new Error('Card scope changed')
    return id
  }

  /** The host saves the definition and placement together. */
  async addCard(t: DefinitionTemplate, scope: string[], at: { x: number; y: number }, name?: string, automaticPlacement = false): Promise<CardKey> {
    const id = await this.newCardId(name ?? templateBaseName(t), scope)
    await this.operate(H.ProjectOperationBody.ProjectCreateCard, new H.ProjectCreateCardT(
      prefixFolder(this.projectPrefix(scope) ?? ''), id, BUILTIN_CARDS[t], at.x, at.y, automaticPlacement))
    this.forgetResult(key([...scope, id]))
    return key([...scope, id])
  }

  async copyTemplate(entry: H.TemplateEntryT, scope: string[], at: { x: number; y: number }) {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined) throw new Error('Unknown Card scope')
    return this.operate(H.ProjectOperationBody.ProjectTemplateCopy,
      new H.ProjectTemplateCopyT(prefixFolder(prefix), entry.store, entry.name, at.x, at.y))
  }

  async listTemplates(): Promise<H.TemplateEntryT[]> {
    const result = await hostCall<H.TemplateListT>(H.RequestPayload.TemplateListRequest,
      new H.TemplateListRequestT(this.projectId), H.ReplyPayload.TemplateList)
    return result.entries
  }

  async addTemplate(store: H.TemplateStore, addition: H.TemplateAddT) {
    if (store === H.TemplateStore.Project)
      await this.operate(H.ProjectOperationBody.TemplateAdd, addition)
    else
      await hostCall(H.RequestPayload.HostTemplateAddRequest,
        new H.HostTemplateAddRequestT(addition), H.ReplyPayload.Acknowledgement)
  }

  async placeExternalCopy(from: string, scope: string[], at: { x: number; y: number }): Promise<CardKey | undefined> {
    const base = from.split('/').filter(Boolean).pop() ?? 'sub'
    const id = await this.newCardId(base, scope)
    try {
      await this.operate(H.ProjectOperationBody.ProjectCopy, new H.ProjectCopyT(
        prefixFolder(this.projectPrefix(scope) ?? ''), [new H.ProjectCopyItemT(from, id, at.x, at.y)]))
      this.forgetResult(key([...scope, id]))
      return key([...scope, id])
    } catch (e) { this.cardEditFailed(e); return undefined }
  }

  async placeDefinitionCopy(prefix: string, id: string, scope: string[], at: { x: number; y: number }): Promise<CardKey | undefined> {
    const newId = await this.newCardId(id, scope)
    try {
      await this.operate(H.ProjectOperationBody.ProjectCopy, new H.ProjectCopyT(
        prefixFolder(this.projectPrefix(scope) ?? ''), [new H.ProjectCopyItemT(`${prefix}definitions/${id}/`, newId, at.x, at.y)]))
      this.forgetResult(key([...scope, newId]))
      return key([...scope, newId])
    } catch (e) { this.cardEditFailed(e); return undefined }
  }

  async importProject(folder: string, scope: string[], at: { x: number; y: number }): Promise<CardKey> {
    const id = await this.newCardId(folder.split('/').filter(Boolean).pop() ?? 'sub', scope)
    await this.operate(H.ProjectOperationBody.ProjectImport, new H.ProjectImportT(
      prefixFolder(this.projectPrefix(scope) ?? ''), folder, id, at.x, at.y))
    this.forgetResult(key([...scope, id]))
    return key([...scope, id])
  }

  /** A duplicate selection, its wires and positions are one host operation. */
  async duplicate(keys: Set<CardKey>, scope: string[]): Promise<Set<CardKey>> {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined || [...keys].some(k => key(path(k).slice(0, -1)) !== key(scope))) return new Set()
    const items: H.ProjectCopyItemT[] = []
    for (const k of [...keys].sort()) {
      const id = path(k).pop()!
      items.push(new H.ProjectCopyItemT(`${prefix}definitions/${id}/`, await this.newCardId(id, scope)))
    }
    if (!items.length) return new Set()
    try {
      await this.operate(H.ProjectOperationBody.ProjectCopy, new H.ProjectCopyT(prefixFolder(prefix), items, true))
      for (const item of items) this.forgetResult(key([...scope, String(item.id)]))
      return new Set(items.map(item => key([...scope, String(item.id)])))
    } catch (e) { this.cardEditFailed(e); return new Set() }
  }

  deleteCards(keys: Set<CardKey>, scope: string[]) {
    this.selectOperation(H.ProjectSelectionAction.Delete, scope, keys)
  }

  async connect(from: [CardKey, string], to: [CardKey, string], scope: string[]) {
    const fromId = path(from[0]).pop(), toId = path(to[0]).pop(), prefix = this.projectPrefix(scope)
    if (!fromId || !toId || prefix === undefined || !this.isEditable) return
    if (!validName(fromId) || !validName(toId) || [from[1], to[1]].some(port => port !== '' && !validName(port))) return
    await this.operate(H.ProjectOperationBody.ProjectConnect, new H.ProjectConnectT(prefixFolder(prefix), fromId, from[1], toId, to[1]))
  }

  removeConnection(index: number, scope: string[]) {
    const wire = this.connections(scope)[index]
    if (wire) this.removeConnections([wire], scope)
  }

  removeConnections(list: J[], scope: string[]) {
    if (list.length) this.selectOperation(H.ProjectSelectionAction.RemoveConnections, scope, [], [], list)
  }

  disconnect(k: CardKey, inputs: boolean, scope: string[]) {
    this.selectOperation(inputs ? H.ProjectSelectionAction.DisconnectInputs : H.ProjectSelectionAction.DisconnectOutputs, scope, [k])
  }

  async setParam(k: CardKey, name: string, literal: string, expectedRev: bigint) {
    const edit = new H.ProjectRewriteParamLiteralT(cardPath(path(k)), name, literal, expectedRev)
    return (await this.operate(H.ProjectOperationBody.ProjectRewriteParamLiteral, edit)).rev ?? this.rev
  }

  /** The host moves the complete selected definition/external closure. */
  async makeSubgraph(keys: Set<CardKey>, scope: string[], name = 'sub'): Promise<CardKey | undefined> {
    const prefix = this.projectPrefix(scope)
    if (!keys.size || prefix === undefined || [...keys].some(k => key(path(k).slice(0, -1)) !== key(scope))) return undefined
    const id = await this.newCardId(name, scope)
    try {
      await this.operate(H.ProjectOperationBody.ProjectMakeSubgraph, new H.ProjectMakeSubgraphT(
        prefixFolder(prefix), [...keys].map(k => path(k).pop()!).sort(), id))
      return key([...scope, id])
    } catch (e) { this.cardEditFailed(e); return undefined }
  }

  referenceIdProvider?: (kind: 'note' | 'group' | 'comment', scope: string, occupied: string[]) => Promise<string>
  private async reserveReference(kind: 'note' | 'group' | 'comment', scope = ''): Promise<string> {
    const project = this.projectId
    const occupied: string[] = []
    if (kind === 'comment') occupied.push(...this.comments(scope).map(c => c.id))
    else {
      const queue: string[][] = [[]]
      while (queue.length) {
        const at = queue.shift()!
        for (const item of arr(get(this.layoutOf(at), kind === 'note' ? 'notes' : 'groups')) ?? []) {
          const id = str(get(item, 'id'))
          if (id) occupied.push(id)
        }
        queue.push(...this.childScopes(at))
      }
    }
    if (this.referenceIdProvider) return this.referenceIdProvider(kind, scope, occupied)
    if (!project) throw new RPCError('disconnected', L('接続していません'))
    const result = await hostCall<H.IdentifierT>(H.RequestPayload.IdentifierReserveRequest,
      new H.IdentifierReserveRequestT(project, H.IdentifierKind[kind], scope, occupied), H.ReplyPayload.Identifier)
    if (this.projectId !== project || !this.connected) throw new RPCError('disconnected', L('接続していません'))
    return s(result.id)
  }

  async addNote(scope: string[], p: { x: number; y: number }, card?: string): Promise<string> {
    const id = await this.reserveReference('note')
    const note = obj([
      ['id', id], ['scope', ''], ['text', L('メモ')], ['color', 'yellow'],
      ['x', real(p.x)], ['y', real(p.y)], ['width', real(240)], ['height', real(120)],
    ])
    if (card) note.set('card', card)
    await this.operateLayoutEntity(scope, 'notes', id, undefined, note)
    return id
  }

  private async operateLayoutEntity(scope: string[], field: string, id: string, oldValue: J | undefined, newValue: J | undefined) {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined) return
    await this.operateFields([this.fieldEdit(prefix + 'layout.bin', [field, obj([['id', id]])], oldValue, newValue)])
  }

  updateNote(id: string, fn: (n: JObj) => void) {
    void this.operateFields(() => {
      const scope = this.scopeHolding('notes', id), before = this.note(id)
      if (!scope || !before) throw new Error('Unknown note: ' + id)
      const prefix = this.projectPrefix(scope), after = clone(before) as JObj; fn(after)
      return [this.fieldEdit(prefix + 'layout.bin', ['notes', obj([['id', id]])], before, after)]
    }).catch(e => this.cardEditFailed(e))
  }

  removeNote(id: string) {
    const scope = this.scopeHolding('notes', id), before = this.note(id)
    if (scope && before) void this.operateLayoutEntity(scope, 'notes', id, before, undefined).catch(e => this.cardEditFailed(e))
  }

  async addGroup(keys: Set<CardKey>, scope: string[], name = L('グループ')): Promise<string> {
    const id = await this.reserveReference('group')
    await this.operateLayoutEntity(scope, 'groups', id, undefined, obj([
      ['id', id], ['scope', ''], ['name', name], ['color', 'blue'], ['cards', [...keys].map(k => path(k).pop()!).sort()],
    ]))
    return id
  }

  /** Removes the group frame only; its Cards stay where they are. */
  ungroup(id: string) {
    const scope = this.scopeHolding('groups', id)
    if (!scope) return
    const before = this.groups(scope).find(g => str(get(g, 'id')) === id)
    if (before) void this.operateLayoutEntity(scope, 'groups', id, before, undefined).catch(e => this.cardEditFailed(e))
  }

  setBoundaryPosition(scope: string[], side: string, p: { x: number; y: number }) {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined) return
    void this.operateFields(() => [this.fieldEdit(prefix + 'layout.bin', ['boundary', side], get(this.layoutOf(scope), 'boundary', side),
      obj([['x', real(Math.round(p.x * 10) / 10)], ['y', real(Math.round(p.y * 10) / 10)]]))]).catch(e => this.cardEditFailed(e))
  }

  removeDefinition(id: string) {
    this.selectOperation(H.ProjectSelectionAction.DeleteDefinitions, [], [key([id])])
  }

  async updateNixPathLock(prefix: string, name?: string) {
    await this.operate(H.ProjectOperationBody.ProjectUpdateNixPathLock,
      new H.ProjectUpdateNixPathLockT(prefix ? prefix.slice(0, -1) : null, name ?? null), false)
  }
}
