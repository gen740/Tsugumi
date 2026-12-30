// The page's adapter for hostd's Host and Agent services: one WebSocket of
// each on this origin (hostd checks the page's cookie), with the page's Host
// Hello token. hostd owns the state; this keeps presentation glue only.
import { encodeRequest, decodeReply, hostMethod } from './serviceWire'
export { CoreHostError } from './serviceWire'
import { openPageRpc } from '../wire/host'
import type { Transport } from '../wire/rpc'

type HostEvent = { type: string; value: any }

class Connection {
  private transport?: Transport
  private nextId = 0n
  private opening?: Promise<void>

  constructor(private host: CoreHost, private hostContract: boolean) {}

  private connect() {
    return this.opening ??= this.start().catch((e) => { this.opening = undefined; throw e })
  }

  private async start() {
    const { token, transport } = await openPageRpc(this.hostContract ? 'host' : 'agent')
    this.transport = transport
    transport.onEvent = (frame) => {
      const reply = decodeReply(frame, this.hostContract)
      if (reply.event) this.host.event(reply.event)
    }
    transport.onClose = () => {
      if (this.transport !== transport) return
      this.transport = undefined
      this.opening = undefined
      if (this.hostContract) this.host.event({ type: 'Disconnected', value: new Error('Service connection closed') })
    }
    try {
      await this.write('HelloRequest', { token, client: 'Web' })
    } catch (error) {
      transport.close()
      throw error
    }
    if (this.hostContract) this.host.event({ type: 'Connected', value: {} })
  }

  private async write(method: string, value: unknown): Promise<any> {
    const transport = this.transport
    if (!transport) throw new Error('Service connection is closed')
    const requestId = ++this.nextId
    const reply = transport.call(encodeRequest(method, value, requestId, this.hostContract), 0)
    const decoded = decodeReply(await reply, this.hostContract)
    if (decoded.error) throw decoded.error
    return decoded.value
  }

  async call<T>(method: string, value: unknown = {}): Promise<T> {
    await this.connect()
    return this.write(method, value)
  }
}

export class CoreHost {
  private readonly agent = new Connection(this, false)
  private readonly host = new Connection(this, true)
  readonly user = {
    call: <T = any>(method: string, value: any = {}): Promise<T> =>
      (hostMethod(method) ? this.host : this.agent).call<T>(method, value),
  }
  private hostListeners = new Set<(event: HostEvent) => void>()
  observeHost(fn: (event: HostEvent) => void) {
    this.hostListeners.add(fn)
    return () => this.hostListeners.delete(fn)
  }
  event(event: HostEvent) { for (const listener of this.hostListeners) listener(event) }

  /** Opens the Host connection (its events start with it). */
  async connectHost() { await this.user.call('HostActivityRequest') }

  async getSettings(profile: string): Promise<{ revision: string; values: { key: string; value: unknown }[] }> {
    return this.user.call('SettingsGetRequest', { profile })
  }
}
