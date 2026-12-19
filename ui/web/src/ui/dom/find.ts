import { L } from '../../i18n'
import type { CanvasController } from '../../model/canvas'
import { definitionIcon, KIND_LABEL } from '../../model/cardDefinition'
import type { CardKey } from '../../model/documentValues'
import type { ProjectSession } from '../../model/session'
import type { WorkflowTab } from '../../model/workspace'
import { html, lineIcon } from './elements'

/** Retain the input and its composition across canvas updates. */
export function cardSearch(root: HTMLElement, session: ProjectSession, tab: WorkflowTab, cv: CanvasController) {
  const el = html('div', 'cv-find material')
  const row = html('div', 'row center gap6')
  const input = html('input', 'cv-find-field')
  input.placeholder = L('Card を検索（名前・説明）')
  input.setAttribute('aria-label', input.placeholder)
  input.spellcheck = false
  const cancel = html('button', 'cv-icon-button secondary')
  cancel.type = 'button'
  cancel.setAttribute('aria-label', L('閉じる'))
  cancel.append(lineIcon('xmark.circle.fill', 14))
  row.append(lineIcon('magnifyingglass', 14), input, cancel)
  el.append(row)
  const results = html('div', 'cv-find-results')
  el.append(results)
  let request = -1, query: string | undefined, first: CardKey | undefined
  const close = () => {
    cv.set('findText', undefined)
    root.focus({ preventScroll: true })
  }
  const pick = (k: CardKey) => {
    tab.setSelection([k])
    close()
    cv.reveal(k)
  }
  cancel.onclick = close
  el.onpointerdown = el.ondblclick = e => e.stopPropagation()
  input.onkeydown = e => {
    e.stopPropagation()
    if (e.isComposing) return
    if (e.key === 'Escape') close()
    if (e.key === 'Enter' && first) pick(first)
  }
  const update = (keys: CardKey[], refresh: boolean) => {
    if (cv.findText === undefined) {
      if (el.parentNode) {
        el.remove()
        results.replaceChildren()
        query = first = undefined
      }
      return
    }
    const focus = !el.parentNode || request !== cv.findRequest
    if (!el.parentNode) root.append(el)
    if (input.value !== cv.findText) input.value = cv.findText
    if (focus) {
      input.focus({ preventScroll: true })
      request = cv.findRequest
    }
    const q = input.value.trim().toLowerCase()
    if (!refresh && query === q) return
    query = q
    first = undefined
    results.replaceChildren()
    if (!q) return
    for (const k of keys) {
      const name = session.displayName(k)
      if (!name.toLowerCase().includes(q) && !k.toLowerCase().includes(q)
          && !session.cardDescription(k)?.toLowerCase().includes(q)) continue
      first ??= k
      const button = html('button', 'cv-find-item')
      button.type = 'button'
      button.append(lineIcon(definitionIcon(session.cardDefinition(k)), 14),
        html('span', 'flex1 cv-ellipsis', name), html('span', 'caption secondary', KIND_LABEL[session.kind(k)]))
      button.onclick = () => pick(k)
      results.append(button)
      if (results.childElementCount === 8) break
    }
    if (!first) results.append(html('div', 'caption secondary', L('見つかりません')))
  }
  return { el, update, input }
}
