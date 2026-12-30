// The scripted demo, its controls and the bird pointing to each step.
import { useEffect, useRef, useState } from 'react'
import { app } from '../model/app'
import { guide, canvasBirdBox, perchScale, GuideAction, GuideBubble, GuideTour } from '../model/guide'
import { useObserve } from './useObserve'
import { prefs } from '../model/prefs'
import { ProjectSession } from '../model/session'
import { key } from '../model/documentValues'
import type { WorkflowTab } from '../model/workspace'
import { runAll } from './actions'
import { Button } from './controls'
import { PALETTE, useBird } from './home'
import { Icon } from './icons'
import { Markdown } from './markdown'
import { L } from '../i18n'

/** What the page lets the guide's buttons do (App sets it). */
export interface GuideWindowActions {
  openProject: (path: string) => void
  home: () => void
  newProject: () => void
}
let windowActions: GuideWindowActions | undefined
export function setGuideWindow(a: GuideWindowActions) {
  windowActions = a
}

/** A ring around what the guide points at: `data-guide` of the control. */
function GuideRings() {
  const h = guide.highlight
  if (!h) return null
  const sel = targetSelector(h)
  return <style>{`${sel} { outline: 2.5px solid ${PALETTE.rufous}; outline-offset: 4px; border-radius: 8px; animation: guide-ring 1.6s ease-in-out infinite; }`}</style>
}

/** Home has a floating bird. In the project it lives in the toolbar. */
export function GuideCorner({ session, tab }: { session?: ProjectSession; tab?: WorkflowTab }) {
  useObserve(guide, prefs)
  useEffect(() => { if (!session) guide.setContext() }, [session])
  if (!guide.available) return null
  const perform = makePerform(session, tab)
  return (
    <div className={session ? 'guide-corner project-guide' : 'guide-corner'}>
      {guide.open ? <GuidePanel session={session} perform={perform} />
        : !guide.away && (!session && guide.asksDemo ? <OfferBubble perform={perform} />
          : guide.bubble && <BubbleView bubble={guide.bubble} perform={perform} />)}
      {!session && <button type="button" className={`guide-avatar${prefs.tsugumiStill ? ' still' : ''}${guide.away ? ' away' : ''}`}
        data-guide-home="" title={L('デモガイド（{0}）', prefs.label('toggleGuide'))}
        aria-label={L('ガイドのツグミ')} aria-expanded={guide.open}
        onClick={() => guide.set('open', !guide.open)}>
        <GuideBird />
      </button>}
    </div>
  )
}

export function GuideNest() {
  useObserve(guide, prefs)
  if (!guide.available) return null
  return <button type="button" className="btn btn-borderless btn-icon guide-nest-button" data-guide="guide"
    title={L('デモガイド（{0}）', prefs.label('toggleGuide'))} aria-label={L('ガイドのツグミ')}
    aria-expanded={guide.open} onClick={() => guide.set('open', !guide.open)}>
    <span className={`guide-nest${prefs.tsugumiStill ? ' still' : ''}${guide.away ? ' away' : ''}`} data-guide-home="">
      <GuideBird />
    </span>
  </button>
}

function BubbleView({ bubble, perform }: { bubble: GuideBubble; perform: (a: GuideAction) => void }) {
  return (
    <div className="guide-speech material" role="dialog" aria-label={L('ツグミの吹き出し')}>
      <div className="row gap6">
        <span className="flex1">{bubble.say}</span>
        <Button kind="borderless" small iconOnly icon="xmark" help={L('閉じる（ツグミは元の場所に戻ります）')} onClick={() => guide.dismissBubble()} />
      </div>
      {bubble.text && bubble.text !== bubble.say && <button type="button" className="guide-more" onClick={() => guide.set('open', true)}>{L('詳細')}</button>}
      <Choices choices={bubble.choices} actions={bubble.actions} perform={perform} />
    </div>
  )
}

function Choices({ choices, actions, perform }: { choices: string[]; actions: GuideAction[]; perform: (a: GuideAction) => void }) {
  if (!choices.length && !actions.length) return null
  return (
    <div className="col gap6">
      {!!actions.length && (
        <div className="row gap6 wrap">
          {actions.map((a, i) => <Button key={i} small kind={i === 0 ? 'prominent' : 'bordered'} disabled={!actionEnabled(a, guide.contextSession)} onClick={() => perform(a)}>{a.label}</Button>)}
        </div>
      )}
      {!!choices.length && (
        <div className="row gap6 wrap">
          {choices.map((c) => <button key={c} type="button" className="guide-choice" onClick={() => guide.choose(c)}>{c}</button>)}
        </div>
      )}
    </div>
  )
}

