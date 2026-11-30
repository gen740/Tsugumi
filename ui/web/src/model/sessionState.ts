import type { EnvPublicState } from '../wire/environment'
import type { H } from '../wire/hostLayout'
import type { RevisionEdit } from '../ui/revisionEdit'
import type { CardKey } from './documentValues'

/** A Draft being written on its Card: its content as typed so far. */
export interface InlineDraft {
  card: CardKey
  content: string
  initialContent: string
  initialReadme?: string
  revision: RevisionEdit
}

/** The current save status shown in the UI. */
export type SyncState =
  | { kind: 'saved' }
  | { kind: 'saving' }
  | { kind: 'failed'; message: string }
  | { kind: 'offline' }

export type EnvironmentState = EnvPublicState | { state: 'reconnecting' }

/** Undo consists solely of the host's guarded inverse edits. */
export interface UndoEntry { operation: H.ProjectEditsT }
