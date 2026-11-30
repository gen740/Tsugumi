import Foundation
import TsugumiRPC

/// Save/sync state, shown separately from the run state.
enum SyncState: Equatable {
  case saved
  case saving
  case failed(String)
  case offline
}

extension ProjectSession {
  /// A Draft being written on its Card: its name and content as typed so far.
  struct InlineDraft {
    var card: CardKey
    var content: String
    var initialContent: String
    var initialReadme: String?
    let revision: RevisionEdit
  }

  struct UndoEntry { let operation: Tsugumi_Host_ProjectEditsT }

  struct ReloadApproval: Identifiable {
    let id = UUID()
    let baseRev: UInt64
    let permissions: [String]
  }
}
