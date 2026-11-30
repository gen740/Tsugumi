import Foundation
import TsugumiAgentClient
import TsugumiRPC

/// What changes the project's structure: Cards (new, copied, imported,
/// placed, removed), wires, Cards in Card, comments, canvas notes and groups.
/// Each is one hostd operation; identifiers come from the core.
extension ProjectSession {
  func updateNixPathLock(prefix: String, name: String? = nil) async throws {
    let update = Tsugumi_Host_ProjectUpdateNixPathLockT()
    update.projectPath = prefix.isEmpty ? nil : String(prefix.dropLast())
    update.name = name
    try await operate(.projectupdatenixpathlock, body: update, record: false)
  }

  /// Changes comments in the draft, through the same definition setter.
  private func changeComments(_ k: CardKey, _ fn: ([JSONValue]) -> [JSONValue]) {
    guard var d = cardDefinitionDraft(k) else { return }
    var meta = d.meta ?? .object([])
    let list = fn(meta["comments"]?.array ?? [])
    meta["comments"] = list.isEmpty ? nil : .array(list)
    d.meta = meta.object?.isEmpty ?? true ? nil : meta
    setCardDefinition(k, d)
  }

  /// Immediate comment actions have no open working copy.
  private func editComments(_ k: CardKey, _ fn: @escaping ([JSONValue]) -> [JSONValue]) {
    edit { $0.changeComments(k, fn) }
  }

  func addComment(_ k: CardKey, _ text: String, finding: Bool = false) async throws {
    let t = text.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !t.isEmpty else { return }
    let id = try await reserveReference("comment", scope: k)
    _ = try await applyMutation { s in s.changeComments(k) { $0 + [.object([("id", .string(id)), ("text", .string(t)), ("author", .string("user")), ("finding", .bool(finding))])] } }
  }

  /// Marks a comment by hand. Opening one again takes back what was said about it.
  func setCommentResolved(_ k: CardKey, id: String, _ resolved: Bool) {
    editComments(k) { list in
      list.map { c in
        guard c["id"]?.string == id else { return c }
        var n = c
        n["resolved"] = resolved ? .bool(true) : nil
        n["state_by"] = .string("user")
        if !resolved {
          n["resolution"] = nil
          n["cards"] = nil
        }
        return n
      }
    }
  }

  func removeComment(_ k: CardKey, id: String) {
    editComments(k) { $0.filter { $0["id"]?.string != id } }
  }
}
