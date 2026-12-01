// Initial setup (the core binaries), Home (new, existing and recent
// projects) and Demos (opened as editable copies), the loading screen, and
// the Tsugumi art they share: the bird, still, and the low-poly teal ground.
import { useEffect, useState } from 'react'
import { api, Demo, projectsFolder } from '../api'
import { app } from '../model/app'
import { useObserve } from '../model/observable'
import { relativeAge } from '../model/format'
import { Button, Empty, showMenu, Sheet, TextField, Toggle } from './controls'
import { DemoThumbnailPlayer } from './demoPlayer'
import { Icon } from './icons'
import { guide } from '../model/guide'
import { GuideCorner } from './guide'
import { FolderPicker } from './sidebar'
import { guideBirdPolygons, PALETTE, SeededRandom, TsugumiBird } from './tsugumiArt'
import { L, language } from '../i18n'

// ---- Art ---------------------------------------------------------------------------

export { PALETTE }

const LOW_POLY = (() => {
  // The app's generator and seed, so the facets fall where they do there.
  const random = new SeededRandom(7)
  const rng = (lo: number, hi: number) => random.next(lo, hi)
  const cols = 7, rows = 5, w = 700, h = 500
  const pts: [number, number][][] = []
  for (let r = 0; r <= rows; r++) {
    pts.push(Array.from({ length: cols + 1 }, (_, c) => {
      const jx = c === 0 || c === cols ? 0 : rng(-0.35, 0.35)
      const jy = r === 0 || r === rows ? 0 : rng(-0.35, 0.35)
      return [((c + jx) * w) / cols, ((r + jy) * h) / rows] as [number, number]
    }))
  }
  const tris: { d: string; fill: string }[] = []
  for (let r = 0; r < rows; r++) {
    for (let c = 0; c < cols; c++) {
      const a = pts[r][c], b = pts[r][c + 1], cc = pts[r + 1][c], d = pts[r + 1][c + 1]
      for (const t of [[a, b, d], [a, d, cc]]) {
        const shade = rng(-0.05, 0.07)
        const d = `M${t.map((p) => p.join(',')).join('L')}Z`
        if (shade > 0) tris.push({ d, fill: `rgba(255,255,255,${shade.toFixed(3)})` })
        tris.push({ d, fill: `rgba(0,0,0,${(Math.max(0, -shade) + r * 0.02).toFixed(3)})` })
      }
    }
  }
  return tris
})()

/** The key visual's background: teal with faint facets. */
function LowPolyBackground({ className }: { className?: string }) {
  return (
    <svg className={`low-poly ${className ?? ''}`} viewBox="0 0 700 500" preserveAspectRatio="none" aria-hidden>
      <defs>
        <linearGradient id="tsugumi-teal" x1="0" y1="0" x2="1" y2="1">
          <stop offset="0" stopColor={PALETTE.tealTop} />
          <stop offset="1" stopColor={PALETTE.tealBottom} />
        </linearGradient>
      </defs>
      <rect width="700" height="500" fill="url(#tsugumi-teal)" />
      {LOW_POLY.map((t, i) => <path key={i} d={t.d} fill={t.fill} />)}
    </svg>
  )
}

/** The guide's bird (the in-app art, not the app icon), split into the bird and
 *  its wing (to flap around the shoulder, as the app's TsugumiBird does). */
let birdArt: { bird: string; wing: string } | undefined
export function useBird() {
  return (birdArt ??= guideBirdPolygons())
}

/** The bird standing still, facing right (Home and the loading screen; StillBird in TsugumiArt.swift). */
function StillBird() {
  const art = useBird()
  const B = TsugumiBird
  const w = B.beakTip - B.tailTip, h = B.feet.y - B.top
  return (
    <svg className="still-bird" viewBox={`${B.tailTip} ${B.top} ${w} ${h}`} style={{ aspectRatio: `${w} / ${h}` }} aria-hidden>
      <g dangerouslySetInnerHTML={{ __html: art.bird + art.wing }} />
    </svg>
  )
}

export interface LoadingContent {
  title: string
  message?: string
  fraction?: number
  detail?: string
  dirty?: boolean
}

/** The loading screen (TsugumiLoadingView.swift): the bird, still, over a
 *  progress bar and the stage it is at. */
