// The Source category of the Card settings window: the definition's files,
// their editor, formatting, and the Card's generated SDK.
import { ReactNode, useEffect, useState } from 'react'
import * as H from '../../shared/gen/tsugumi/host'
import { hostCall } from '../wire/host'
import { useObserve } from '../model/observable'
import { prefs } from '../model/prefs'
import { path } from '../model/documentValues'
import type { CardEditorModel } from '../model/cardEditor'
import { D, R, RPCFailure, s, sOpt, rpcErrorText } from '../wire/rpc'
import { Button, Empty, HSplit, Prompt, showMenu, Spinner } from './controls'
import { CodeEditor, EditorMarker } from './editor'
import { Icon } from './icons'
import { L } from '../i18n'

interface FileNode {
  name: string
  path: string
  children?: FileNode[]
}

function fileIcon(name: string): string {
  switch (name.split('.').pop()) {
    case 'py': return 'chevron.left.forwardslash.chevron.right'
    case 'cc': case 'hh': case 'cpp': case 'hpp': case 'h': return 'curlybraces'
    case 'nix': return 'snowflake'
    case 'fbs': return 'tablecells'
    case 'json': return 'doc.badge.gearshape'
    case 'sh': return 'terminal'
    default: return 'doc.text'
  }
}

function fileTree(rel: string[], base: string): FileNode[] {
  const dirs = new Map<string, string[]>()
  const leaves: string[] = []
  for (const r of rel) {
    const i = r.indexOf('/')
    if (i >= 0) dirs.set(r.slice(0, i), [...(dirs.get(r.slice(0, i)) ?? []), r.slice(i + 1)])
    else leaves.push(r)
  }
  return [
    ...[...dirs.keys()].sort().map((d) => ({ name: d, path: base + d + '/', children: fileTree(dirs.get(d)!, base + d + '/') })),
    ...leaves.sort().map((l) => ({ name: l, path: base + l })),
  ]
}

const READ_ONLY_WHY = L('Card のビルドが生成したファイルです（手で編集しません）')

/** A short "RO" mark for files that are not edited here; hover tells why. */
function ReadOnlyMark({ why }: { why: string }) {
  return <span className="ro-mark" title={why} aria-label={L('読み取り専用')}>RO</span>
}

function FileRow({ name, icon, depth, folder, selected, edited, readOnly, onClick, onContextMenu, help }: {
  name: string; icon: string; depth: number; folder?: boolean; selected: boolean; edited?: boolean; readOnly?: boolean
  onClick: () => void; onContextMenu?: (e: React.MouseEvent) => void; help?: string
}) {
  return (
    <div role="button" tabIndex={-1} aria-pressed={selected} className={`ft-row${selected ? ' selected' : ''}`} style={{ paddingLeft: 8 + depth * 14 }}
      onClick={onClick} onContextMenu={onContextMenu} title={help}>
      <span className="ft-chevron">{folder !== undefined && <Icon name={folder ? 'chevron.down' : 'chevron.right'} size={9} />}</span>
      <Icon name={icon} style={{ color: folder !== undefined ? 'var(--accent)' : 'var(--secondary)' }} />
      <span className="ellipsis flex1">{name}</span>
      {readOnly && <ReadOnlyMark why={READ_ONLY_WHY} />}
      {edited && <span className="edited-dot" />}
    </div>
  )
}

const SDK = 'sdk:'

const SDK_LOG = SDK + '/log'

/** What the last "build SDK" returned: the files of share/tsugumi/api/ by
 *  their shown name, or the build failure and its log. Held only while the
 *  editor is open. */
type SdkState = { building: boolean, files?: { id: string, name: string, text: string }[], failure?: string, log?: string, truncated?: boolean }

export function sdkBuild(result: R.EvaluateNixResultT): SdkState {
  if (result.failure) return { building: false, failure: sOpt(result.failure.diagnostic) ?? D.FailureKind[result.failure.kind], log: sOpt(result.log) }
  const directory = 'share/tsugumi/api/'
  const decoder = new TextDecoder()
  const files = result.files.flatMap(file => {
    const fullPath = s(file.path)
    if (!fullPath.startsWith(directory)) return []
    const name = fullPath.slice(directory.length)
    return [{ id: SDK + name, name, text: decoder.decode(Uint8Array.from(file.content)) }]
  })
  return { building: false, files, truncated: result.truncated }
}

