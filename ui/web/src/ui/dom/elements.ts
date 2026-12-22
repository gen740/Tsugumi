import { iconShape } from '../icons/paths'

export function html<K extends keyof HTMLElementTagNameMap>(tag: K, className = '', text?: string) {
  const el = document.createElement(tag)
  if (className) el.className = className
  if (text !== undefined) el.textContent = text
  return el
}

export function svg<K extends keyof SVGElementTagNameMap>(tag: K, attributes?: Record<string, string | number>) {
  const el = document.createElementNS('http://www.w3.org/2000/svg', tag)
  if (attributes) for (const name in attributes) el.setAttribute(name, String(attributes[name]))
  return el
}

export function attr(el: Element, name: string, value: number | string | undefined) {
  if (value === undefined) el.removeAttribute(name)
  else if (el.getAttribute(name) !== String(value)) el.setAttribute(name, String(value))
}

export function text(el: Element, value: string) {
  if (el.textContent !== value) el.textContent = value
}

export function lineIcon(name: string, size: number, title?: string) {
  const icon = svg('svg', { class: 'icon', viewBox: '0 0 16 16', width: size, height: size, 'aria-hidden': 'true' })
  if (title) {
    const label = svg('title')
    label.textContent = title
    icon.removeAttribute('aria-hidden')
    icon.setAttribute('role', 'img')
    icon.append(label)
  }
  const { backdrop, d, fill, opacity, stroke, width } = iconShape(name)
  if (backdrop) icon.append(backdrop === 'circle'
    ? svg('circle', { cx: 8, cy: 8, r: 6.6, fill: 'currentColor' })
    : svg('path', { d: backdrop, fill: 'currentColor' }))
  if (d) icon.append(svg('path', { d, fill, 'fill-opacity': opacity, stroke,
    'stroke-width': width, 'stroke-linecap': 'round', 'stroke-linejoin': 'round' }))
  return icon
}