export function TsugumiLoadingView({ content, onCancel }: { content: LoadingContent; onCancel?: () => void }) {
  const f = content.fraction === undefined ? undefined : Math.min(1, Math.max(0, content.fraction))
  return (
    <div className="loading-screen" role="status" aria-label={content.title} aria-valuetext={f !== undefined ? `${Math.floor(f * 100)}%` : content.message}>
      <StillBird />
      <div className="title3">{content.title}</div>
      {/* without a value the bar is indeterminate */}
      <progress className="loading-bar" value={f} max={1} />
      {content.message && <div className="callout secondary clamp3">{content.message}</div>}
      {content.detail && <div className="caption mono tertiary ellipsis">{content.detail}</div>}
      {content.dirty && <span className="label callout" style={{ color: PALETTE.rufous }}><Icon name="pencil.circle" />{L('未保存の変更があります（保持しています）')}</span>}
      {onCancel && <Button onClick={onCancel}>{L('キャンセル')}</Button>}
    </div>
  )
}

// ---- Setup -------------------------------------------------------------------------

/** Shown when the core binaries still need building on this host. */
export function SetupView() {
  useObserve(app)
  const s = app.status!.setup
  const step = (title: string, ok: boolean, detail: string) => (
    <div className="setup-step">
      <Icon name={ok ? 'checkmark.circle.fill' : 'circle.dotted'} size={20} style={{ color: ok ? 'var(--green)' : 'var(--secondary)' }} title={ok ? L('完了') : L('未完了')} />
      <div className="flex1">
        <b>{title}</b>
        <div className="callout secondary selectable">{detail}</div>
      </div>
    </div>
  )
  return (
    <div className="setup">
      <h1><Icon name="shippingbox" size={28} /> {L('Tsugumi の実行環境を準備します')}</h1>
      <div className="secondary">{L('Web UI では core（tsugumid）をこのホストで直接動かします（VM は使いません）。次の項目を確認してください。')}</div>
      <div className="groupbox">
        {step(L('Nix がインストールされている'), s.nix.ok, s.nix.ok ? L('/nix/store があります。Card の環境は Nix で作ります。') : L('https://nixos.org/download からインストールしてください（flakes を有効に）。'))}
        {step(L('core（tsugumid と tsugumi-worker）がビルドされている'), s.tsugumid.ok && s.worker.ok, `${s.tsugumid.path}\n${s.worker.path}`)}
      </div>
      <div className="caption secondary mono selectable">{L('手動でビルドする場合:')} cd {s.repo} &amp;&amp; nix develop --command bash -c 'cmake -S . -B build -G Ninja &amp;&amp; ninja -C build'</div>
      <div className="row gap8 center">
        <span className="spacer" />
        <Button onClick={() => void app.refresh()}>{L('再確認')}</Button>
      </div>
    </div>
  )
}

// ---- Home --------------------------------------------------------------------------

/** Home (new, existing and recent projects) and the demo list, entered from
 *  "Browse Demos" with a way back. Lists scroll; nothing is cut at the top. */
export function ProjectChooser({ onOpen }: { onOpen: (path: string) => void }) {
  useObserve(app)
  const [showDemos, setShowDemos] = useState(false)
  const [showNew, setShowNew] = useState(false)
  const [picking, setPicking] = useState(false)
  useEffect(() => {
    document.title = 'Tsugumi'
  }, [])
  useObserve(guide)
  useEffect(() => {
    if (guide.demosRequested) {
      setShowDemos(true)
      guide.set('demosRequested', false)
    }
  }, [guide.demosRequested])
  useEffect(() => {
    if (app.requestNewProject) {
      setShowNew(true)
      app.request('requestNewProject', false)
    }
  }, [app.requestNewProject])
  return (
    <div className="home-window">
      <HomeSidebar showDemos={showDemos} onToggleDemos={() => setShowDemos(!showDemos)} onNew={() => setShowNew(true)} onOpen={() => setPicking(true)} />
      <div className="home-main">
        {showDemos ? <Demos onOpen={onOpen} /> : <Recents onOpen={onOpen} />}
        {app.error && (
          <div className="error-bar">
            <span className="label selectable" style={{ color: 'var(--red)' }}><Icon name="exclamationmark.triangle.fill" />{app.error}</span>
            <span className="spacer" />
            <Button onClick={() => app.setError(undefined)}>{L('閉じる')}</Button>
          </div>
        )}
      </div>
      <GuideCorner screen={showDemos ? 'demos' : 'home'} />
      {showNew && <NewProjectSheet onClose={() => setShowNew(false)} onCreated={onOpen} />}
      {picking && <FolderPicker message={L('tsugumi.json を含むフォルダを選んでください')} requireProject onClose={() => setPicking(false)} onPick={(p) => { setPicking(false); onOpen(p) }} />}
    </div>
  )
}

