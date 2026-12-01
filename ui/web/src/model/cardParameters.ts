import { type J, num, numText, serialize, tryParse } from '../../shared/json'

export interface CardParameter {
  name: string
  type: string
  value: J
}

function parameterLiteral(value: J, type: string): string {
  if (Array.isArray(value) && type.startsWith('[')) {
    const items = value.map(item => parameterLiteral(item, type.slice(1, -1)))
    return '[ ' + items.map(item => item.startsWith('-') ? '(' + item + ')' : item).join(' ') + ' ]'
  }
  if (typeof value === 'string') {
    return '"' + value.replace(/\\/g, '\\\\').replace(/"/g, '\\"').replace(/\$\{/g, '\\$' + '{') + '"'
  }
  const literal = serialize(value, false)
  if (type === 'float') return literal.replace(/^(-?\d+)(?=[eE]|$)/, '$1.0')
  return literal
}

/** Integers keep their exact decimal spelling (64 bit safe); the core
 *  validates types and ranges and reports what it rejects. */
export function parameterInputLiteral(text: string, type: string): string {
  if (type.startsWith('[')) return text
  return parameterLiteral(type === 'string' ? text : tryParse(text) ?? text, type)
}

// params.nix uses std::to_chars' shortest fixed or scientific spelling.
export function parameterFloat(value: number) {
  const sign = value < 0 || Object.is(value, -0) ? '-' : ''
  const [coefficient, power] = Math.abs(value).toExponential().split('e')
  const exponent = Number(power)
  const scientific = coefficient + 'e' + (exponent < 0 ? '-' : '+') + Math.abs(exponent).toString().padStart(2, '0')
  const digits = coefficient.replace('.', '')
  const fixed = Number.isInteger(value) ? BigInt(Math.abs(value)).toString()
    : exponent < 0 ? '0.' + '0'.repeat(-exponent - 1) + digits
    : digits.slice(0, exponent + 1) + '.' + digits.slice(exponent + 1)
  return num(sign + (fixed.length > scientific.length ? scientific : fixed.includes('.') ? fixed : fixed + '.0'))
}

export const paramText = (v: J | undefined, type = ''): string => {
  if (Array.isArray(v)) return parameterLiteral(v, type)
  if (typeof v === 'string') return v
  const n = numText(v)
  if (n !== undefined) return n
  if (typeof v === 'boolean') return v ? 'true' : 'false'
  return ''
}
