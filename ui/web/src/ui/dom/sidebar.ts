import { arr, get, str } from '../../../shared/json'
import { L } from '../../i18n'
import { canvasFor } from '../../model/canvas'
import { definitionIcon, KIND_LABEL } from '../../model/cardDefinition'
import { cardState } from '../../model/cardRunState'
import { type CardKey, key, path } from '../../model/documentValues'
import type { ProjectSession } from '../../model/session'
import type { Workspace, WorkflowTab } from '../../model/workspace'
import { DEFINITION_DRAG, EXTERNAL_DEFINITION_DRAG, EXTERNAL_DRAG, openWorkflowWindow } from '../actions'
import type { MenuItem } from '../menu'
import { stageDot } from './card'
import { attr, html, lineIcon } from './elements'
import { cardStateStage, colorVar, stageStatusTextColor } from './stage'

export function dropPoint(session: ProjectSession, tab: WorkflowTab) {
  const cam = session.cameras.get(key(tab.scope)) ?? { x: 40, y: 40, zoom: 1 }
  return { x: (240 - cam.x) / cam.zoom, y: (160 - cam.y) / cam.zoom }
}

type Menu = (event: MouseEvent, items: MenuItem[]) => void

function disclosure(expanded: boolean, name: string, toggle: () => void) {
  const button = html('button', 'disclosure-toggle')
  button.type = 'button'
  attr(button, 'aria-expanded', String(expanded))
  attr(button, 'aria-label', name)
  button.append(lineIcon(expanded ? 'chevron.down' : 'chevron.right', 9))
  button.onclick = e => { e.stopPropagation(); toggle() }
  return button
}

/** Keep the hierarchy, definition search and Card list independent of the
 *  editor dialogs. Run events only update the marks on existing rows. */
