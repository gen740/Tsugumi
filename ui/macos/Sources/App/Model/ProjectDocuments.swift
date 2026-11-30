import TsugumiRPC

/// Draft of one Card's definition: _card.json, and its notes (README.md's
/// description and body and _comments.json, as {description, content,
/// comments}; see Documents.swift).
struct DefinitionDraft: Equatable {
  var card: JSONValue
  var meta: JSONValue?
}

/// A project inside this one (externals/<name>/, nested further): the inner
/// canvas of a Card in Card. A copy owned by this project, edited here like
/// the project's own documents (written back as its files).
struct ExternalProject: Equatable {
  var project: JSONValue
  var layout: JSONValue
  /// Card id -> its definition files (_card.json, README.md, _comments.json).
  var definitions: [String: DefinitionDraft]
}

/// Save/sync state, shown separately from the run state.
enum SyncState: Equatable {
  case saved
  case saving
  case failed(String)
  case offline
}
