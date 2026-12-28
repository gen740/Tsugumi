import { SessionDocument } from './sessionDocument'
import type { ProjectSession } from './session'
import { structuredValue } from "../../shared/structuredValue"
import type { InlineDraft, SyncState, UndoEntry } from './sessionState'
import { projectOperation, operationInverse } from './projectOperation'
import { H } from '../wire/hostLayout'
import { RevisionEdit } from './revisionEdit'
import { arr, clone, get, isObj, J, jeq, JObj, obj, serialize, str } from '../../shared/json'
import { D, R, RPCError, RPCFailure, uuid, rpcErrorText } from '../wire/rpc'
import { type CardKey, cloneDef, type DefinitionDraft } from './documentValues'
import { parseReadme, printReadme, splitCardNotes } from './documents'
import { L } from '../i18n'

// Editing a ProjectSession: every edit is one hostd project operation, saved
// at once and answered with the delta it made; the inverse of each is kept
// for undo/redo. Also the Draft written on the canvas and reloading changes
// made outside.
export abstract class SessionEditing extends SessionDocument {
  /** The Draft being written on the canvas (geometry opens its Card up). */
  inlineDraft?: InlineDraft
  private draftFinishTask?: Promise<void>
  get hasUnsavedEdits() {
    const e = this.inlineDraft
    return this.dirty || !!this.draftFinishTask || !!e && e.content !== e.initialContent
  }
  undoStack: UndoEntry[] = []
  redoStack: UndoEntry[] = []
  saveError?: string
  operateProject = projectOperation
  protected readonly pendingOperations: Promise<R.SaveResultT>[] = []

  get dirty(): boolean { return this.pendingOperations.length > 0 }
  get syncState(): SyncState {
    if (!this.connected) return { kind: 'offline' }
    if (this.saveError) return { kind: 'failed', message: this.saveError }
    return this.dirty ? { kind: 'saving' } : { kind: 'saved' }
  }

  /** Applies an edit and saves it at once. One call is one step of undo
   *  (none when the edit changed nothing). */
  edit(change: (s: this) => void): void {
    void this.applyMutation(change).catch(e => this.cardEditFailed(e))
  }

  private commandEdits?: H.ProjectEditT[]

  jsonEdit(file: string, before: J | undefined, after: J | undefined): H.ProjectEditT {
    return new H.ProjectEditT(H.ProjectEditValue.ProjectJSONEdit, new H.ProjectJSONEditT(file,
      new H.ProjectValueT(before !== undefined, before === undefined ? null : serialize(before)),
      new H.ProjectValueT(after !== undefined, after === undefined ? null : serialize(after))))
  }

  /** Edits of a Card's notes: its README.md (as a JSON string) and _comments.json. */
  notesEdits(dir: string, before: J | undefined, after: J | undefined): H.ProjectEditT[] {
    const was = splitCardNotes(before), now = splitCardNotes(after)
    const edits: H.ProjectEditT[] = []
    if (was.readme !== now.readme) edits.push(this.jsonEdit(dir + 'README.md', was.readme, now.readme))
    if (!jeq(was.comments, now.comments)) edits.push(this.jsonEdit(dir + '_comments.json', was.comments, now.comments))
    return edits
  }

  private editNotes(dir: string, before: J | undefined, after: J | undefined) {
    const edits = this.notesEdits(dir, before, after)
    if (!edits.length) return
    if (this.commandEdits) this.commandEdits.push(...edits)
    else void this.operateFields(edits).catch(e => this.cardEditFailed(e))
  }

  private editJSON(file: string, before: J | undefined, after: J | undefined) {
    if (jeq(before, after)) return
    const edit = this.jsonEdit(file, before, after)
    if (this.commandEdits) this.commandEdits.push(edit)
    else void this.operateFields([edit]).catch(e => this.cardEditFailed(e))
  }

  appendEdits(edits: H.ProjectEditT[]) {
    if (!this.commandEdits) throw new Error('Missing operation builder')
    this.commandEdits.push(...edits)
  }

  async applyMutation(change: (s: this) => void): Promise<bigint> {
    const result = await this.operate(H.ProjectOperationBody.ProjectEdits, () => {
      this.commandEdits = []
      try { change(this); return new H.ProjectEditsT(this.commandEdits) }
      finally { this.commandEdits = undefined }
    })
    return result.rev ?? this.rev
  }

  hostDeclarations(field: 'hostPaths' | 'devices', scope: string) {
    return arr(get(scope ? this.external(scope)?.project : this.project, field)) ?? []
  }

  updateHostDeclaration(field: 'hostPaths' | 'devices', scope: string, name: string, value?: JObj) {
    return this.applyMutation(model => {
      const rows = model.hostDeclarations(field, scope)
      const matches = (row: J) => str(get(row, 'name')) === name
      const next = !value ? rows.filter(row => !matches(row)) :
        rows.some(matches) ? rows.map(row => matches(row) ? value : row) : [...rows, value]
      model.setProjectField(field, next.length ? next : undefined, scope)
    })
  }