/** The left column of home: the bird in the key visual's colours, the
 *  name, and the ways in. */
function HomeSidebar({ showDemos, onToggleDemos, onNew, onOpen }: { showDemos: boolean; onToggleDemos: () => void; onNew: () => void; onOpen: () => void }) {
  return (
    <div className="home-sidebar">
      <LowPolyBackground className="fill-abs" />
      <div className="home-sidebar-content">
        <StillBird />
        <div className="home-title">Tsugumi</div>
        <div className="col gap8 home-buttons">
          <Button kind="prominent" large icon="plus.square" guide="new_project" onClick={onNew}>{L('新規プロジェクト…')}</Button>
          <Button large icon="folder" guide="open_project" onClick={onOpen}>{L('既存のプロジェクトを開く…')}</Button>
          <button type="button" className="home-link" data-guide="demos" onClick={onToggleDemos}>
            <Icon name={showDemos ? 'clock' : 'sparkles'} />{showDemos ? L('最近のプロジェクト') : L('デモを見る')}
          </button>
        </div>
        <span className="spacer" />
        <Button kind="borderless" small icon="gearshape" className="home-settings" guide="settings" help={L('アプリ設定（⌘,）')} onClick={() => app.openWindow(undefined, { kind: 'appSettings' })}>{L('設定')}</Button>
      </div>
    </div>
  )
}

function Recents({ onOpen }: { onOpen: (path: string) => void }) {
  useObserve(app)
  const recents = app.status?.recents ?? []
  /** Choosing recent projects to take off the list (undefined: not choosing). */
  const [chosen, setChosen] = useState<Set<string>>()
  const [now, setNow] = useState(Date.now())
  useEffect(() => {
    const t = setInterval(() => setNow(Date.now()), 60_000)
    return () => clearInterval(t)
  }, [])
  const toggle = (p: string) => {
    if (!chosen) return
    const n = new Set(chosen)
    if (n.has(p)) n.delete(p)
    else n.add(p)
    setChosen(n)
  }
  return (
    <div className="home-pane">
      <div className="row center gap8 home-pane-head">
        <span className="headline">{L('最近のプロジェクト')}</span>
        <span className="spacer" />
        {chosen ? (
          <>
            <Toggle kind="checkbox" checked={recents.length > 0 && chosen.size === recents.length}
              onChange={(v) => setChosen(v ? new Set(recents.map((r) => r.path)) : new Set())} label={L('すべて選択')} />
            <Button disabled={!chosen.size} help={L('一覧から外すだけで、フォルダは削除しません')} onClick={() => {
              void app.forgetRecents(chosen)
              setChosen(undefined)
            }}>{L('一覧から削除')}</Button>
            <Button onClick={() => setChosen(undefined)}>{L('完了')}</Button>
          </>
        ) : recents.length > 0 && <Button help={L('一覧から外すプロジェクトを選ぶ')} onClick={() => setChosen(new Set())}>{L('編集')}</Button>}
      </div>
      {recents.length === 0 ? (
        <Empty title={L('最近開いたプロジェクトはありません')} icon="clock" description={L('新規作成するか、既存のフォルダを開いてください。')} />
      ) : (
        <div className="scroll">
          <div className="recents-list">
            {recents.map((p) => (
              <button key={p.path} type="button" className="recent-row" onClick={() => (chosen ? toggle(p.path) : onOpen(p.path))}
                onContextMenu={(e) => showMenu(e, [
                  { label: L('Finder で表示'), action: () => void api('/api/reveal', { path: p.path }).catch((er) => app.setError(er)) },
                  { label: L('一覧から削除'), action: () => void app.forgetRecents([p.path]) },
                ])}>
                {chosen && (
                  <Icon name={chosen.has(p.path) ? 'checkmark.square.fill' : 'square'} title={chosen.has(p.path) ? L('選択済み') : L('未選択')}
                    style={{ color: chosen.has(p.path) ? 'var(--accent)' : 'var(--secondary)' }} />
                )}
                <Icon name="square.stack.3d.up" className="secondary" />
                <div className="flex1 min0">
                  <div className="headline ellipsis">{p.name}</div>
                  <div className="caption secondary ellipsis-middle" title={p.path}>{p.path}</div>
                </div>
                <span className="caption secondary nowrap">{relativeAge(p.openedAt, now)}</span>
              </button>
            ))}
          </div>
        </div>
      )}
    </div>
  )
}

