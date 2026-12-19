// Line icons standing in for the SF Symbols the macOS UI uses (same names,
// so views read like their SwiftUI counterparts). 16×16 grid, stroked.
import type { CSSProperties } from 'react'
import { iconShape } from './icons/paths'

export function Icon({ name, size = 14, style, className, title }: { name: string; size?: number; style?: CSSProperties; className?: string; title?: string }) {
  const common = { width: size, height: size, viewBox: '0 0 16 16', className: 'icon ' + (className ?? ''), style, 'aria-hidden': !title, role: title ? 'img' : undefined }
  const { backdrop, d, fill, opacity, stroke, width } = iconShape(name)
  return (
    <svg {...common}>
      {title && <title>{title}</title>}
      {backdrop === 'circle' ? <circle cx="8" cy="8" r="6.6" fill="currentColor" />
        : backdrop && <path d={backdrop} fill="currentColor" />}
      {d && <path d={d} fill={fill} fillOpacity={opacity} stroke={stroke} strokeWidth={width} strokeLinecap="round" strokeLinejoin="round" />}
    </svg>
  )
}