/** A Draft's title without its " (Draft)": the question says it. */
const shortTitle = (t: string) => t.replace(L('（Draft）'), '').trim()

function OfferBubble({ perform }: { perform: (a: GuideAction) => void }) {
  const demos = app.status?.demos ?? []
  const fields = [...new Set(demos.flatMap((d) => (d.field ? [d.field] : [])))]
  const step = guide.offerStep
  const chip = (label: string, onClick: () => void) => <button key={label} type="button" className="guide-choice" onClick={onClick}>{label}</button>
  return (
    <div className="guide-speech material" role="dialog" aria-label={L('ツグミの吹き出し')}>
      {step.kind === 'start' && <>
        <span>{L('こんにちは、ツグミです。何をしてみますか？')}</span>
        <div className="row gap6 wrap">
          {chip(L('既にある Workflow を見る'), () => guide.setOfferStep({ kind: 'fields' }))}
          {chip(L('Draft を MCP で依頼する'), () => guide.setOfferStep({ kind: 'drafts' }))}
        </div>
        <div className="row gap8"><Button small onClick={() => { guide.answerDemoOffer(); guide.set('open', false) }}>{L('あとで')}</Button></div>
      </>}
      {step.kind === 'fields' && <>
        <span>{L('どんな分野に興味がありますか？')}</span>
        <div className="row gap6 wrap">{fields.map((f) => chip(f, () => guide.setOfferStep({ kind: 'field', field: f })))}</div>
        <DemoSearch placeholder={L('興味のあること（例: 画像処理）')} autoFocus onSend={(t) => guide.answerInterest(t)} />
        <div className="row gap8">
          <Button small onClick={() => perform({ kind: 'open_demo', label: '', demo: 'report' })}>{L('定番のデモを見る')}</Button>
          <Button small onClick={() => guide.setOfferStep({ kind: 'start' })}>{L('戻る')}</Button>
        </div>
      </>}
      {step.kind === 'field' && <>
        <span>{L('「{0}」のデモです。どれを見ますか？', step.field)}</span>
        <div className="row gap6 wrap">{demos.filter((d) => d.field === step.field).map((d) => chip(d.title, () => guide.pickDemo(d)))}</div>
        <div className="row gap8">
          <Button small onClick={() => guide.answerInterest(step.field)}>{L('おすすめを聞く')}</Button>
          <Button small onClick={() => guide.setOfferStep({ kind: 'fields' })}>{L('分野を選び直す')}</Button>
        </div>
      </>}
      {step.kind === 'drafts' && <>
        <span>{L('どの Draft を開きますか？ 実装は MCP クライアントから依頼できます。')}</span>
        <div className="row gap6 wrap">{demos.filter((d) => !d.field).map((d) => chip(shortTitle(d.title), () => guide.pickDemo(d)))}</div>
        <div className="row gap8"><Button small onClick={() => guide.setOfferStep({ kind: 'start' })}>{L('戻る')}</Button></div>
      </>}
    </div>
  )
}

/** The host matches these keywords against the bundled demos. */
function DemoSearch({ onSend, placeholder, autoFocus }: { onSend: (t: string) => void; placeholder: string; autoFocus?: boolean }) {
  const [text, setText] = useState('')
  const go = () => {
    const t = text.trim()
    if (!t) return
    setText('')
    onSend(t)
  }
  return (
    <form className="guide-demo-search" onSubmit={(e) => { e.preventDefault(); go() }}>
      <input className="field" value={text} placeholder={placeholder} aria-label={placeholder} autoFocus={autoFocus}
        onChange={(e) => setText(e.target.value)} onKeyDown={(e) => e.stopPropagation()} />
      <Button kind="borderless" small iconOnly icon="magnifyingglass" help={L('検索')} type="submit" disabled={!text.trim()} />
    </form>
  )
}

function actionEnabled(a: GuideAction, session?: ProjectSession): boolean {
  switch (a.kind) {
    case 'run': return !!session && session.connected && !session.runActive
    case 'stop': return !!session?.runActive
    case 'open_card': return !!session
    case 'home': return !session?.runActive
    default: return true
  }
}