function Demos({ onOpen }: { onOpen: (path: string) => void }) {
  useObserve(app, guide)
  const [tag, setTag] = useState<string>()
  const [search, setSearch] = useState('')
  // Tsugumi points at a demo: it is shown, whatever the filter.
  useEffect(() => {
    if (!guide.highlight?.startsWith('demo:')) return
    setTag(undefined)
    setSearch('')
  }, [guide.highlight])
  const demos = app.status?.demos ?? []
  const q = search.toLowerCase()
  const shown = demos.filter((d) => (tag === undefined || d.tags.includes(tag)) &&
    (!q || d.title.toLowerCase().includes(q) || d.description.toLowerCase().includes(q) || d.tags.some((t) => t.toLowerCase().includes(q))))
  const tags = [...new Set(demos.flatMap((d) => d.tags))].sort()
  return (
    <div className="home-pane">
      <div className="row center gap8 home-pane-head">
        <span className="title2">{L('デモ')}</span>
        <span className="spacer" />
        <TextField value={search} onChange={setSearch} placeholder={L('探す')} style={{ maxWidth: 220 }} />
      </div>
      <div className="callout secondary">{L('デモは Documents/Tsugumi に編集可能なコピーとして開きます。同梱の元データは変更されません。')}</div>
      {/* Tags to narrow the list as demos grow. */}
      <div className="tag-row">
        <TagChip label={L('すべて')} selected={tag === undefined} onClick={() => setTag(undefined)} />
        {tags.map((t) => <TagChip key={t} label={t} selected={tag === t} onClick={() => setTag(tag === t ? undefined : t)} />)}
      </div>
      <div className="scroll flex1">
        {shown.length === 0 && <Empty title={demos.length === 0 ? L('デモが見つかりません') : L('条件に合うデモはありません')} icon="questionmark.folder" />}
        <div className="demo-grid">
          {shown.map((d) => (
            <DemoCard key={d.id} demo={d} onOpen={async () => {
              try {
                onOpen(await app.copyDemo(d.id))
              } catch (e) {
                app.setError(e)
              }
            }} />
          ))}
        </div>
      </div>
    </div>
  )
}

function TagChip({ label, selected, onClick }: { label: string; selected: boolean; onClick: () => void }) {
  return <button type="button" className={`tag-chip${selected ? ' selected' : ''}`} aria-pressed={selected} onClick={onClick}>{label}</button>
}

/** A demo with a thumbnail of its own Workflow: the demo player in its compact form. */
function DemoCard({ demo, onOpen }: { demo: Demo; onOpen: () => void }) {
  return (
    <div className="demo-card" data-guide={`demo:${demo.id}`}>
      <DemoThumbnailPlayer className="demo-thumb" data={`/player-data/${language()}-${demo.id}.json`} />
      <div className="headline">{demo.title}</div>
      <div className="callout secondary clamp3">{demo.description}</div>
      <div className="row gap4 wrap">{demo.tags.map((t) => <span key={t} className="demo-tag caption2">{t}</span>)}</div>
      <div className="row end"><Button kind="prominent" onClick={onOpen}>{L('コピーを開く')}</Button></div>
    </div>
  )
}

function NewProjectSheet({ onClose, onCreated }: { onClose: () => void; onCreated: (path: string) => void }) {
  const [name, setName] = useState('')
  const [start, setStart] = useState<string>()
  return (
    <Sheet onClose={onClose} width={380}>
      <form className="sheet-body" onSubmit={(e) => {
        e.preventDefault()
        const status = app.status
        void (status ? projectsFolder(status) : Promise.resolve('')).then(setStart)
      }}>
        <div className="title2">{L('新規プロジェクト')}</div>
        <TextField value={name} onChange={setName} placeholder={L('名前')} autoFocus />
        <div className="row end gap8">
          <Button onClick={onClose}>{L('キャンセル')}</Button>
          <Button kind="prominent" type="submit">{L('作成場所を選ぶ…')}</Button>
        </div>
      </form>
      {start !== undefined && <FolderPicker message={L('プロジェクトのフォルダを作成する場所を選んでください')} allowCreate initial={start || undefined} onClose={() => setStart(undefined)}
        onPick={async (parent) => {
          setStart(undefined)
          try {
            const p = await app.createProject(parent, name)
            onClose()
            onCreated(p)
          } catch (e) {
            app.setError(e)
            onClose()
          }
        }} />}
    </Sheet>
  )
}
