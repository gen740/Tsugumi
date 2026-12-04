import { errorMessage } from '../errorMessage'
import { DawnViewInstance } from './instance'
import { loadView } from './loadView'
import { sampleRate, type AudioChunk, type AudioClock, type AudioRequest, type ViewCommand, type ViewNotice } from './workerProtocol'

const worker = globalThis as unknown as {
  postMessage(notice: ViewNotice, transfer?: Transferable[]): void
  onmessage: (event: MessageEvent<ViewCommand>) => void
}
const post = (notice: ViewNotice, transfer?: Transferable[]) => worker.postMessage(notice, transfer)

const recipients = new Set<string>()
let instance: DawnViewInstance | undefined
let visible = true
let clock: AudioClock | undefined
let nextSend = 0
let sendReply: ((error?: string) => void) | undefined
let windowed = false

function onAudio(port: MessagePort, initialClock: AudioClock) {
  clock = initialClock
  port.onmessage = ({ data }: MessageEvent<AudioRequest>) => {
    const { frame, frames } = data
    const heard = clock!.absoluteTime + (frame / sampleRate - clock!.contextTime) * 1000
    const samples = instance?.audio(frames, heard)
    const chunk: AudioChunk = { frame, samples }
    port.postMessage(chunk, samples ? [samples.buffer] : [])
  }
}

async function run(command: ViewCommand) {
  switch (command.type) {
    case 'start': {
      for (const card of command.recipients) recipients.add(card)
      visible = command.visible
      windowed = command.windowed
      const { module } = await loadView(command.bytes)
      instance = await DawnViewInstance.mount(module, command.canvas, command.size, {
        send: (bytes, to) => new Promise<void>((resolve, reject) => {
          const id = ++nextSend
          sendReply = error => error ? reject(new Error(error)) : resolve()
          post({ type: 'send', id, bytes, to }, [bytes.buffer])
        }),
        acceptsRecipient: to => to === '*' ? recipients.size !== 0 : recipients.has(to),
        onSendError: cause => post({ type: 'sendError', message: cause === undefined ? '' : errorMessage(cause) }),
        onGpuError: message => post({ type: 'gpuError', message }),
        onFatal: cause => post({ type: 'fatal', message: errorMessage(cause) }),
        onCall: started => post({ type: 'call', started }),
        onTextArea: area => post({ type: 'textArea', area }),
        // Only a WINDOW can be resized at the view's request.
        request: request => {
          if (request.kind === 'size' && !windowed) return -1
          post({ type: 'request', request })
          return 0
        },
      }, command.refreshPeriod, visible)
      post({ type: 'ready', features: instance.features })
      break
    }
    case 'recipient':
      if (command.registered) recipients.add(command.card)
      else recipients.delete(command.card)
      break
    case 'visible':
      visible = command.visible
      instance?.setVisible(visible)
      break
    case 'refresh':
      if (instance) instance.refreshPeriod = command.period
      break
    case 'message':
      instance!.deliver(command.bytes, command.at)
      post({ type: 'complete', id: command.id })
      break
    case 'resize':
      instance!.resize(command.size, command.at)
      post({ type: 'complete', id: command.id })
      break
    case 'input':
      instance!.input(command.event, command.at)
      post({ type: 'complete', id: command.id })
      break
    case 'snapshot': {
      const png = await instance!.snapshot(command.forRunPicture)
      post({ type: 'complete', id: command.id, png }, [png.buffer])
      break
    }
    case 'sendResult':
      if (command.id === nextSend) {
        sendReply?.(command.error)
        sendReply = undefined
      }
      break
    case 'audio':
      onAudio(command.port, command.clock)
      break
    case 'audioClock':
      clock = command.clock
      break
  }
}

worker.onmessage = ({ data }: MessageEvent<ViewCommand>) => {
  void run(data).catch(cause => {
    const message = errorMessage(cause)
    if (data.type === 'message' || data.type === 'resize' || data.type === 'input' || data.type === 'snapshot')
      post({ type: 'complete', id: data.id, error: message })
    else
      post({ type: 'fatal', message })
  })
}
