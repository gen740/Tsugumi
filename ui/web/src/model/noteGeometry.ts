import { dbl, get, isObj, J, JObj } from '../../shared/json'
import type { Rect } from './canvasKit'

// One measured Markdown body per note revision. Measure before the camera
// transform so every canvas operation uses the same world-space rectangle.
const contentHeights = new WeakMap<JObj, number>()

export function measureNote(note: J, height: number): boolean {
  if (!isObj(note) || contentHeights.get(note) === height) return false
  contentHeights.set(note, height)
  return true
}

export const noteRect = (note: J | undefined): Rect => ({
  x: dbl(get(note, 'x')) ?? 0, y: dbl(get(note, 'y')) ?? 0,
  width: dbl(get(note, 'width')) ?? 240,
  height: Math.max(dbl(get(note, 'height')) ?? 120, isObj(note) ? contentHeights.get(note) ?? 0 : 0),
})
