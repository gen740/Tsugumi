// The bird and its colours, the same as the app's
// (ui/macos/Sources/App/Loading/TsugumiArt.swift and Presence/BirdArt.swift).
// Nothing here knows about projects or sessions.

export const PALETTE = { tealTop: '#2d5a5c', tealBottom: '#132b33', rufous: '#c97d3d' }

function hex(v: number, a = 1) {
  return `rgba(${(v >> 16) & 0xff},${(v >> 8) & 0xff},${v & 0xff},${a})`
}

/** The app's seeded generator, so the ground's facets fall where they do there. */
export class SeededRandom {
  private state: bigint
  constructor(seed: number) {
    this.state = BigInt.asUintN(64, BigInt(seed) * 0x9e3779b97f4a7c15n)
  }
  next(lo: number, hi: number) {
    this.state = BigInt.asUintN(64, this.state * 6364136223846793005n + 1442695040888963407n)
    return lo + ((hi - lo) * Number(this.state >> 11n)) / 2 ** 53
  }
}

// ---- Bird ----------------------------------------------------------------------------

type Part = 'body' | 'wing' | 'eye'

/** The key-visual bird, polygon for polygon, in its SVG coordinates (facing right): the app
 *  icon's bird (docs/assets/tsugumi-icon.svg #tsugumi-bird). `wing` facets flap about the shoulder. */
export const TsugumiBird = (() => {
  const source: [Part, string, number, number][] = [
    ['body', '472,612 490,612 484,704 470,704', 0xc08d68, 1], ['body', '530,606 548,606 544,702 530,702', 0xb07c58, 1],
    ['body', '310,513 338,615 227,706 171,700', 0x3f2a1a, 1],
    ['body', '385,419 584,349 649,374 668,470 559,601 474,635 338,615 310,513', 0xefe0c3, 1],
    ['body', '573,449 610,454 585,485', 0x3b2718, 1], ['body', '601,494 638,496 617,528', 0x3b2718, 1],
    ['body', '537,534 574,538 552,570', 0x3b2718, 1],
    ['body', '471,333 535,289 612,297 647,328 584,349 625,429 385,419', 0x6f4a2c, 1],
    ['body', '584,349 647,328 649,374', 0x3b2718, 1], ['body', '523,329 611,310 620,325 544,344', 0xf1e2c4, 1],
    ['eye', '581,333 598,340 602,358 587,370 570,364 567,345', 0x16100b, 1],
    ['body', '649,374 647,328 734,351 685,350', 0x2e2117, 1], ['body', '649,374 685,350 734,351', 0xd9a441, 1],
    ['wing', '508,399 408,433 293,598 393,580 509,521 540,463', 0x9a5526, 1],
    ['wing', '508,399 437,511 509,521 540,463', 0xc97d3d, 1],
  ]
  const facets = source.map(([part, pts, v, a]) => ({
    part,
    points: pts.split(' ').map((p) => { const [x, y] = p.split(',').map(Number); return { x, y } }),
    color: hex(v, a),
  }))
  return {
    feet: { x: 507, y: 704 },
    beakTip: 734,
    tailTip: 171,
    /** The top of the bird (its crown). */
    top: 289,
    facets,
  }
})()

/** The guide's bird as SVG polygons in TsugumiBird's coordinates, with its wing apart so it can flap. */
export function guideBirdPolygons(): { bird: string; wing: string } {
  const of = (wing: boolean) => TsugumiBird.facets.filter((f) => (f.part === 'wing') === wing)
    .map((f) => `<polygon points="${f.points.map((q) => `${q.x},${q.y}`).join(' ')}" fill="${f.color}"/>`).join('')
  return { bird: of(false), wing: of(true) }
}
