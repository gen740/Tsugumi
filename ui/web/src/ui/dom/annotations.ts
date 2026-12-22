import { arr, dbl, get, str, type J, type JObj } from '../../../shared/json'
import { L } from '../../i18n'
import type { BoundaryPort } from '../../model/canvas'
import type { Rect } from '../../model/canvasKit'
import { NOTE_COLORS } from '../../model/cardDefinition'
import { key } from '../../model/documentValues'
import type { ProjectSession } from '../../model/session'
import { portMark } from './card'
import { html, lineIcon } from './elements'

export const noteColor = (id: J | string | undefined) => {
  const c = str(id)
  return `var(--note-${c && NOTE_COLORS.some(n => n.id === c) ? c : 'yellow'})`
}
export const tint = (color: string, opacity: number) => `color-mix(in srgb, ${color} ${Math.round(opacity * 100)}%, transparent)`
export const noteFontSize = (n: J | undefined) => dbl(get(n, 'fontSize')) ?? 13

export function place(el: HTMLElement, r: Rect) {
  Object.assign(el.style, { position: 'absolute', left: r.x + 'px', top: r.y + 'px', width: r.width + 'px', height: r.height + 'px' })
}

export function boundaryBar(input: boolean, ports: BoundaryPort[], rect: Rect, session: ProjectSession) {
  const title = input ? L('この Card の入力') : L('この Card の出力')
  const el = html('div', 'cv-boundary')
  place(el, rect)
  el.style.borderRadius = '8px'
  el.title = L('ドラッグで移動できます')
  el.setAttribute('aria-label', title + ': ' + ports.map(p => p.name).join(', '))
  const label = html('span', 'cv-boundary-title')
  Object.assign(label.style, { left: '8px', top: '3px', gap: '4px', fontSize: '9.5px' })
  label.append(lineIcon(input ? 'arrow.down.to.line' : 'arrow.down.to.line.compact', 9.5), title)
  el.append(label)
  for (const p of ports) {
    const x = p.point.x - rect.x
    const port = html('span', 'cv-boundary-port')
    Object.assign(port.style, { left: x - 52 + 'px', width: '104px', top: rect.height / 2 + 5 + 'px', fontSize: '10px' })
    port.title = p.inner ? L('内部の接続先: {0}.{1}', session.displayName(p.inner[0]), p.inner[1]) : L('内部の接続先が未設定です')
    port.append(html('span', '', p.name))
    if (p.type) {
      const type = html('span', 'mono secondary', p.type)
      type.style.fontSize = '8px'
      port.append(type)
    }
    const mark = portMark(input, !!p.inner, p.recorded)
    Object.assign(mark.style, { position: 'absolute', left: x - 4 + 'px', top: (input ? rect.height : 0) - 4 + 'px' })
    el.append(port, mark)
  }
  return el
}

export function groupFrame(group: JObj, scope: string[], session: ProjectSession, rect: Rect) {
  const color = noteColor(group.get('color'))
  const name = str(group.get('name'))
  const el = html('div', 'cv-group')
  place(el, rect)
  el.setAttribute('aria-label', L('グループ {0}', name ?? ''))
  Object.assign(el.style, { borderRadius: '12px', background: tint(color, 0.07), borderColor: tint(color, 0.5) })
  const title = html('div', 'cv-group-title')
  Object.assign(title.style, { color, gap: '6px', padding: '5px 10px 0', fontSize: '12px', fontWeight: '600' })
  title.append(lineIcon('rectangle.3.group', 10), name ?? L('グループ'))
  el.append(title)
  const outputs = html('div', 'cv-group-outputs')
  outputs.title = L('グループの公開出力')
  Object.assign(outputs.style, { gap: '2px', padding: '6px' })
  for (const o of arr(group.get('outputs')) ?? []) {
    const c = str(get(o, 'card')), p = str(get(o, 'port'))
    if (!c || !p) continue
    const span = html('span', 'cv-group-output')
    Object.assign(span.style, { color, fontSize: '10px', padding: '2px 6px', background: tint(color, 0.15), gap: '3px' })
    span.append(lineIcon('arrow.right.circle', 10), session.displayName(key([...scope, c])) + '.' + p)
    outputs.append(span)
  }
  if (outputs.childElementCount) el.append(outputs)
  return el
}

export function stickyNote() {
  const el = html('div', 'cv-note')
  el.title = L('ダブルクリックで編集')
  const body = html('div', 'cv-note-text')
  Object.assign(body.style, { position: 'absolute', left: '11px', top: '11px', height: 'auto' })
  const handle = html('span', 'cv-resize secondary')
  handle.title = L('ドラッグしてサイズ変更')
  handle.append(lineIcon('arrow.down.right.and.arrow.up.left', 8))
  el.append(body, handle)
  return { el, body, handle }
}
