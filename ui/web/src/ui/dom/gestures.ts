/** Follows a pointer from `e` until it is released: `move` once it moved past
 *  `threshold` pixels, `end` with whether it did. */
export function drive(
  e: Pick<PointerEvent, 'clientX' | 'clientY' | 'pointerId'>, threshold: number,
  move: (ev: PointerEvent) => void, end?: (ev: PointerEvent, moved: boolean) => void, signal?: AbortSignal,
) {
  const sx = e.clientX, sy = e.clientY
  let moved = false
  const onMove = (ev: PointerEvent) => {
    if (ev.pointerId !== e.pointerId) return
    if (!moved && Math.hypot(ev.clientX - sx, ev.clientY - sy) < threshold) return
    moved = true
    move(ev)
  }
  const onUp = (ev: PointerEvent) => {
    if (ev.pointerId !== e.pointerId) return
    window.removeEventListener('pointermove', onMove)
    window.removeEventListener('pointerup', onUp)
    window.removeEventListener('pointercancel', onUp)
    end?.(ev, moved)
  }
  window.addEventListener('pointermove', onMove, { signal })
  window.addEventListener('pointerup', onUp, { signal })
  window.addEventListener('pointercancel', onUp, { signal })
}
