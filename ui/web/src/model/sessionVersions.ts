import { SessionCanvas } from './sessionCanvas'
import { H } from '../wire/hostLayout'
import { VersionCommentT } from '../../shared/gen/tsugumi/rpc/version-comment'
import { R, RPCError, uuid, rpcErrorText } from '../wire/rpc'
import { L } from '../i18n'

// The project's versions (a repository kept by tsugumid, read through hostd):
// the graph, each version's canvas, comments and change record, and naming or
// starting from a version.
export abstract class SessionVersions extends SessionCanvas {
  /** The project's versions as last read (tsugumid/runtime/src/versions.cc). */
  versionComments = new Map<string, VersionCommentT[]>()
  versionGraphRevision = 0
  versionGraph?: R.VersionGraphT
  /** Why the last read of it failed. */
  versionGraphError?: string
  /** Made or copied by this page: it becomes a repository when it connects. */
  makeRepositoryOnConnect = false

  async refreshVersions() {
    if (!this.client || !this.projectId) return
    const revision = this.versionGraphRevision
    try {
      const graph = await this.projectHost.graph(this.projectId)
      if (revision !== this.versionGraphRevision) return
      this.versionGraph = graph
      this.versionGraphError = undefined
    } catch (e) {
      if (revision !== this.versionGraphRevision) return
      this.versionGraphError = rpcErrorText(e)
    }
    this.changed()
  }

  /** A version's Cards and wires (a commit never changes: read once). */
  versionCanvases = new Map<string, H.VersionCanvasT>()
  versionNoteBusy = new Set<string>()
  versionNoteErrors = new Map<string, string>()
  versionNotes = new Map<string, string>()
  private versionNoteRequests = new Map<string, string>()

  async loadVersionCanvas(commit: string) {
    if (!this.client || this.versionCanvases.has(commit)) return
    try {
      this.versionCanvases.set(commit, await this.layoutHost.versionCanvas(await this.client.versionCanvas(commit)))
      this.changed()
    } catch {}
  }

  async loadVersionComments(commit: string) {
    if (!this.projectId || this.versionComments.has(commit)) return
    this.versionComments.set(commit, await this.projectHost.comments(this.projectId, commit))
    this.changed()
  }

  /** Read a version's change record from hostd; no model is called. */
  async loadVersionNote(commit: string) {
    if (!this.client || !this.projectId) return
    const request = uuid()
    this.versionNoteRequests.set(commit, request)
    this.versionNoteBusy.add(commit)
    this.versionNoteErrors.delete(commit)
    this.changed()
    try {
      await this.loadVersionComments(commit)
      const text = await this.projectHost.note(this.projectId, commit)
      if (this.versionNoteRequests.get(commit) === request) this.versionNotes.set(commit, text)
    } catch (e) {
      if (this.versionNoteRequests.get(commit) === request) this.versionNoteErrors.set(commit, String((e as Error)?.message ?? e))
    } finally {
      if (this.versionNoteRequests.get(commit) === request) {
        this.versionNoteBusy.delete(commit)
        this.versionNoteRequests.delete(commit)
      }
      this.changed()
    }
  }

  async makeRepository() {
    if (!this.client) throw new RPCError('disconnected', L('接続していません'))
    await this.client.versionInit(uuid(), 'ui')
    await this.refreshVersions()
  }

  /** Names what is saved now as a version (a commit and an annotated tag). */
  async markVersion(name: string, message: string) {
    if (!this.client) throw new RPCError('disconnected', L('接続していません'))
    if (this.dirty) await this.save()
    if (this.dirty) throw new Error(L('未保存の変更があります。保存してから選んでください。'))
    await this.client.versionMark(uuid(), 'ui', name, message)
    await this.refreshVersions()
  }

  /** Starts from `commit`: the documents become that version's; a change and
   *  run from there opens a branch, and nothing later is lost. */
  async startFrom(commit: string) {
    if (!this.client) throw new RPCError('disconnected', L('接続していません'))
    if (this.dirty) throw new Error(L('未保存の変更があります。保存してから選んでください。'))
    await this.client.versionCheckout(this.rev, uuid(), 'ui', commit)
    await this.refreshVersions()
  }
}
