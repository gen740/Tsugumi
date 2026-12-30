import { midPoint, type Camera, type Scene, type RoutedWire } from '../../model/canvas'
import { connectionKey } from '../../model/presence'
import { type CardKey, path } from '../../model/documentValues'
import { attr, svg, text } from './elements'
import { wireStrokes, WIRE_DOT, WIRE_DOT_MIN, WIRE_DOT_SELECTED } from './cardVisuals'

interface WireNodes {
  path: SVGPathElement
  fork?: SVGCircleElement
  count?: SVGTextElement
}

/** The routes stay in workflow coordinates. Pan changes one transform, zoom
 *  also changes the widths and text. Only a new scene needs new routes. */
export class WireLayer {
  readonly el = svg('svg', { class: 'cv-wires', width: '100%', height: '100%', 'aria-hidden': 'true' })
  private readonly world = svg('g')
  private readonly highlights = svg('g', { fill: 'none', stroke: 'var(--green)', 'stroke-width': 3 })
  private nodes: WireNodes[] = []
  private routes?: RoutedWire[]
  private selected?: ReadonlySet<CardKey>
  private zoom?: number
  private saving = false
  constructor() {
    this.el.append(this.world, this.highlights)
  }

  draw(scene: Scene, camera: Camera, animate: boolean, selected: ReadonlySet<CardKey>, progress?: number) {
    const { x, y, zoom } = camera
    const { wires, session } = scene
    attr(this.world, 'transform', `translate(${x} ${y}) scale(${zoom})`)
    if (this.selected === selected && wires === this.routes && zoom === this.zoom && !this.saving && progress === undefined) return
    this.selected = selected
    this.routes = wires
    this.zoom = zoom
    this.saving = progress !== undefined
    const { stroke, w } = wireStrokes(zoom, animate && session.runActive)
    const step = session.presence.step
    const saved = this.saving ? session.connections(scene.scope) : undefined
    wires.forEach((wire, i) => {
      let node = this.nodes[i]
      if (!node) {
        node = { path: svg('path', { fill: 'none', 'stroke-linecap': 'round', 'stroke-linejoin': 'round', 'vector-effect': 'non-scaling-stroke' }) }
        this.world.append(node.path)
        this.nodes.push(node)
      }
      const st = stroke[wire.style]
      const adjacent = selected.size > 0 && (selected.has(wire.from ?? '') || selected.has(wire.to ?? '') ||
        wire.branches?.some(index => selected.has(wires[index].to ?? '')))
      const opacity = selected.size && !adjacent && wire.style !== 'active' && wire.style !== 'selected' ? 0.28 : 1
      attr(node.path, 'opacity', opacity)
      const thick = st.width + (adjacent ? 0.9 : 0) + (wire.executionList ? 2.8 : 0)
      const connection = wire.connection === undefined ? undefined : saved?.[wire.connection]
      const drawing = connection && step?.wires.has(connectionKey(connection))
      attr(node.path, 'd', wire.d)
      attr(node.path, 'stroke', st.color)
      attr(node.path, 'stroke-width', wire.dotted ? Math.max(thick, WIRE_DOT_MIN) : thick)
      attr(node.path, 'pathLength', drawing ? 1 : undefined)
      attr(node.path, 'stroke-dasharray', drawing ? `${progress} 1` : wire.dotted
        ? (wire.style === 'selected' ? WIRE_DOT_SELECTED : WIRE_DOT) : st.dash)
      node.path.classList.toggle('cv-wire-moving', !!st.dash && !drawing)
      if (wire.fork) {
        if (!node.fork) this.world.append(node.fork = svg('circle'))
        attr(node.fork, 'opacity', opacity)
        attr(node.fork, 'cx', wire.fork.x)
        attr(node.fork, 'cy', wire.fork.y)
        attr(node.fork, 'r', Math.max(2, w * 1.6) / zoom)
        attr(node.fork, 'fill', st.color)
      } else {
        node.fork?.remove()
        node.fork = undefined
      }
      const label = wire.count !== undefined ? '×' + wire.count : wire.executionList && !wire.fork && session.runActive ? '×?' : undefined
      const at = label && midPoint(wire.pts)
      if (label && at) {
        if (!node.count) this.world.append(node.count = svg('text', {
          'text-anchor': 'middle', fill: 'var(--label)', stroke: 'var(--window-bg)', 'paint-order': 'stroke', class: 'mono',
        }))
        attr(node.count, 'opacity', opacity)
        attr(node.count, 'x', at.x)
        attr(node.count, 'y', at.y - 7 / zoom)
        attr(node.count, 'stroke-width', 3 / zoom)
        attr(node.count, 'font-size', 11 / zoom)
        text(node.count, label)
      } else {
        node.count?.remove()
        node.count = undefined
      }
    })
    while (this.nodes.length > wires.length) {
      const node = this.nodes.pop()!
      node.path.remove()
      node.fork?.remove()
      node.count?.remove()
    }
    this.highlights.replaceChildren()
    if (progress !== undefined && step) {
      attr(this.highlights, 'opacity', Math.sin(Math.PI * progress))
      for (const k of scene.cardKeys) {
        const ids = path(k)
        if (ids.length !== 1 || !step.cards.has(ids[0])) continue
        const r = scene.cardRect(k)
        this.highlights.append(svg('rect', { x: x + r.x * zoom - 2, y: y + r.y * zoom - 2,
          width: r.width * zoom + 4, height: r.height * zoom + 4, rx: 10 }))
      }
    }
  }
}