/** File tree, tabs and editor for a definition's sources, `_outputs.fbs` and
 *  `default.nix`, with formatting, errors in place and the Card's generated
 *  API (the "SDK" section: what the builder placed under share/tsugumi/api/).
 *  The open files, the shown one and the expanded folders live on the model,
 *  so switching categories or applying keeps them. */
export function SourceCategory({ model }: { model: CardEditorModel }) {
  useObserve(model, prefs)
  const session = model.session
  const prefix = session.definitionDir(model.cardKey) ?? ''
  const files = model.files
  const [showNew, setShowNew] = useState(false)
  const [renaming, setRenaming] = useState<string>()
  const [formatting, setFormatting] = useState(false)
  const [formatMessage, setFormatMessage] = useState<string>()
  const [formatMarkers, setFormatMarkers] = useState<EditorMarker[]>([])
  const [sdk, setSdk] = useState<SdkState>({ building: false })
  const shown = model.shownFile

  useEffect(() => {
    if (shown === undefined) {
      const f = files[0]
      if (f) model.openFile(f)
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [])

  // Reads the shown file (again after a reload).
  useEffect(() => {
    setFormatMarkers([])
    setFormatMessage(undefined)
    if (shown && !shown.startsWith(SDK) && model.files.includes(shown)) void model.text(shown).catch(() => {})
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [shown, model.generation])

  // Build the saved Card's API derivation with the current wiring.
  const buildSdk = async () => {
    const rpc = session.rpc
    if (!rpc || sdk.building) return
    setSdk({ building: true })
    try {
      const result = await rpc.evaluateNix(path(model.cardKey), '(import ./. { inherit params inputs; }).api or null', { build: true, atRev: session.rev })
      setSdk(sdkBuild(result))
    } catch (e) {
      setSdk({ building: false, failure: rpcErrorText(e) })
    }
  }

  const canFormat = (p: string) => /[^/]\.(json|nix)$/.test(p)

  const format = async (p: string) => {
    const rpc = session.rpc
    const source = model.loadedText(p)
    if (!rpc || !canFormat(p) || source === undefined || formatting) return
    setFormatting(true)
    try {
      const r = await hostCall<H.FileFormatResultT>(H.RequestPayload.FileFormatRequest,
        new H.FileFormatRequestT(p, source), H.ReplyPayload.FileFormatResult)
      if (!r.diagnostics.length) {
        model.setText(p, s(r.text))
        setFormatMessage(L('整形しました'))
        setFormatMarkers([])
      } else {
        setFormatMarkers(r.diagnostics.map((d) => ({ offset: d.offset ?? 0n, message: s(d.message) })))
        setFormatMessage(L('構文エラーがあります（テキストは変更していません）'))
      }
    } catch (e) {
      setFormatMessage(e instanceof RPCFailure && e.kind === D.FailureKind.unsupported ? e.diagnostic ?? L('この形式の整形には対応していません') : rpcErrorText(e))
    }
    setFormatting(false)
  }

  const menu = (e: React.MouseEvent, n: FileNode) => showMenu(e, [
    { label: L('開く'), action: () => model.openFile(n.path) },
    { label: L('名前を変更…'), action: () => setRenaming(n.path) },
    { label: L('削除'), destructive: true, action: () => { model.removeFile(n.path); model.closeFile(n.path) } },
  ])

  const tree = (nodes: FileNode[], depth: number): ReactNode[] => nodes.flatMap((n) => {
    if (n.children) {
      const expanded = !model.collapsedFolders.has(n.path)
      return [
        <FileRow key={n.path} name={n.name} icon={expanded ? 'folder.fill' : 'folder'} depth={depth} folder={expanded} selected={false}
          onClick={() => model.update((m) => { if (expanded) m.collapsedFolders.add(n.path); else m.collapsedFolders.delete(n.path) })} />,
        ...(expanded ? tree(n.children, depth + 1) : []),
      ]
    }
    return [
      <FileRow key={n.path} name={n.name} icon={fileIcon(n.name)} depth={depth} selected={shown === n.path} edited={model.isEdited(n.path)}
        onClick={() => model.openFile(n.path)} onContextMenu={(e) => menu(e, n)} help={n.path} />,
    ]
  })

  const sdkName = (f: string) => f === SDK_LOG ? L('ビルドログ') : sdk.files?.find((file) => file.id === f)?.name ?? f.split('/').pop() ?? f
  const displayName = (f: string) => (f.startsWith(SDK) ? sdkName(f) : f).split('/').pop() ?? f

  const header = (p: string, generatedFile: boolean) => {
    const rel = generatedFile ? sdkName(p) : p.slice(prefix.length)
    const parts = rel.split('/')
    return (
      <div className="src-head">
        <Icon name={generatedFile ? 'lock.doc' : fileIcon(p)} className="secondary" />
        <span className="callout mono headline">{parts[parts.length - 1] ?? rel}</span>
        <span className="caption secondary row center gap4 ellipsis">
          {model.definitionId}
          {parts.slice(0, -1).map((x, i) => <span key={i} className="row center gap4"><Icon name="chevron.right" size={8} />{x}</span>)}
        </span>
        {generatedFile && <ReadOnlyMark why={READ_ONLY_WHY} />}
        {model.created.has(p) ? <span className="caption2" style={{ color: 'var(--orange)' }}>{L('新規')}</span>
          : model.isEdited(p) ? <span className="caption2" style={{ color: 'var(--orange)' }}>{L('未適用')}</span> : null}
        <span className="spacer" />
        {formatMessage && <span className="caption secondary ellipsis">{formatMessage}</span>}
        {!generatedFile && canFormat(p) && (
          <Button small disabled={formatting || model.loadedText(p) === undefined} help={L('ソースコードを整形（{0}）', prefs.label('formatSource'))}
            onClick={() => void format(p)}>{L('整形')}</Button>
        )}
      </div>
    )
  }

  let pane: ReactNode
  if (shown?.startsWith(SDK)) {
    const text = shown === SDK_LOG ? sdk.log : sdk.files?.find((file) => file.id === shown)?.text
    pane = (
      <>
        {header(shown, true)}
        {text !== undefined ? (
          <CodeEditor text={text} language={shown === SDK_LOG ? undefined : shown.split('.').pop()} editable={false} documentId={shown} className="src-editor" />
        ) : (
          <Empty title={L('SDK をビルドすると表示されます')} icon="doc.text" />
        )}
      </>
    )
  } else if (shown && model.files.includes(shown)) {
    const markers = [
      ...(session.resolution.get(model.cardKey)?.diagnostics ?? []).filter((d) => d.path === shown).map((d) => ({ offset: d.offset ?? 0n, message: d.message })),
      ...formatMarkers,
    ]
    const text = model.loadedText(shown)
    const load = model.loads.get(shown)
    pane = (
      <>
        {header(shown, false)}
        {text !== undefined ? (
          <CodeEditor text={text} language={shown.split('.').pop()} markers={markers} documentId={shown} revealLine={model.sourceLine} className="src-editor"
            onChange={(t) => {
              model.setText(shown, t)
              if (formatMarkers.length) setFormatMarkers([])
            }} />
        ) : load?.state === 'failed' ? (
          // Never an editable empty file: the content is unknown.
          <Empty title={L('ファイルを読み込めませんでした')} icon="exclamationmark.triangle" description={<span className="wrap-pre">{L('内容が不明なため、編集・名前変更・保存はできません。\n{0}', load.error)}</span>}>
            <Button onClick={() => void model.text(shown).catch(() => {})}>{L('再試行')}</Button>
          </Empty>
        ) : (
          <div className="center-fill col gap8"><Spinner /><span className="secondary">{L('読み込んでいます…')}</span></div>
        )}
        {markers.length > 0 && (
          <div className="src-markers">
            {markers.map((m, i) => <span key={i} className="label caption selectable" style={{ color: 'var(--red)' }}><Icon name="xmark.octagon" />{m.message}</span>)}
          </div>
        )}
      </>
    )
  } else {
    pane = <Empty title={L('ファイルを選んでください')} icon="doc.text" />
  }

  const editor = (
    <div key="editor" className="src-pane" onKeyDown={(e) => {
      if (e.nativeEvent.isComposing || !shown || shown.startsWith(SDK) || !canFormat(shown)) return
      if (prefs.action(e.nativeEvent, false) === 'formatSource') {
        e.preventDefault()
        e.stopPropagation()
        void format(shown)
      }
    }}>
      {model.openFiles.length > 1 && (
        <div className="src-tabs" role="tablist">
          {model.openFiles.map((f) => (
            <div key={f} role="tab" aria-selected={shown === f} className={`src-tab${shown === f ? ' shown' : ''}`} title={f} onClick={() => model.openFile(f)}>
              <Icon name={f.startsWith(SDK) ? 'lock.doc' : fileIcon(f)} size={11} />
              <span className="caption ellipsis">{displayName(f)}</span>
              {model.isEdited(f) && <span className="edited-dot" title={L('未適用の変更')} />}
              <button type="button" className="src-tab-close" title={L('タブを閉じる（内容は保持されます）')} aria-label={L('タブを閉じる')}
                onClick={(e) => { e.stopPropagation(); model.closeFile(f) }}>
                <Icon name="xmark" size={8} />
              </button>
            </div>
          ))}
        </div>
      )}
      {pane}
    </div>
  )

  return (
    <div className="src-view">
      <HSplit sizes={[220, null]} min={[170, 320]} storageKey="tsugumi.sourceSplit">
          {[
            <div key="files" className="src-files">
              <div className="scroll flex1 src-tree">
                {tree(fileTree(files.map((f) => f.slice(prefix.length)), prefix), 0)}
                {model.kind === 'code' && (
                  <>
                    <div className="src-section caption row center gap4">
                      <span className="spacer">{L('SDK')}</span>
                      <Button small disabled={sdk.building || !session.rpc} onClick={() => void buildSdk()}
                        help={L('保存済みの定義と現在の接続で SDK をビルドし、share/tsugumi/api/ のファイルを表示します')}>
                        {sdk.building ? L('ビルドしています…') : L('SDK をビルド')}
                      </Button>
                    </div>
                    {sdk.failure !== undefined && (
                      <>
                        <div className="caption selectable pad6 wrap-pre" style={{ color: 'var(--red)' }}>{L('ビルドできませんでした: {0}', sdk.failure)}</div>
                        {sdk.log && (
                          <FileRow name={L('ビルドログ')} icon="doc.text" depth={0} selected={shown === SDK_LOG} readOnly onClick={() => model.openFile(SDK_LOG)} />
                        )}
                      </>
                    )}
                    {sdk.truncated && <div className="caption pad6">{L('出力の上限に達したため、一部のファイルのみ表示しています')}</div>}
                    {sdk.files?.length === 0 && (
                      <div className="caption pad6">{L('ビルドで生成された SDK ファイルはありません')}</div>
                    )}
                    {sdk.files?.map((file) => (
                      <FileRow key={file.id} name={file.name} icon="lock.doc" depth={0} selected={shown === file.id} readOnly help={file.name} onClick={() => model.openFile(file.id)} />
                    ))}
                  </>
                )}
              </div>
              <div className="row gap4 pad6 border-top">
                <Button kind="borderless" iconOnly icon="plus" help={L('ファイルを作成')} onClick={() => setShowNew(true)} />
                <Button kind="borderless" iconOnly icon="minus" help={L('表示中のファイルを削除')} disabled={!shown || shown.startsWith(SDK)}
                  onClick={() => { if (shown && !shown.startsWith(SDK)) { model.removeFile(shown); model.closeFile(shown) } }} />
              </div>
            </div>,
            editor,
          ]}
        </HSplit>
      {showNew && <Prompt title={L('ファイルを作成')} initial="src/" placeholder={L('パス（例: src/util.py）')} confirm={L('作成')} onCancel={() => setShowNew(false)}
        onConfirm={(v) => { model.createFile(v); model.openFile(prefix + v) }} />}
      {renaming && <Prompt title={L('名前を変更')} initial={renaming.slice(prefix.length)} placeholder={L('新しいパス')} confirm={L('変更')} onCancel={() => setRenaming(undefined)}
        onConfirm={(v) => {
          const from = renaming
          void model.rename(from, v).then((ok) => {
            if (!ok) return
            model.closeFile(from)
            model.openFile(prefix + v)
          })
        }} />}
    </div>
  )
}