  setProjectField(name: string, value: J | undefined, scope = '') {
    const before = clone(scope ? this.external(scope)?.project : this.project), after = clone(before)
    if (!isObj(after)) throw new Error('Invalid project')
    after.set(name, value)
    this.editJSON(scope + 'tsugumi.json', before, after)
  }

  async replaceDocuments(expectedRev: bigint, documents: [string, J | undefined][]) {
    const result = await this.operate(H.ProjectOperationBody.ProjectReplaceDocuments,
      new H.ProjectReplaceDocumentsT(expectedRev, documents.map(([file, value]) => new H.ProjectDocumentT(file, value !== undefined, value === undefined ? null : serialize(value)))))
    return result.rev ?? this.rev
  }

  async undo() { await this.revert(true) }
  async redo() { await this.revert(false) }

  private async revert(undo: boolean) {
    try {
      await this.operate(H.ProjectOperationBody.ProjectEdits, () =>
        (undo ? this.undoStack : this.redoStack).at(-1)?.operation ?? new H.ProjectEditsT(), false, result => {
          const inverse = operationInverse(result)
          ;(undo ? this.undoStack : this.redoStack).pop()
          if (inverse.edits.length) (undo ? this.redoStack : this.undoStack).push({ operation: inverse })
        })
    } catch (error) { this.saveError = rpcErrorText(error); this.changed() }
  }

  discardDraft() { this.inlineDraft = undefined; this.changed() }

  async settleBeforeLeaving(giveUp: (reason: string) => Promise<boolean>): Promise<boolean> {
    await this.finishDraftEdit()
    await this.save()
    if (!this.hasUnsavedEdits) return true
    if (!await giveUp(this.saveError ?? this.connectionMessage ?? L('変更を保存できませんでした。'))) return false
    this.discardDraft()
    return true
  }

  /** Submit one action, then complete only after its reply is in the confirmed state. */
  async operate(bodyType: H.ProjectOperationBody, body: H.ProjectOperateRequestT['body'] | (() => H.ProjectOperateRequestT['body']), record = true, applied?: (result: R.SaveResultT) => void): Promise<R.SaveResultT> {
    const previous = this.pendingOperations.at(-1)
    const task = (async () => {
      await previous?.catch(() => undefined)
      const client = this.client
      if (!this.connected || !client || !this.projectId) throw new RPCError('disconnected', L('接続していません'))
      const payload = typeof body === 'function' ? body() : body
      if (bodyType === H.ProjectOperationBody.ProjectEdits && !(payload as H.ProjectEditsT).edits.length)
        return Object.assign(new R.SaveResultT(), { rev: this.rev })
      const request = new H.ProjectOperateRequestT(this.projectId, uuid(), bodyType, payload)
      const result = await this.operateProject(request)
      if (!this.connected || this.client !== client) throw new RPCError('disconnected', L('接続していません'))
      if (result.delta) this.applyDelta(result.delta)
      await this.documentRevisions.applied(result.rev ?? this.rev)
      const inverse = record ? operationInverse(result) : new H.ProjectEditsT()
      if (record && inverse.edits.length) {
        this.undoStack.push({ operation: inverse })
        if (this.undoStack.length > 500) this.undoStack.shift()
        this.redoStack = []
      }
      applied?.(result)
      this.saveError = undefined
      return result
    })()
    this.pendingOperations.push(task)
    if (!previous) this.changed()
    try { return await task }
    finally {
      this.pendingOperations.shift()
      this.changed()
    }
  }

  /** Field values are captured at the gesture, never diffed against an editor save base. */
  fieldEdit(file: string, selector: (string | JObj)[], oldValue: J | undefined, newValue: J | undefined): H.ProjectEditT {
    return new H.ProjectEditT(H.ProjectEditValue.ProjectFieldEdit,
      new H.ProjectFieldEditT(file, selector.map(step => typeof step === 'string'
        ? new H.ProjectSelectorT(step) : new H.ProjectSelectorT(null, structuredValue(step))),
      new H.ProjectValueT(oldValue !== undefined, oldValue === undefined ? null : serialize(oldValue)),
      new H.ProjectValueT(newValue !== undefined, newValue === undefined ? null : serialize(newValue))))
  }

  async operateFields(edits: H.ProjectEditT[] | (() => H.ProjectEditT[])) {
    if (typeof edits === 'function') await this.operate(H.ProjectOperationBody.ProjectEdits, () => new H.ProjectEditsT(edits()))
    else if (edits.length) await this.operate(H.ProjectOperationBody.ProjectEdits, new H.ProjectEditsT(edits))
  }

  /** Wait for submitted actions; editors retain any rejected text themselves. */
  async save() { await this.pendingOperations.at(-1)?.catch(e => { this.saveError = rpcErrorText(e) }) }

  reloadApproval?: { baseRev: bigint; permissions: string[] }
  reloadingExternal = false

