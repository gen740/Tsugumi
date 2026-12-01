import * as H from '../../shared/gen/tsugumi/host'
import type { VersionCanvasT } from '../../shared/gen/tsugumi/rpc/version-canvas'
import { hostCall } from './host'
import { arr, dbl, get, isObj, num, obj, parse, serialize, str } from '../../shared/json'
export { H, sceneRequest } from '../../shared/hostLayout'

export const layoutHost = {
  async complete(project: string, layout: string, definitions: Record<string, string>) {
    const view = parse(layout)
    const cards = get(view, 'cards')
    const entries = isObj(cards) ? cards.entries() : []
    const positions = entries.map(([id, p]) => new H.CardPositionT(id, dbl(get(p, 'x')) ?? null, dbl(get(p, 'y')) ?? null))
    const notes = (arr(get(view, 'notes')) ?? []).map(n => new H.LayoutBoxT(str(get(n, 'id')) ?? '',
      dbl(get(n, 'x')) ?? 0, dbl(get(n, 'y')) ?? 0, dbl(get(n, 'width')) ?? 240, dbl(get(n, 'height')) ?? 160))
    const request = new H.LayoutCompleteRequestT(project, positions, notes,
      Object.entries(definitions).map(([id, document]) => new H.LayoutDefinitionT(id, document)))
    const result = await hostCall<H.LayoutCompletedT>(H.RequestPayload.LayoutCompleteRequest, request, H.ReplyPayload.LayoutCompleted)
    if (!result.positions.length || !isObj(view)) return layout
    const places = isObj(cards) ? cards : obj()
    for (const place of result.positions) {
      const id = String(place.id)
      const previous = places.get(id)
      const entry = isObj(previous) ? previous : obj()
      if (place.x !== null) entry.set('x', num(place.x))
      if (place.y !== null) entry.set('y', num(place.y))
      places.set(id, entry)
    }
    view.set('cards', places)
    return serialize(view)
  },
  versionCanvas: (data: VersionCanvasT) => hostCall<H.VersionCanvasT>(H.RequestPayload.VersionCanvasRequest,
    new H.VersionCanvasRequestT(data.layout, data.cards.map(c => new H.VersionCanvasCardT(c.id, 0, 0, c.kind, c.fan)),
      data.wires.map(w => new H.VersionCanvasWireT(w.from, w.to))), H.ReplyPayload.VersionCanvas),
}
