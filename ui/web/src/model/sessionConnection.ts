import type { EnvironmentState } from './sessionState'
import type { DocumentRevisions } from './documentRevisions'
import { H } from '../wire/hostLayout'
import { projectHost } from '../wire/projectHost'
import { environmentHost } from '../wire/environment'
import { R, RPCClient, RPCError, s, Transport, uuid, webSocketTransport, rpcErrorText } from '../wire/rpc'
import { Observable } from './observable'
import { L } from '../i18n'

/** A failure to reach the tsugumid, as opposed to one while reading the project. */
class Unreached extends Error {
  constructor(readonly cause: unknown) {
    super(rpcErrorText(cause))
  }
}
export type Notification = Parameters<NonNullable<RPCClient['onNotification']>>[0]

// The connection of a ProjectSession: the project's environment (started
// through hostd), its trust, and the RPC connection to its tsugumid with
// reconnection. Notifications arrive here in batches and are handed to
// `handle`.
export abstract class SessionConnection extends Observable {
  abstract readonly dir: string
  abstract readonly viewId: string
  /** Made or copied by this page: it becomes a repository when it connects. */
  abstract makeRepositoryOnConnect: boolean
  protected abstract readonly documentRevisions: DocumentRevisions
  protected abstract applyOpen(opened: R.OpenResultT): void
  protected abstract restoreCardStates(c: RPCClient): Promise<void>
  protected abstract resetLiveViews(): void
  protected abstract handle(e: Notification): void

  projectHost = projectHost
  projectTrust: number | undefined
  trustedFolder = ''
  async refreshProjectTrust() {
    const result = await this.projectHost.trust(this.dir)
    this.projectTrust = result.decision
    this.trustedFolder = s(result.trustedFolder)
    this.changed()
  }
  async setProjectTrust(trusted: boolean) {
    try {
      const result = await this.projectHost.trust(this.dir, trusted ? H.ProjectTrustDecision.Trusted : H.ProjectTrustDecision.Untrusted)
      this.projectTrust = result.decision
      this.trustedFolder = s(result.trustedFolder)
    } catch (error) { this.connectionMessage = rpcErrorText(error) }
    this.changed()
  }

  environmentHost = environmentHost
  protected environmentKey?: string
  environment: EnvironmentState = { state: 'stopped' }
  connected = false
  connectionMessage?: string
  /** The last connection failed before the project could be read (tsugumid was not reached), not while reading it. */
  connectionFailed = false
  /** Opens the transport to a tsugumid (the tests give their own). */
  openTransport: (url: string, signal?: AbortSignal) => Promise<Transport> = webSocketTransport
  private connectionEpoch?: symbol
  protected connecting?: AbortController
  protected client?: RPCClient
  projectId?: string
  endpoint?: string
  readyFile?: string
  private reconnecting = false
  private environmentChange?: Promise<unknown>
  /** Hostd is restarting the environment to change its shared folders: the
   *  window keeps the project and the chat and shows the restart as a status. */
  restartingEnvironment = false
  /** Last user-facing problem of an action (run refused, import failed, ...). */
  notice?: string
  protected closed = false

  get rpc(): RPCClient | undefined {
    return this.client
  }

  start(moveAside = false) {
    // Shown as starting at once: the loading card, never a "stopped" page.
    if (this.environment.state === 'stopped' || moveAside) {
      this.environment = { state: 'starting', message: '' }
    }
    void this.openConnection(moveAside)
  }

  private async openConnection(moveAside = false) {
    if (this.closed) return
    const epoch = this.connectionEpoch = Symbol()
    this.connecting?.abort()
    const connection = this.connecting = new AbortController()
    this.connectionMessage = undefined
    this.changed()
    try {
      await this.refreshProjectTrust()
      connection.signal.throwIfAborted()
      const env = await this.environmentHost.start(this.dir, moveAside)
      if (epoch !== this.connectionEpoch || this.closed) return
      this.environment = env
      this.changed()
      if (env.state !== 'ready') return
      const { client: c, opened } = await this.openProject(env.endpoint!, env.token, env.projectId, connection.signal)
      if (this.closed || epoch !== this.connectionEpoch) {
        c.close()
        return
      }
      this.client = c
      this.projectId = env.projectId
      this.endpoint = env.endpoint
      this.readyFile = env.readyFile
      this.applyOpen(opened)
      this.connected = true
      this.listen(c)
      c.onClose = () => {
        if (this.client !== c) return
        this.documentRevisions.disconnect(new RPCError('disconnected', L('接続していません')))
        this.connected = false
        this.resetLiveViews()
        this.changed()
        this.reconnect()
      }
      if (this.makeRepositoryOnConnect) {
        this.makeRepositoryOnConnect = false
        await c.versionInit(uuid(), 'ui').catch(() => {})
      }
      this.changed()
      await this.restoreCardStates(c)
    } catch (e) {
      if (epoch !== this.connectionEpoch || this.closed) return
      this.connected = false
      this.resetLiveViews()
      this.connectionFailed = e instanceof Unreached
      this.connectionMessage = rpcErrorText(e instanceof Unreached ? e.cause : e)
      if (this.environment.state === 'starting' || this.environment.state === 'reconnecting') this.environment = { state: 'ready' }
      this.changed()
    } finally {
      if (this.connecting === connection) this.connecting = undefined
    }
  }

