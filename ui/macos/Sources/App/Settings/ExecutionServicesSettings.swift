import SwiftUI
import AppKit
import TsugumiAgentClient

struct ExecutionServicesSettings: View {
  @Environment(AppModel.self) private var model
  @State private var hostPublicKey = ""
  @State private var workerContract = 0
  @State private var entries: [ExecutionServiceConnection] = []
  @State private var dashboard: ExecutionServiceConnection?
  @State private var draft: ExecutionServiceRegistration?
  @State private var original: String?
  @State private var busy = false
  @State private var message: String?
  @State private var failed = false

  var body: some View {
    if let dashboard {
      WorkerDashboard(service: dashboard) { self.dashboard = nil }
    } else {
      settings
    }
  }

  private var settings: some View {
    Form {
      Section {
        Text(hostPublicKey).monospaced().textSelection(.enabled)
        Button("公開鍵をコピー") {
          NSPasteboard.general.clearContents()
          NSPasteboard.general.setString(hostPublicKey, forType: .string)
        }.disabled(hostPublicKey.isEmpty)
      } header: {
        InfoHeader("このホストの公開鍵", info: "ホストの公開鍵を実行デーモンの authorized_keys に追加してから、接続を確認してください。")
      }
      Section("実行サービス") {
        ForEach(entries) { entry in
          LabeledContent {
            Text(entry.capabilities.nativeSystem)
            Button("測り直す") { remeasure(entry.id) }
            if entry.id != "local", WorkerDashboard.url(entry) != nil {
              Button("ダッシュボードを開く") { dashboard = entry }
            }
          } label: {
            Button(entry.label) { choose(entry) }
          }
          if let outdated = Self.outdatedText(entry, contract: workerContract) {
            Text(outdated).font(.caption).foregroundStyle(.red).textSelection(.enabled)
          }
          if let unreadable = Self.recordErrorText(entry) {
            Text(unreadable).font(.caption).foregroundStyle(.red).textSelection(.enabled)
          }
        }
        Button("すべて測り直す") { remeasure(nil) }
        Button { choose(nil) } label: { Label("実行サービスを追加", systemImage: "plus") }
      }
      if let entry = draft {
        Section {
          TextField("名前", text: field(\.name))
          TextField("サービス ID", text: field(\.id)).disabled(original != nil).monospaced()
          TextField("実行デーモンの接続先", text: field(\.endpoint), prompt: Text(verbatim: "tls://worker.example:8765"))
            .disabled(entry.id == "local").monospaced().help("TLS 接続先を入力してください（例: tls://worker.example:8765）。")
          TextField("実行デーモンの公開鍵", text: field(\.workerPublicKey))
            .disabled(entry.id == "local").monospaced().help("公開鍵は ed25519: で始まる SPKI 形式です。")
          if let caps = saved?.capabilities, !caps.serverId.isEmpty {
            if !caps.workerLabel.isEmpty {
              LabeledContent("ワーカーの表示名", value: caps.workerLabel)
            }
            LabeledContent("CPU アーキテクチャ", value: caps.systems.joined(separator: ", "))
            LabeledContent("隔離方式", value: String(localized: "PID 名前空間"))
            LabeledContent("CPU 容量（コア）", value: (Double(caps.cpuCapacityMillis) / 1000).formatted())
            LabeledContent("メモリ容量（GiB）", value: (Double(caps.memoryCapacityBytes) / 1073741824).formatted())
            LabeledContent("使用量の強制上限", value: caps.resourceLimits ? String(localized: "対応") : String(localized: "非対応"))
            LabeledContent("最大同時ジョブ数", value: String(caps.maxConcurrentJobs))
            LabeledContent("ワーカー契約", value: String(caps.workerContract))
            LabeledContent("リビジョン") {
              Text(caps.revision.isEmpty ? String(localized: "不明") : caps.revision).monospaced().textSelection(.enabled)
            }
          }
          HStack {
            Button(entry.id == "local" ? "保存" : original == nil ? "登録" : "接続を確認して更新") {
              busy = true
              message = nil
              Task {
                defer { busy = false }
                do {
                  var input = entry
                  let registering = original == nil
                  let verifying = !registering && entry.id != "local"
                  input.verify = verifying
                  adopt(try await ExecutionServices.put(input))
                  if let next = Self.editedAfterSave(registering: registering, id: entry.id, in: entries) {
                    choose(next)
                  } else {
                    draft = nil
                    original = nil
                  }
                  refreshServices()
                  if verifying, let worker = entries.first(where: { $0.id == entry.id }),
                     let outdated = Self.outdatedText(worker, contract: workerContract) {
                    return report(outdated, failed: true)
                  }
                  report(entry.id == "local" ? String(localized: "保存しました。") : verifying ? String(localized: "接続を確認しました。") : String(localized: "公開鍵を登録しました。authorized_keys にホストの公開鍵を追加してから接続を確認してください。"))
                } catch { report(error.localizedDescription, failed: true) }
              }
            }.buttonStyle(.borderedProminent).disabled(!valid(entry))
            if let original, original != "local" {
              Button("削除", role: .destructive) {
                Task {
                  busy = true
                  defer { busy = false }
                  do {
                    adopt(try await ExecutionServices.remove(original))
                    draft = nil
                    self.original = nil
                    refreshServices()
                  } catch { report(error.localizedDescription, failed: true) }
                }
              }
            }
            if busy { ProgressView().controlSize(.small) }
          }
        }
      }
      ForEach(entries.filter { !$0.probes.isEmpty }) { entry in
        Section("\(entry.name) の計測結果") {
          ForEach(Array(entry.probes.enumerated()), id: \.offset) { _, probe in
            LabeledContent(probe.score.map { "\(String(localized: "スコア")) \($0.formatted())" }
                           ?? String(localized: "計測に失敗しました")) {
              Text(probe.failure ?? String(probe.probe.split(separator: "/").last ?? ""))
                .font(.caption).textSelection(.enabled)
                .help(Date(timeIntervalSince1970: Double(probe.measuredAt) / 1000).formatted())
            }
          }
        }
      }
      if let message {
        Text(message).foregroundStyle(failed ? .red : .secondary).textSelection(.enabled)
      }
    }
    .formStyle(.grouped)
    .disabled(busy)
    .task {
      do { adopt(try await ExecutionServices.list()) }
      catch { report(error.localizedDescription, failed: true) }
    }
  }

