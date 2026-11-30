// Checkpoints: the notifications the core sends when a run reaches a
// checkpoint Card, the sounds they name, and how the page presents them. The
// core has already expanded the text; the page only shows it.
import { L } from '../i18n'
import { type CardKey, key } from './documentValues'
import { R, s, segs } from '../wire/rpc'

/** A checkpoint a run reached, as the core recorded it. */
export interface Checkpoint {
  run: string
  card: CardKey
  invocation: bigint
  /** Core clock, ms since 1970. */
  reachedAt: number
  title: string
  body: string
  /** "", a preset sound name or a project-relative path under sounds/. */
  sound: string
}

export function checkpointOf(run: string, c: R.CheckpointReachedT): Checkpoint {
  return {
    run, card: key(segs(c.card)), invocation: c.invocation, reachedAt: Number(c.reachedAt),
    title: s(c.title), body: s(c.body), sound: s(c.sound),
  }
}

/** The sounds every UI ships (ui/shared/sounds), in the order offered. */
export const PRESET_SOUNDS: { id: string; label: string }[] = [
  { id: 'dekita', label: L('できた') },
  { id: 'kirari', label: L('きらり') },
  { id: 'pokon', label: L('ぽこん') },
  { id: 'fuwari', label: L('ふわり') },
  { id: 'tonton', label: L('とんとん') },
]
export const DEFAULT_SOUND = 'dekita'
/** Sound files of the project the page can play (the core accepts the same). */
export const SOUND_EXTENSIONS = ['wav', 'aif', 'aiff', 'caf', 'mp3', 'm4a']

export const isPresetSound = (sound: string) => PRESET_SOUNDS.some((p) => p.id === sound)
export const isSoundFile = (path: string) => SOUND_EXTENSIONS.includes(path.split('.').pop()?.toLowerCase() ?? '')
/** A project's own sounds live in its sounds/ folder and are named by their
 *  project-relative path ("sounds/bell.wav"); files elsewhere are not sounds. */
export const SOUNDS_FOLDER = 'sounds/'
export const isProjectSound = (path: string) => path.startsWith(SOUNDS_FOLDER) && isSoundFile(path)

export interface SoundChoice {
  /** What `notification.sound` holds. */
  value: string
  label: string
  kind: 'none' | 'preset' | 'project'
}

export function soundLabel(sound: string): string {
  if (!sound) return L('なし')
  return PRESET_SOUNDS.find((p) => p.id === sound)?.label ?? sound
}

/** The sounds whose name contains every word typed: "none", the presets and
 *  the sound files under the project's sounds/ (`files`: project-relative
 *  paths the core lists). */
export function searchSounds(query: string, files: Iterable<string>): SoundChoice[] {
  const words = query.toLowerCase().split(/\s+/).filter(Boolean)
  const matches = (...names: string[]) => words.every((w) => names.some((n) => n.toLowerCase().includes(w)))
  const out: SoundChoice[] = []
  if (matches(L('なし'), 'none')) out.push({ value: '', label: L('なし'), kind: 'none' })
  for (const p of PRESET_SOUNDS) if (matches(p.label, p.id)) out.push({ value: p.id, label: p.label, kind: 'preset' })
  for (const f of [...files].filter(isProjectSound).sort()) if (matches(f)) out.push({ value: f, label: f, kind: 'project' })
  return out
}

/** Where the page finds a preset's file (copied by scripts/build.mjs). */
export const presetSoundUrl = (id: string) => `sounds/${id}.wav`

/** Plays a sound: a preset from the page, a file under the project's sounds/
 *  read through the core. Silently nothing when it cannot (autoplay refused,
 *  file gone, a path outside sounds/). */
export async function playSound(sound: string, readProjectFile?: (path: string) => Promise<Uint8Array>,
  make: (src: string) => { play(): Promise<void> } = (src) => new Audio(src)): Promise<boolean> {
  if (!sound) return false
  try {
    if (isPresetSound(sound)) {
      await make(presetSoundUrl(sound)).play()
      return true
    }
    if (!readProjectFile || !isProjectSound(sound)) return false
    const bytes = await readProjectFile(sound)
    const url = URL.createObjectURL(new Blob([bytes as BlobPart]))
    try {
      await make(url).play()
    } finally {
      setTimeout(() => URL.revokeObjectURL(url), 60_000)
    }
    return true
  } catch {
    return false
  }
}

/** A checkpoint to present, with what the page needs to say where it came from. */
export interface CheckpointNotice {
  checkpoint: Checkpoint
  /** The project folder: clicking opens it. */
  dir: string
  project: string
  /** The checkpoint Card's name. */
  cardName: string
  readProjectFile?: (path: string) => Promise<Uint8Array>
  /** A view's own notification: the view session a click shows. */
  view?: string
}

export const noticeSubtitle = (n: Pick<CheckpointNotice, 'project' | 'cardName'>) => `${n.project} · ${n.cardName}`

type Listener = (notice: CheckpointNotice) => void
const listeners = new Set<Listener>()
/** The page's presenter listens; sessions announce what the core sent. */
export function onCheckpoint(listener: Listener) {
  listeners.add(listener)
  return () => { listeners.delete(listener) }
}
export function announceCheckpoint(notice: CheckpointNotice) {
  for (const listener of listeners) listener(notice)
}

/** The browser's Notification, or a stand-in in tests. */
export interface NotificationApi {
  readonly permission: NotificationPermission
  new (title: string, options?: NotificationOptions): { onclick: ((this: unknown, ev: Event) => unknown) | null; close(): void }
}

/** Presents a checkpoint: a system notification when the browser allows it
 *  (clicking it focuses the page and reveals the Card), otherwise `inPage`.
 *  The page plays the sound itself either way, so the browser's own sound is off. */
export function presentCheckpoint(notice: CheckpointNotice, reveal: () => void, inPage: () => void,
  api: NotificationApi | undefined = typeof Notification === 'undefined' ? undefined : Notification as unknown as NotificationApi,
  play: typeof playSound = playSound): 'system' | 'page' {
  void play(notice.checkpoint.sound, notice.readProjectFile)
  const c = notice.checkpoint
  if (api?.permission === 'granted') {
    try {
      const shown = new api(c.title, {
        body: noticeSubtitle(notice) + (c.body ? '\n' + c.body : ''),
        tag: notice.view ? `view/${notice.view}/${c.reachedAt}` : `${c.run}/${c.card}/${c.invocation}`, silent: true,
      })
      shown.onclick = () => {
        window.focus()
        reveal()
        shown.close()
      }
      return 'system'
    } catch {
      // Some browsers only make notifications from a service worker.
    }
  }
  inPage()
  return 'page'
}
