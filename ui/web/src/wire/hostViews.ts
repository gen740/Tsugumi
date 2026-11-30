import * as H from '../../shared/gen/tsugumi/host'

import type { ViewInput } from '../dawn/workerProtocol'

export function decodeViewInput(action: H.ViewActionDispatchT['action']): ViewInput | undefined {
  if (action instanceof H.ViewPointerT) {
    const { kind, x, y, buttons, wheelX, wheelY, modifiers } = action
    return { type: 'pointer', kind, x, y, buttons, wheelX, wheelY, modifiers }
  }
  if (action instanceof H.ViewKeyT) {
    const { kind, code, modifiers } = action
    return { type: 'key', kind, code, modifiers }
  }
  if (action instanceof H.ViewTextT) {
    return { type: 'text', text: typeof action.text === 'string' ? action.text : new TextDecoder().decode(action.text ?? undefined) }
  }
  if (action instanceof H.ViewGamepadT) {
    const { pad, kind, buttons, lx, ly, rx, ry, lt, rt } = action
    return { type: 'gamepad', pad, kind, buttons, lx, ly, rx, ry, lt, rt }
  }
  return undefined
}