  private var saved: ExecutionServiceConnection? {
    entries.first { $0.id == original && $0.endpoint == draft?.endpoint.trimmingCharacters(in: .whitespacesAndNewlines) }
  }

  /// The service the form edits once a save succeeds. A new registration closes the
  /// form, so its values cannot be registered a second time; a saved edit stays open.
  static func editedAfterSave(registering: Bool, id: String,
                              in entries: [ExecutionServiceConnection]) -> ExecutionServiceConnection? {
    registering ? nil : entries.first { $0.id == id }
  }

  private func choose(_ entry: ExecutionServiceConnection?) {
    var next = ExecutionServiceRegistration()
    if let entry {
      next.id = entry.id
      next.name = entry.name
      next.endpoint = entry.endpoint
      next.workerPublicKey = entry.workerPublicKey
    }
    draft = next
    original = entry?.id
    message = nil
  }

  private func field(_ key: WritableKeyPath<ExecutionServiceRegistration, String>) -> Binding<String> {
    Binding(get: { draft?[keyPath: key] ?? "" }, set: { value in
      draft?[keyPath: key] = value
      message = nil
    })
  }

  private func valid(_ entry: ExecutionServiceRegistration) -> Bool {
    guard [entry.id, entry.name].allSatisfy({ !$0.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty }) else { return false }
    return (entry.id == "local" || (!entry.endpoint.isEmpty && !entry.workerPublicKey.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty))
  }

  private func remeasure(_ id: String?) {
    busy = true
    report(String(localized: "計測中…"))
    Task {
      defer { busy = false }
      do {
        adopt(try await ExecutionServices.remeasure(id))
        report(String(localized: "計測が完了しました。"))
      } catch { report(error.localizedDescription, failed: true) }
    }
  }

  private func adopt(_ result: ExecutionServicesState) {
    entries = result.services
    hostPublicKey = result.hostPublicKey
    workerContract = result.workerContract
  }

  /// What settings say about a worker hostd found built from another revision;
  /// nil for a worker this Tsugumi can use.
  static func outdatedText(_ entry: ExecutionServiceConnection, contract: Int) -> String? {
    guard entry.outdated else { return nil }
    let worker = String(entry.capabilities.workerContract), current = String(contract)
    return String(localized: "このワーカーは古い版です（契約 \(worker)、この Tsugumi は \(current)）。ワーカーを同じ版で作り直して再起動し、「接続を確認して更新」を押してください。")
  }

  /// What settings say about a service whose stored record hostd cannot read;
  /// nil when it can.
  static func recordErrorText(_ entry: ExecutionServiceConnection) -> String? {
    guard !entry.recordError.isEmpty else { return nil }
    let error = entry.recordError
    return String(localized: "保存された記録を読めません（\(error)）。「接続を確認して更新」を押すと記録し直します。")
  }

  private func refreshServices() {
    for session in model.sessions.values { Task {
      _ = try? await model.environments.start(session.identity)
      await session.refreshExecutionServices()
    } }
  }

  private func report(_ message: String, failed: Bool = false) {
    self.message = message
    self.failed = failed
  }
}
