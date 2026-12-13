import { rpcErrorText } from '../wire/rpc'
import { useEffect, useRef, useState } from 'react'
import { L } from '../i18n'
import type { LiveView, ViewMessage } from '../model/liveViews'
import { dragRects, notifyRequest, type ViewRequest } from '../model/viewRequests'

export type SendHtmlView = (view: LiveView, bytes: Uint8Array<ArrayBuffer>, to: string) => Promise<unknown>
export type ReadHtmlView = (view: LiveView, signal: AbortSignal) => Promise<string>

/** The isolated frame's permissions: the view may write the clipboard and read gamepads. */
export const viewFrameAllow = 'clipboard-write *; gamepad *'

export function HtmlViewFrame({ view, read, send, request }: {
  view: LiveView; read: ReadHtmlView; send: SendHtmlView
  /** The view's requests of its window; true when done. */
  request?: (request: ViewRequest) => boolean
}) {
  const frame = useRef<HTMLIFrameElement>(null)
  // The latest handler, without remounting the frame when it changes.
  const handler = useRef(request)
  handler.current = request
  const url = './modules/viewer.html'
  const [error, setError] = useState('')
  const [messageError, setMessageError] = useState('')
  useEffect(() => {
    const target = frame.current
    if (!target) return
    const loading = new AbortController()
    let html: string | undefined
    let ready = false
    let mounted = false
    let pending: ViewMessage[] = []
    let scheduled = false
    let ticket = 0
    const outstanding = new Map<number, () => void>()
    const messageMax = 1 << 24
    let reverseBytes = 0
    const reverse: { bytes: Uint8Array<ArrayBuffer>; to: string; id: number; size: number }[] = []
    let sending = false
    const release = () => {
      for (const message of pending) message.complete?.()
      for (const complete of outstanding.values()) complete()
      pending = []
      outstanding.clear()
    }
    const post = (message: object, transfer: Transferable[] = []) =>
      target.contentWindow?.postMessage({ tsugumi: 'view', message }, '*', transfer)
    const flush = () => {
      scheduled = false
      if (loading.signal.aborted || !ready) return
      if (!mounted) {
        if (html === undefined) return
        post({ type: 'mount', html })
        html = undefined
        mounted = true
      }
      for (const message of pending) {
        const bytes = message.bytes.buffer
        const id = ++ticket
        if (message.complete) outstanding.set(id, message.complete)
        post({ type: 'data', bytes, ticket: id }, [bytes])
      }
      pending = []
    }
    const schedule = () => {
      if (scheduled) return
      scheduled = true
      queueMicrotask(flush)
    }
    const stop = view.listen(message => {
      pending.push(message)
      schedule()
    })
    const flushReverse = async () => {
      if (sending || loading.signal.aborted) return
      sending = true
      while (reverse.length && !loading.signal.aborted) {
        const { bytes, to, id, size } = reverse.shift()!
        let error: string | undefined
        try {
          await send(view, bytes, to)
        } catch (cause) {
          error = rpcErrorText(cause)
          if (!loading.signal.aborted) setMessageError(error)
        } finally {
          reverseBytes -= size
          if (!loading.signal.aborted) post({ type: 'sendResult', id, size, error })
        }
      }
      sending = false
    }
    const receive = (event: MessageEvent) => {
      if (event.source !== target.contentWindow) return
      const data = event.data
      if (data?.tsugumi === 'ready') {
        ready = true
        schedule()
      } else if (data?.tsugumi === 'credit') {
        outstanding.get(data.ticket)?.()
        outstanding.delete(data.ticket)
      } else if (data?.tsugumi === 'messageDropped') {
        setMessageError(L('ビューのメッセージを送信できませんでした'))
      } else if (data?.tsugumi === 'request' && Number.isSafeInteger(data.id)) {
        const asked = data.kind === 'notify' ? notifyRequest(data.value)
          : data.kind === 'size' && Number.isInteger(data.value?.width) && Number.isInteger(data.value?.height) &&
            data.value.width > 0 && data.value.height > 0
            ? { kind: 'size' as const, width: data.value.width as number, height: data.value.height as number } : undefined
        const done = !!asked && !!handler.current?.(asked)
        post({ type: 'sendResult', id: data.id, size: 0, error: done ? undefined : L('ビューの要求を受け付けませんでした') })
      } else if (data?.tsugumi === 'drag') {
        const rects = dragRects(data.rects)
        if (rects) handler.current?.({ kind: 'drag', rects })
      } else if (data?.tsugumi === 'send' && data.bytes instanceof ArrayBuffer &&
        typeof data.to === 'string' && Number.isSafeInteger(data.id)) {
        const bytes = new Uint8Array(data.bytes)
        const size = Math.max(1, bytes.length) + 2 * data.to.length
        if (bytes.length > messageMax || data.to.length > messageMax / 2 || reverseBytes > messageMax) {
          const error = L('ビューのメッセージを送信できませんでした')
          setMessageError(error)
          post({ type: 'sendResult', id: data.id, size, error })
        } else {
          reverseBytes += size
          reverse.push({ bytes, to: data.to, id: data.id, size })
          void flushReverse()
        }
      }
    }
    window.addEventListener('message', receive)
    target.contentWindow?.postMessage({ tsugumi: 'probe' }, '*')
    setError('')
    setMessageError('')
    void read(view, loading.signal).then(source => {
      if (loading.signal.aborted) return
      html = source
      schedule()
    }).catch(cause => {
      if (loading.signal.aborted) return
      release()
      stop()
      setError(rpcErrorText(cause))
    })
    return () => {
      loading.abort()
      reverse.length = 0
      html = undefined
      release()
      stop()
      window.removeEventListener('message', receive)
      post({ type: 'dispose' })
    }
  }, [view, read, send, url])

  return <>
    <iframe ref={frame} sandbox="allow-scripts" allow={viewFrameAllow} src={url} title={view.name} hidden={!!error} />
    {messageError && <p className="caption" role="alert">{messageError}</p>}
    {error && <p className="caption" role="alert">{L('ビューを読み込めません: {0}', error)}</p>}
  </>
}