  async answerReloadApproval(allow: boolean, selected: string[]) {
    const request = this.reloadApproval
    this.reloadApproval = undefined
    this.changed()
    if (allow && request) await this.reloadExternal(request.permissions.filter(p => selected.includes(p)), request.baseRev)
  }

  async reloadExternal(approved: string[] = [], baseRev = this.rev) {
    if (!this.client || this.reloadingExternal) return
    this.reloadingExternal = true
    this.changed()
    try {
      await this.operate(H.ProjectOperationBody.ProjectReload, new H.ProjectReloadT(baseRev, approved), false)
      this.saveError = undefined
    } catch (e) {
      if (e instanceof RPCFailure && e.kind === D.FailureKind.approval_required && e.permissions.length) {
        this.reloadApproval = { baseRev, permissions: [...new Set([...approved, ...e.permissions])] }
        this.saveError = undefined
      } else this.saveError = rpcErrorText(e)
    } finally { this.reloadingExternal = false }
    this.changed()
  }

  /** Mutates a scope's canvas in the draft (inside a Card in Card: its external's). */
  updateGraph(scope: string[], fn: (g: JObj) => void) {
    const prefix = this.projectPrefix(scope)
    if (prefix === undefined) return
    const before = prefix ? this.externals.get(prefix)?.project : this.project
    if (!before) return
    const after = clone(before), graph = clone(get(before, 'canvas')) ?? obj()
    if (!isObj(after) || !isObj(graph)) return
    fn(graph); after.set('canvas', graph)
    this.editJSON(prefix + 'tsugumi.json', before, after)
  }

  /** Sets a Card's definition files in the draft (undefined removes them). */
  setCardDefinition(k: CardKey, d: DefinitionDraft | undefined) {
    const dir = this.definitionDir(k), before = this.cardDefinitionDraft(k)
    if (!dir || !d) return
    this.editJSON(dir + '_card.json', before?.card, d.card)
    this.editNotes(dir, before?.meta, d.meta)
  }

  /** Changes a Card's notes in the draft. */
  updateMeta(k: CardKey, fn: (m: JObj) => void) {
    const d = this.cardDefinitionDraft(k)
    if (!d) return
    const n = cloneDef(d)
    if (!isObj(n.meta)) n.meta = obj()
    fn(n.meta as JObj)
    this.setCardDefinition(k, n)
  }

  cardEditFailed(e: unknown) {
    this.notice = rpcErrorText(e)
    this.changed()
  }

  /** Starts writing a Draft's content on its Card. */
  async startDraftEdit(k: CardKey, revision?: RevisionEdit) {
    if (!revision && this.inlineDraft) {
      if (this.inlineDraft.card === k) return
      await this.finishDraftEdit()
      if (this.inlineDraft) return
    }
    revision ??= new RevisionEdit()
    const content = str(get(this.cardMeta(k), 'content')) ?? ''
    revision.reload(this.rev)
    this.inlineDraft = { card: k, content, initialContent: content, initialReadme: splitCardNotes(this.cardMeta(k)).readme, revision }
    this.changed()
  }

  setDraftEdit(change: Partial<Pick<InlineDraft, 'content'>>) {
    if (!this.inlineDraft) return
    this.inlineDraft = { ...this.inlineDraft, ...change }
    this.changed()
  }

  /** Saves the Draft text and keeps the edit open if saving fails. */
  async finishDraftEdit(overwrite = false): Promise<void> {
    if (this.draftFinishTask) return this.draftFinishTask
    if (!this.inlineDraft) return
    const task = this.saveDraftChanges(overwrite)
    this.draftFinishTask = task
    try { return await task } finally { this.draftFinishTask = undefined; this.changed() }
  }

  /** Repeat only after a successful write when more text arrived during that write. */
  private async saveDraftChanges(overwrite: boolean): Promise<void> {
    while (this.inlineDraft) {
      const e: InlineDraft = this.inlineDraft
      if (!this.instance(e.card) || e.content === e.initialContent) {
        this.inlineDraft = undefined
        return
      }
      const dir = this.definitionDir(e.card)
      const base = dir && e.revision.jsonBase(dir + 'README.md', e.initialReadme, overwrite)
      const before = typeof base === 'string' ? base : undefined
      const readme = parseReadme(before ?? '')
      if (!dir || !readme) {
        e.revision.error = L('Draft を保存できません。Card の README.md を確認してください。')
        e.revision.changed()
        return
      }
      const after = printReadme({ ...readme, body: e.content })
      const ok = await e.revision.apply(this as SessionEditing as ProjectSession,
        x => x.appendEdits([x.jsonEdit(dir + 'README.md', before, after)]))
      if (!ok || this.inlineDraft?.revision !== e.revision) return
      if (this.inlineDraft.content === e.content) {
        this.inlineDraft = undefined
        return
      }
      this.inlineDraft = { ...this.inlineDraft, initialContent: e.content, initialReadme: after }
      overwrite = false
    }
  }
}