  private async openProject(endpoint: string, token: string | undefined, projectId: string | undefined, signal: AbortSignal) {
    let client: RPCClient | undefined
    const cancel = () => client?.close()
    try {
      try {
        client = new RPCClient(await this.openTransport(endpoint, signal))
        signal.throwIfAborted()
        signal.addEventListener('abort', cancel, { once: true })
        await client.connect(token, projectId || undefined)
      } catch (e) {
        if (e instanceof RPCError && e.code === 'disconnected') throw new Unreached(e)
        throw e
      }
      const opened = await client.open(this.viewId)
      signal.throwIfAborted()
      return { client, opened }
    } catch (e) {
      client?.close()
      throw e
    } finally {
      signal.removeEventListener('abort', cancel)
    }
  }

  /** Reconnects after a lost connection: Hello -> Open -> re-read state. */
  reconnect() {
    if (this.closed || this.reconnecting || this.environmentChange) return
    this.reconnecting = true
    this.environment = { state: 'reconnecting' }
    const old = this.client
    this.client = undefined
    old?.close()
    this.connected = false
    this.resetLiveViews()
    this.changed()
    void (async () => {
      // The host Start request joins a restart and answers only when ready or
      // failed; a fixed number of browser retries cannot budget VM startup.
      if (!this.closed && !this.environmentChange) await this.openConnection()
      this.reconnecting = false
    })()
  }

  /** Pause this view while hostd changes shares and restarts the environment. */
  async withEnvironmentChange<T>(operation: () => Promise<T>): Promise<T> {
    while (this.environmentChange) { try { await this.environmentChange } catch {} }
    if (this.closed) throw new Error(L('接続していません'))
    const run = (async () => {
      let completed: { value: T } | undefined
      this.connectionEpoch = Symbol()
      const old = this.client
      this.client = undefined
      old?.close()
      this.connected = false
      this.resetLiveViews()
      this.environment = { state: 'starting', message: L('tsugumid の応答を待っています') }
      this.restartingEnvironment = true
      this.changed()
      try {
        const value = await operation()
        completed = { value }
        await this.openConnection()
        if (!this.connected) throw new Error(this.connectionMessage ?? L('接続していません'))
        return value
      } catch (error) {
        if (!this.connected) await this.openConnection()
        if (completed && this.connected) return completed.value
        throw error
      }
    })()
    this.environmentChange = run
    try { return await run } finally {
      if (this.environmentChange === run) {
        this.environmentChange = undefined
        this.restartingEnvironment = false
        this.changed()
      }
    }
  }

  async stopEnvironment() {
    this.connectionEpoch = Symbol()
    this.connecting?.abort()
    const c = this.client
    this.client = undefined
    c?.close()
    this.connected = false
    this.resetLiveViews()
    this.changed()
    try { this.environment = await this.environmentHost.stop(this.dir) }
    catch (error) { this.connectionMessage = rpcErrorText(error) }
    this.changed()
  }

  /** Notifications are taken in as they arrive and applied in batches at most
   *  once per frame (or four times a second with no frames): a run with thousands of short invocations causes one
   *  view update per batch, not per event. */
  private listen(c: RPCClient) {
    let inbox: Notification[] = []
    c.onNotification = (e) => {
      if (this.client !== c) return
      inbox.push(e)
      if (inbox.length > 1) return
      const apply = () => {
        cancelAnimationFrame(frame)
        clearTimeout(timer)
        const batch = inbox
        inbox = []
        if (this.client !== c) return
        for (const ev of batch) {
          if (this.client !== c) break
          this.handle(ev)
        }
        this.changed()
      }
      const frame = requestAnimationFrame(apply)
      // A tab in the background has no frames: the run still goes on, and must be seen to.
      const timer = setTimeout(apply, 250)
    }
  }
}
