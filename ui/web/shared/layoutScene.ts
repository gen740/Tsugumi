// Canvas geometry sent to the host for arranging and moving Cards.
export interface LayoutPort { name: string; x: number; y: number }
interface LayoutCard {
  id: string
  x: number
  y: number
  width: number
  height: number
  /** Its ports may be drawn in another order. */
  reorderable: boolean
  /** Where each port is on the Card (from `CardGeometry`), in the order drawn. */
  inputs: LayoutPort[]
  outputs: LayoutPort[]
}
interface LayoutWire { from: string; fromPort: string; to: string; toPort: string }
/** A note. */
export interface LayoutBox { id: string; x: number; y: number; width: number; height: number }
interface LayoutBarEnd { name: string; card: string; port: string }
/** A bar of a Card in Card; `at` only when it was put somewhere by hand. */
export interface LayoutBar { ends: LayoutBarEnd[]; at?: { x: number; y: number } }
export interface LayoutScene {
  grid: number
  snap: boolean
  cards: LayoutCard[]
  wires: LayoutWire[]
  notes: LayoutBox[]
  inputs?: LayoutBar
  outputs?: LayoutBar
}