/** The elements the guide points at with `h`: the run button is also
 *  "stop"; "card:<id>" is also that Card inside a Card in Card on the screen. */
function targetSelector(h: string): string {
  const t = h === 'stop' ? 'run' : h
  const sel = [`[data-guide="${CSS.escape(t)}"]`]
  if (t.startsWith('card:') && !t.slice(5).includes('/')) sel.push(`[data-guide^="card:"][data-guide$="/${CSS.escape(t.slice(5))}"]`)
  return sel.join(', ')
}

type Box = { left: number; top: number; width: number; height: number; flip: boolean; zoom?: number }
const BIRD = { w: 90, h: 64 }
const visible = (el: Element | null | undefined) => !!el && (el as HTMLElement).getClientRects().length > 0

/** The bird away from home, over the whole page: it flies to what Tsugumi
 *  points at, perches beside it with its bubble, and flies home when the
 *  bubble is closed. Without motion it appears there instead of flying. */
export function GuideFlyer() {
  useObserve(guide, prefs)
  const [box, setBox] = useState<Box>()
  const [arrived, setArrived] = useState(false)
  const [moving, setMoving] = useState(false)
  const bubbleRef = useRef<HTMLDivElement>(null)
  const working = guide.bubble ? undefined : guide.work
  const target = guide.bubble?.target ?? (working ? `card:${working.card}` : undefined)
  const still = prefs.tsugumiStill
  // Where the target and home are now (Cards move with the canvas).
  const [tick, setTick] = useState(0)
  useEffect(() => {
    if (!target?.startsWith('card:')) {
      const id = setInterval(() => setTick(n => n + 1), 250)
      return () => clearInterval(id)
    }
    let id = requestAnimationFrame(function frame() {
      setTick((n) => n + 1)
      id = requestAnimationFrame(frame)
    })
    return () => cancelAnimationFrame(id)
  }, [target])
  const homeBox = (): Box | undefined => {
    const el = [...document.querySelectorAll('[data-guide-home]')].find(visible)
    const r = el?.getBoundingClientRect()
    return r ? { left: r.left + r.width / 2 - BIRD.w / 2, top: r.bottom - 4 - BIRD.h, width: BIRD.w, height: BIRD.h, flip: true } : undefined
  }
  const scrolled = useRef<string>()
  const perchBox = (): Box | undefined => {
    if (!target) return undefined
    const el = [...document.querySelectorAll(targetSelector(target))].find(visible)
    // A demo card or a control out of view is brought into view once.
    if (el && !target.startsWith('card:') && scrolled.current !== target) {
      scrolled.current = target
      const r0 = el.getBoundingClientRect()
      if (r0.bottom < 0 || r0.top > window.innerHeight) el.scrollIntoView({ block: 'center', behavior: still ? 'auto' : 'smooth' })
    }
    const r = el?.getBoundingClientRect()
    if (!r || r.width === 0) return undefined
    const canvasZoom = el?.closest<HTMLElement>('[data-canvas-zoom]')?.dataset.canvasZoom
    if (canvasZoom !== undefined && target.startsWith('card:')) {
      return canvasBirdBox({ x: r.left, y: r.top }, Number(canvasZoom))
    }
    const right = r.right + 320 < window.innerWidth
    const x = Math.min(Math.max(right ? r.right + 18 : r.left - 18, 40), window.innerWidth - 40)
    const y = Math.min(Math.max(r.top + 10, 70), window.innerHeight - 10)
    const k = perchScale(el?.closest<HTMLElement>('[data-canvas-zoom]')?.dataset.canvasZoom)
    return { left: x - (BIRD.w * k) / 2, top: y - BIRD.h * k, width: BIRD.w * k, height: BIRD.h * k, flip: right }
  }
  // Where the user dragged the perched bird out of the way, for the target it stands by.
  const [nudge, setNudge] = useState<{ target: string; dx: number; dy: number }>()
  const [drag, setDrag] = useState<{ x0: number; y0: number; dx: number; dy: number }>()
  let perch = perchBox()
  if (perch && nudge && nudge.target === target) perch = { ...perch, left: perch.left + nudge.dx * (perch.zoom ?? 1), top: perch.top + nudge.dy * (perch.zoom ?? 1) }
  const home = !perch ? homeBox() : undefined
  const goal = perch ? 'perch' : 'home'
  const at = perch ?? home
  const canvasPerch = target?.startsWith('card:') ? perch : undefined
  const key = goal + (at ? `${Math.round(at.left)},${Math.round(at.top)}` : '')
  void tick
  useEffect(() => {
    const ms = still ? 0 : 900
    const setAway = (v: boolean) => { if (guide.away !== v) { guide.away = v; guide.changed() } }
    const flyTo = (to: Box, then: () => void) => {
      setMoving(true)
      // The next frame starts the flight from where the bird is.
      const frame = requestAnimationFrame(() => setBox(to))
      const t = setTimeout(() => { setMoving(false); then() }, ms)
      return () => { cancelAnimationFrame(frame); clearTimeout(t) }
    }
    if (goal === 'perch' && perch) {
      if (canvasPerch) {
        setBox(perch)
        setAway(true)
        setMoving(false)
        setArrived(true)
        return
      }
      if (!guide.away) {
        setBox(homeBox() ?? perch)
        setAway(true)
      }
      setArrived(false)
      return flyTo(perch, () => setArrived(true))
    }
    if (guide.away) {
      setArrived(false)
      const h = homeBox()
      if (!h) return
      return flyTo(h, () => setAway(false))
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [key])
  if (!guide.away || !box) return <GuideRings />
  const shownBox = canvasPerch ?? box
  const bw = bubbleRef.current?.offsetWidth ?? 300, bh = bubbleRef.current?.offsetHeight ?? 100
  const dx = drag?.dx ?? 0, dy = drag?.dy ?? 0
  const feetX = shownBox.left + shownBox.width / 2 + dx, feetY = shownBox.top + shownBox.height + dy
  let bx = shownBox.flip ? feetX - 30 : feetX - bw + 30
  let by = feetY + 12
  if (by + bh > window.innerHeight - 8) by = feetY - 70 - bh
  bx = Math.min(Math.max(bx, 8), window.innerWidth - bw - 8)
  by = Math.min(Math.max(by, 8), window.innerHeight - bh - 8)
  return (
    <div className="guide-flyer" aria-live="polite">
      <GuideRings />
      <div className={`guide-flying-bird${moving ? ' moving' : ''}${still ? ' still' : ''}${shownBox.flip ? ' left' : ''}${arrived ? ' draggable' : ''}`}
        style={{ left: shownBox.left + dx, top: shownBox.top + dy, width: shownBox.width, height: shownBox.height, transition: still || drag || canvasPerch ? 'none' : undefined }}
        aria-hidden title={arrived ? L('ドラッグで動かせます') : undefined}
        onPointerDown={(e) => {
          if (!arrived) return
          e.currentTarget.setPointerCapture(e.pointerId)
          setDrag({ x0: e.clientX, y0: e.clientY, dx: 0, dy: 0 })
        }}
        onPointerMove={(e) => { if (drag) setDrag({ ...drag, dx: e.clientX - drag.x0, dy: e.clientY - drag.y0 }) }}
        onPointerUp={() => {
          if (!drag || !target) { setDrag(undefined); return }
          const before = nudge?.target === target ? nudge : { dx: 0, dy: 0 }
          setNudge({ target, dx: before.dx + drag.dx / (shownBox.zoom ?? 1), dy: before.dy + drag.dy / (shownBox.zoom ?? 1) })
          setBox({ ...box, left: shownBox.left + drag.dx, top: shownBox.top + drag.dy })
          setDrag(undefined)
        }}>
        <GuideBird />
      </div>
      {arrived && goal === 'perch' && guide.bubble && !guide.open && (
        <div ref={bubbleRef} className="guide-flyer-bubble" style={{ left: bx, top: by }}>
          <BubbleView bubble={guide.bubble} perform={makePerform(guide.contextSession, guide.contextTab)} />
        </div>
      )}
      {arrived && goal === 'perch' && working && (
        <div className="guide-work-line material" style={{ ...(shownBox.flip ? { left: feetX - 10 } : { right: window.innerWidth - feetX - 10 }), top: feetY + 6, maxWidth: Math.min(220, (shownBox.flip ? window.innerWidth - feetX : feetX) + 2) }} aria-live="polite">{working.line}</div>
      )}
    </div>
  )
}

/** What a button of the guide does, with the app's own controls. */
function makePerform(session?: ProjectSession, tab?: WorkflowTab) {
  return (a: GuideAction) => {
    switch (a.kind) {
      case 'open_demo':
        void openDemo(a.demo ?? 'report')
        return
      case 'show_demos':
        guide.set('demosRequested', true)
        if (session) windowActions?.home()
        guide.actionFinished('show_demos', session?.dir)
        return
      case 'run':
        if (session && session.connected && !session.runActive) { runAll(session); guide.actionFinished('run_requested', session.dir) }
        return
      case 'stop':
        if (session?.runActive) void session.cancelRun().then(() => guide.actionFinished('stop_requested', session.dir))
        return
      case 'open_card': {
        if (!session || !a.card) return
        const scoped = key([...(tab?.scope ?? []), a.card])
        const k = session.instance(scoped) ? scoped : key([a.card])
        if (session.instance(k)) { app.openWindow(session, { kind: 'card', card: k }); guide.actionFinished('open_card', session.dir) }
        return
      }
      case 'open_settings':
        app.openWindow(undefined, { kind: 'appSettings' })
        guide.actionFinished('open_settings')
        return
      case 'new_project':
        windowActions?.newProject()
        guide.actionFinished('new_project_requested')
        return
      case 'home':
        windowActions?.home()
        guide.actionFinished('home')
    }
  }
}

async function openDemo(id: string) {
  const demo = app.status?.demos.find((d) => d.id === id) ?? app.status?.demos.find((d) => d.id === 'report')
  if (!demo) return
  try {
    const p = await app.copyDemo(demo.id)
    guide.startTour(demo, p)
    windowActions?.openProject(p)
    guide.actionFinished('open_demo', p)
  } catch (e) {
    guide.actionFinished('open_demo_failed')
    app.setError(e)
  }
}

/** The bird of the app icon, facing the page's content. */
export function GuideBird() {
  const art = useBird()
  return (
    <svg viewBox="130 270 680 470" aria-hidden className="guide-bird">
      {art && (
        <g transform="translate(940 0) scale(-1 1)">
          <g dangerouslySetInnerHTML={{ __html: art.bird }} />
          <g className="guide-wing" dangerouslySetInnerHTML={{ __html: art.wing }} />
        </g>
      )}
    </svg>
  )
}

function GuidePanel({ session, perform }: { session?: ProjectSession; perform: (a: GuideAction) => void }) {
  const bubble = guide.bubble
  return (
    <div className="guide-panel material" role="dialog" aria-label={L('デモガイド')}
      onKeyDown={(e) => { if (e.key === 'Escape') { e.stopPropagation(); guide.set('open', false) } }}>
      <div className="guide-head">
        <span className="headline">{L('デモガイド')}</span>
        <span className="spacer" />
        <Button kind="borderless" small iconOnly icon="xmark.circle.fill" help={L('閉じる')} onClick={() => guide.set('open', false)} />
      </div>
      {guide.tour && <TourBar tour={guide.tour} session={session} />}
      <div className="guide-scroll" aria-live="polite">
        {guide.status && <div className="guide-error selectable" role="alert">{guide.status}
          <Button small onClick={() => void guide.refresh()}>{L('再試行')}</Button>
        </div>}
        {bubble ? <>
          <Markdown text={bubble.text || bubble.say} className="callout" />
          <Choices choices={bubble.choices} actions={bubble.actions} perform={perform} />
        </> : session ? <Button onClick={() => { guide.set('open', false); void guide.choose('$demo') }}>{L('このプロジェクトのデモガイドを開始')}</Button>
          : <OfferBubble perform={perform} />}
      </div>
    </div>
  )
}

function TourBar({ tour, session }: { tour: GuideTour; session?: ProjectSession }) {
  const here = !!session && guide.same(tour.path, session)
  return (
    <div className="guide-tour">
      <Icon name="sparkles" />
      <span className="caption ellipsis">{here ? L('デモ「{0}」を案内中', tour.title) : L('デモ「{0}」の案内は中断中', tour.title)}</span>
      <span className="spacer" />
      {!here && (
        <Button small onClick={() => {
          const p = guide.resumeTour()
          if (p) windowActions?.openProject(p)
        }}>{L('続ける')}</Button>
      )}
      <Button small onClick={() => guide.endTour()}>{L('終える')}</Button>
    </div>
  )
}
