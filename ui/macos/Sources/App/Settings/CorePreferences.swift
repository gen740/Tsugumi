import Foundation
import Observation
import SwiftUI
import TsugumiAgentClient
import TsugumiRPC

/// A UI snapshot of hostd's settings. Revisions are applied by the service;
/// failed edits are shown and the snapshot is read again, never blindly retried.
@MainActor @Observable
final class CorePreferences {
  static let shared = CorePreferences()
  private var values: [String: Any] = [:]
  private var revision: String?
  private var editGeneration = 0
  private(set) var error: String?
  @ObservationIgnored private var pending: Task<Void, Never>?
  init() {
    Task { [weak self] in
      _ = await CoreHostClient.shared.observeHost { [weak self] event in
        let type = event["type"] as? String
        if type == "Connected" || type == "SettingsChanged" {
          Task { @MainActor [weak self] in
            guard let self else { return }
            if type == "Connected" {
              self.editGeneration += 1
              self.revision = nil
            }
            await self.reload()
          }
        }
      }
      await self?.reload()
    }
  }
  func reload() async {
    await pending?.value
    await loadSnapshot()
  }
  func finishEditing() async {
    await pending?.value
  }

  private func loadSnapshot() async {
    let generation = editGeneration
    do {
      let value = try await CoreHostClient.shared.call("SettingsGetRequest", ["profile": "desktop"])
      guard generation == editGeneration else { return await loadSnapshot() }
      let previousFolders = stringArray(forKey: "agent.trustedFolders") ?? []
      let nextRevision = value["revision"] as? String ?? ""
      if let revision, nextRevision <= revision { return }
      revision = nextRevision
      values = Dictionary(uniqueKeysWithValues: (value["values"] as? [[String: Any]] ?? []).compactMap { item in
        guard let key = item["key"] as? String, let setting = item["value"] else { return nil }
        return (key, setting)
      })
      error = nil
      AppPreferences.shared.syncHostSettings()
      if previousFolders != (stringArray(forKey: "agent.trustedFolders") ?? []) {
        for session in AppModel.shared.sessions.values { try? await session.refreshProjectTrust() }
      }
    } catch { self.error = String(describing: error) }
  }
  func string(forKey key: String) -> String? { values[key] as? String }
  func bool(forKey key: String) -> Bool { values[key] as? Bool ?? false }
  func stringArray(forKey key: String) -> [String]? { values[key] as? [String] }
  func object(forKey key: String) -> Any? { values[key] }

  var skillFolders: [SkillFolder]? {
    guard let rows = values["agent.skillFolders"] as? [[String: Any]] else { return nil }
    var folders: [SkillFolder] = []
    for row in rows {
      guard let path = row["path"] as? String, let enabled = row["enabled"] as? Bool else { return nil }
      folders.append(SkillFolder(path: path, enabled: enabled))
    }
    return folders
  }
  func value<T>(_ key: String, fallback: T) -> T { values[key] as? T ?? fallback }

  private func writeSetting(_ key: String, value: JSONValue, revision: String) async throws {
    let change = Tsugumi_Host_SettingT()
    change.key = key
    change.setDocument(value)
    let update = Tsugumi_Host_SettingsUpdateRequestT()
    update.profile = "desktop"
    update.revision = revision
    update.changes = [change]
    let _: Tsugumi_Host_SettingsT = try await CoreHostClient.shared.hostCall(.settingsupdaterequest, update)
  }

  func set(_ value: Any?, forKey key: String) {
    guard let value, let document = try? JSONValue.settingValue(value) else { return }
    if let previous = values[key], (try? JSONValue.settingValue(previous)) == document { return }
    values[key] = value
    let generation = editGeneration
    let previous = pending
    pending = Task {
      await previous?.value
      guard generation == editGeneration else { return }
      do {
        try await writeSetting(key, value: document, revision: revision ?? "")
        error = nil
      } catch {
        editGeneration += 1
        revision = nil
        self.error = String(describing: error)
      }
      await loadSnapshot()
    }
  }
}

@propertyWrapper @MainActor
struct HostStorage<Value>: DynamicProperty {
  @State private var snapshot = CorePreferences.shared
  private let key: String
  private let fallback: Value
  init(wrappedValue: Value, _ key: String) { self.key = key; fallback = wrappedValue }
  var wrappedValue: Value {
    get { snapshot.value(key, fallback: fallback) }
    nonmutating set { snapshot.set(newValue, forKey: key) }
  }
  var projectedValue: Binding<Value> { Binding(get: { wrappedValue }, set: { wrappedValue = $0 }) }
}