export function mountSidebar(root: HTMLElement, session: ProjectSession, tab: WorkflowTab,
  workspace: Workspace, menu: Menu, pick: () => void) {
  const section = (title: string) => {
    const el = html('div', 'sidebar-section')
    const header = html('div', 'sidebar-header', title)
    const body = html('div')
    el.append(header, body)
    root.append(el)
    return { header, body }
  }
  const scopes = section(L('Workflow 階層')).body
  const add = section(L('Card を追加'))
  const cards = section(L('表示中の Card')).body
  const find = html('input', 'field field-small')
  find.placeholder = L('検索')
  attr(find, 'aria-label', L('表示中の Card'))
  find.type = 'search'
  find.oninput = () => { drawCards(); rows.forEach(update => update()) }
  const findPad = html('div', 'sidebar-pad')
  findPad.append(find)
  const visible = html('div')
  cards.append(findPad, visible)
  const picker = html('button', 'btn btn-borderless btn-small btn-icon')
  picker.type = 'button'
  picker.title = L('他のプロジェクトを取り込む（externals にコピーして Card in Card として置きます）')
  attr(picker, 'aria-label', picker.title)
  picker.append(lineIcon('square.and.arrow.down.on.square', 12))
  picker.onclick = pick
  add.header.append(html('span', 'spacer'), picker)
  const search = html('input', 'field field-small')
  search.placeholder = L('検索')
  attr(search, 'aria-label', search.placeholder)
  const pad = html('div', 'sidebar-pad')
  pad.append(search)
  const definitions = html('div')
  add.body.append(pad, definitions)
  const collapsed = new Set<string>(), expanded = new Set<string>()
  const toggle = (ids: Set<string>, id: string) => ids.has(id) ? ids.delete(id) : ids.add(id)

  function drawScopes() {
    scopes.replaceChildren()
    const visit = (scope: string[]) => {
      const id = key(scope), name = session.scopeName(scope)
      const current = key(tab.scope) === id
      const children = session.childScopes(scope)
      const row = html('div', 'sidebar-row scope-row' + (current ? ' current' : ''))
      row.style.paddingLeft = (10 + scope.length * 14) + 'px'
      row.onclick = () => tab.enter(scope)
      row.oncontextmenu = e => menu(e, [
        { label: L('このタブで開く'), action: () => tab.enter(scope) },
        { label: L('新しいタブで開く'), action: () => workspace.openTab(scope) },
        { label: L('別ウインドウで開く'), action: () => openWorkflowWindow(session, scope) },
      ])
      const icon = lineIcon(scope.length ? 'square.stack.3d.up' : 'square.stack.3d.up.fill', 14)
      icon.style.color = current ? 'var(--accent)' : 'var(--secondary)'
      const title = html('span', 'ellipsis flex1', name)
      if (current) title.style.fontWeight = '600'
      row.append(children.length ? disclosure(!collapsed.has(id), name, () => {
        toggle(collapsed, id)
        drawScopes()
      }) : html('span', 'disclosure-toggle'), icon, title)
      if (current) row.append(html('span', 'caption2 secondary', L('表示中')))
      scopes.append(row)
      if (!collapsed.has(id)) children.forEach(visit)
    }
    visit([])
  }

  function drawDefinitions() {
    const q = search.value.toLowerCase()
    const has = (s: string) => s.toLowerCase().includes(q)
    const head = (id: string, name: string, icon: string) => {
      const open = !!q || expanded.has(id)
      const row = html('div', 'sidebar-row tree-head' + (id === 'unplaced' ? ' secondary callout' : ''))
      const change = () => { toggle(expanded, id); drawDefinitions() }
      row.onclick = change
      row.append(disclosure(open, name, change), lineIcon(icon, 14), html('span', 'ellipsis flex1', name))
      definitions.append(row)
      return open
    }
    const leaf = (icon: string, title: string, drag: string, help: string, place: () => void, id?: string) => {
      const row = html('div', 'sidebar-row def-row tree-leaf')
      row.title = help + L('（ダブルクリックまたは Canvas へドラッグ）')
      row.draggable = true
      row.ondragstart = e => {
        if (!e.dataTransfer) return
        e.dataTransfer.setData('text/plain', drag)
        e.dataTransfer.effectAllowed = 'copy'
      }
      row.ondblclick = () => { if (session.isEditable) place() }
      row.oncontextmenu = e => menu(e, id ? [
        { label: L('Canvas に配置'), action: place, disabled: !session.isEditable || !!tab.scope.length },
        { label: L('削除'), destructive: true, disabled: !session.isEditable, action: () => session.removeDefinition(id) },
      ] : [{ label: L('Canvas に追加'), action: place, disabled: !session.isEditable }])
      const mark = lineIcon(icon, 14)
      mark.classList.add('secondary')
      row.append(mark, html('span', 'ellipsis flex1', title))
      definitions.append(row)
    }
    definitions.replaceChildren()
    const prefixes = [...session.externals.keys()].filter(p => p.split('/').filter(Boolean).length === 2).sort()
    if (!prefixes.length) definitions.append(html('div', 'sidebar-note caption secondary',
      L('externals にプロジェクトがありません。取り込みボタンから他のプロジェクトを取り込めます。組み込みの Card は Canvas の右クリックか + から追加します。')))
    const at = () => dropPoint(session, tab)
    for (const prefix of prefixes) {
      const child = prefix.split('/')[1]
      const name = session.displayName(child)
      if (!head(prefix, name, 'shippingbox')) continue
      leaf(definitionIcon(session.definitions.get(child)), L('{0} 全体（Card in Card）', name), EXTERNAL_DRAG + prefix,
        L('このプロジェクト全体のコピーを Card in Card として置きます'), async () => {
          const k = await session.placeExternalCopy(prefix, tab.scope, at())
          if (k) tab.setSelection([k])
        })
      const defs = session.external(prefix)?.definitions
      if (!defs) continue
      for (const id of [...defs.keys()].sort()) {
        const title = session.displayName(key([child, id]))
        if (!has(name) && !has(id) && !has(title)) continue
        leaf(definitionIcon(defs.get(id)?.card), title, EXTERNAL_DEFINITION_DRAG + prefix + '\n' + id,
          L('定義をこのプロジェクトの definitions にコピーして Card を置きます'), async () => {
            const k = await session.placeDefinitionCopy(prefix, id, tab.scope, at())
            if (k) tab.setSelection([k])
          })
      }
    }
    const unplaced = session.unplacedDefinitions.filter(id => has(id) || has(session.displayName(id)))
    if (unplaced.length && head('unplaced', L('配置されていない定義'), 'tray')) {
      for (const id of unplaced) leaf(definitionIcon(session.definitions.get(id)), session.displayName(id),
        DEFINITION_DRAG + id, L('ダブルクリックまたは Canvas へドラッグして配置'), () => {
          if (session.isEditable && !tab.scope.length) tab.setSelection([session.placeDefinition(id, at())])
        }, id)
    }
  }
  search.oninput = drawDefinitions

  const rows: (() => void)[] = []
  function drawCards() {
    rows.length = 0
    visible.replaceChildren()
    const ungrouped = new Set(session.cards(tab.scope).flatMap(c => str(get(c, 'id')) ?? []))
    const query = find.value.trim().toLowerCase()
    if (query) for (const id of ungrouped) {
      if (!id.toLowerCase().includes(query) && !session.displayName(key([...tab.scope, id])).toLowerCase().includes(query)) ungrouped.delete(id)
    }
    if (!ungrouped.size) visible.append(html('div', 'sidebar-row secondary', L('Card はありません')))
    const groups = session.groups(tab.scope)
    const add = (id: string) => rows.push(cardRow(visible, session, tab, key([...tab.scope, id]), !!groups.length))
    for (const group of groups) {
      const members = (arr(group.get('cards')) ?? []).flatMap(m => str(m) ?? []).filter(id => ungrouped.delete(id))
      if (!members.length) continue
      const head = html('div', 'sidebar-row group-head caption headline secondary')
      head.append(lineIcon('rectangle.3.group', 12), str(group.get('name')) ?? L('グループ'))
      visible.append(head)
      members.forEach(add)
    }
    ungrouped.forEach(add)
  }

  let previous: unknown[] = []
  let frame: number | undefined
  function draw() {
    frame = undefined
    const structure = [session.project, session.layout, session.externals, session.resolution, tab.scope]
    if (structure.some((v, i) => v !== previous[i])) {
      if (previous[0] !== session.project || previous[2] !== session.externals) drawDefinitions()
      drawScopes()
      drawCards()
      previous = structure
    }
    if (picker.disabled === session.isEditable) picker.disabled = !session.isEditable
    for (const update of rows) update()
  }
  const schedule = () => { frame ??= requestAnimationFrame(draw) }
  const offSession = session.subscribe(schedule)
  const offTab = tab.subscribe(schedule)
  draw()
  return () => {
    offSession()
    offTab()
    if (frame !== undefined) cancelAnimationFrame(frame)
    root.replaceChildren()
  }
}

