// A checkpoint's settings: the notification's title and text, and its sound,
// chosen by name from the presets and the sound files in the project's sounds/.
import { useState } from 'react'
import { clone, get, isObj, obj, str, type JObj } from '../../shared/json'
import type { CardEditorModel } from '../model/cardEditor'
import { playSound, searchSounds, soundLabel } from '../model/checkpoints'
import type { Diagnostic } from '../model/documentValues'
import { D } from '../wire/rpc'
import { Button, Row, Section, TextField } from './controls'
import { Icon } from './icons'
import { L } from '../i18n'

/** The warnings the core gives a checkpoint, in the page's words. */
export function checkpointWarnings(diagnostics: Diagnostic[]): string[] {
  return diagnostics.flatMap((d) => {
    const subject = d.message.split(': ')[0]
    if (d.code === D.DiagnosticCode.checkpoint_field) return [L('{0}: 入力にこのフィールドがありません（空になります）', subject)]
    if (d.code === D.DiagnosticCode.checkpoint_sound) return [L('{0}: プロジェクトの sounds/ にこの音のファイルがありません', subject)]
    return []
  })
}

export function CheckpointSettings({ model }: { model: CardEditorModel }) {
  const session = model.session
  const notice = get(model.definition, 'notification')
  const field = (name: string) => str(get(notice, name)) ?? ''
  const set = (name: string, value: string) => {
    const next: JObj = isObj(notice) ? clone(notice) as JObj : obj()
    next.set(name, value)
    model.setSetting('notification', next)
  }
  const warnings = checkpointWarnings(session.diagnostics.filter((d) => d.card?.join('/') === model.cardKey))
  return (
    <Section title={L('通知')} footer={L('${input} で届いた値の全体を、${input.loss} や ${input.metrics.loss} でそのフィールドを書けます。保存すると、入力にないフィールドを知らせます。')}>
      <Row label={L('タイトル')}>
        <TextField value={field('title')} placeholder={session.displayName(model.cardKey)} onChange={(v) => set('title', v)} />
      </Row>
      <Row label={L('本文')}>
        <TextField value={field('body')} multiline rows={3} mono placeholder={L('例: loss ${input.loss}')} style={{ width: '100%' }}
          onChange={(v) => set('body', v)} />
      </Row>
      {warnings.map((w) => <Row key={w}><span className="caption" role="alert"><Icon name="exclamationmark.triangle" /> {w}</span></Row>)}
      <Row label={L('音')}>
        <SoundPicker value={field('sound')} files={session.sourcePaths} onChange={(v) => set('sound', v)}
          play={(sound) => void playSound(sound, (p) => session.readSource(p))} />
      </Row>
    </Section>
  )
}

/** Type to narrow the sounds by name; each has a preview button. */
export function SoundPicker({ value, files, onChange, play }: {
  value: string; files: Iterable<string>; onChange: (sound: string) => void; play: (sound: string) => void
}) {
  const [query, setQuery] = useState('')
  const found = searchSounds(query, files)
  return (
    <div className="col gap6 sound-picker">
      <div className="row gap6">
        <span className="flex1 ellipsis">{soundLabel(value)}</span>
        <Button small iconOnly icon="play.fill" disabled={!value} help={L('試聴')} onClick={() => play(value)} />
      </div>
      <TextField small value={query} placeholder={L('名前で探す')} onChange={setQuery} />
      <div className="sound-list" role="listbox" aria-label={L('音')}>
        {found.map((choice) => (
          <div key={choice.kind + choice.value} className={'row gap6 sound-choice' + (choice.value === value ? ' selected' : '')}
            role="option" aria-selected={choice.value === value}>
            <button type="button" className="flex1 ellipsis sound-choice-name" onClick={() => onChange(choice.value)}>
              {choice.label}{choice.kind === 'project' && <span className="secondary caption"> · {L('プロジェクト')}</span>}
            </button>
            {choice.kind !== 'none' && <Button small iconOnly kind="borderless" icon="play.fill" help={L('試聴')} onClick={() => play(choice.value)} />}
          </div>
        ))}
        {!found.length && <span className="caption secondary">{L('見つかりません')}</span>}
      </div>
    </div>
  )
}
