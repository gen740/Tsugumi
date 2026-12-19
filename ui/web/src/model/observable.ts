/** A mutable model object that tells its views when it changed (like
 *  @Observable). Notifications are coalesced into one per microtask. */
export class Observable {
  private listeners = new Set<() => void>()
  private scheduled = false

  subscribe(fn: () => void): () => void {
    this.listeners.add(fn)
    return () => this.listeners.delete(fn)
  }

  changed(): void {
    if (this.scheduled) return
    this.scheduled = true
    queueMicrotask(() => {
      this.scheduled = false
      for (const l of [...this.listeners]) l()
    })
  }
}