function cardRow(root: HTMLElement, session: ProjectSession, tab: WorkflowTab, k: CardKey, indent: boolean) {
  const row = html('div', 'sidebar-row')
  attr(row, 'role', 'option')
  if (indent) row.style.paddingLeft = '20px'
  const title = session.displayName(k), kind = session.kind(k)
  const icon = lineIcon(definitionIcon(session.cardDefinition(k)), 13)
  row.append(icon, html('span', 'ellipsis flex1', title))
  const errors = session.resolution.get(k)?.diagnostics.filter(d => d.error).length
  if (errors) {
    const mark = lineIcon('exclamationmark.triangle.fill', 14, L('問題 {0} 件', errors))
    mark.style.color = 'var(--yellow)'
    row.append(mark)
  }
  const mark = html('span', 'label')
  row.append(mark)
  if (kind === 'subgraph') {
    const open = html('button', 'btn btn-borderless btn-small', L('開く'))
    open.type = 'button'
    open.title = L('Card in Card の中を表示（読み取り専用。編集は externals のプロジェクトを単体で開いて行います）')
    open.onclick = e => { e.stopPropagation(); tab.enter(path(k)) }
    row.append(open)
  }
  row.onclick = e => {
    if (e.metaKey || e.ctrlKey || e.shiftKey) {
      const next = new Set(tab.selection)
      if (!next.delete(k)) next.add(k)
      tab.setSelection(next)
    } else {
      tab.setSelection([k])
      canvasFor(session, tab).reveal(k)
    }
  }
  root.append(row)
  let state: number | undefined, invocation: bigint | undefined, selected: boolean | undefined
  return () => {
    const st = session.cardStates.get(k)
    const active = tab.selection.has(k)
    if (active !== selected) {
      selected = active
      row.classList.toggle('selected', selected)
      icon.classList.toggle('secondary', !selected)
      attr(row, 'aria-selected', String(selected))
    }
    if (state === st?.state && invocation === st?.invocation && row.hasAttribute('aria-label')) return
    state = st?.state
    invocation = st?.invocation
    const cs = st && cardState(st.state)
    attr(row, 'aria-label', L('{0}, {1}, {2}', title, KIND_LABEL[kind], cs?.label ?? L('未実行')))
    mark.replaceChildren()
    mark.style.display = st ? '' : 'none'
    if (!st || !cs) return
    mark.title = L('{0}（実行 #{1}）', cs.label, st.invocation)
    const look = cardStateStage(st.state)
    if (look) {
      const symbol = html('span', 'status-symbol')
      attr(symbol, 'role', 'img')
      attr(symbol, 'aria-label', cs.label)
      symbol.append(stageDot(look.status, look.waiting, 10))
      mark.append(symbol)
    } else {
      const image = lineIcon(cs.icon, 10, cs.label)
      image.style.color = colorVar(cs.color)
      mark.append(image)
    }
    if (st.invocation > 0n) {
      const n = html('span', 'caption2 mono-digits secondary', '#' + st.invocation)
      n.style.color = stageStatusTextColor(look?.status) ?? ''
      mark.append(n)
    }
  }
}
