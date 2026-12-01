import SwiftUI
import TsugumiAgentClient
import TsugumiRPC

/// The devices a project declares and the device of this host bound to each
/// name. The project keeps the names; hostd keeps the bindings.
struct HostDevicesSettings: View {
  let session: ProjectSession
  @State private var scope = ""
  @State private var name = ""
  @State private var purpose = ""
  @State private var kind = "serial"
  @State private var devices: Tsugumi_Host_HostDevicesT?
  @State private var busy = false
  @State private var problem: String?

  private var declarations: [JSONValue] {
    let project = scope.isEmpty ? session.project : session.external(scope)?.project
    return project?["devices"]?.array ?? []
  }

  static func kindLabel(_ kind: String) -> String {
    kind == "usb" ? "USB" : String(localized: "シリアル")
  }

  var body: some View {
    Form {
      Section {
        if !session.externals.isEmpty {
          Picker("プロジェクト", selection: $scope) {
            Text("最上位のプロジェクト").tag("")
            ForEach(session.externals.keys.sorted(), id: \.self) { Text($0).tag($0) }
          }
          .onChange(of: scope) { _, _ in name = ""; purpose = "" }
        }
        ForEach(declarations.compactMap { $0["name"]?.string }, id: \.self) { declared in
          let row = declarations.first { $0["name"]?.string == declared }
          let description = row?["description"]?.string ?? ""
          let declaredKind = row?["kind"]?.string ?? "serial"
          let bound = devices?.bindings.compactMap { $0 }.first { ($0.scope ?? "") == scope && $0.name == declared }
          let candidates = (devices?.available.compactMap { $0 } ?? []).filter {
            ($0.kind == .usb ? "usb" : "serial") == declaredKind
          }
          LabeledContent {
            HStack {
              if let bound {
                Text(bound.device).lineLimit(1).truncationMode(.middle).help(bound.device)
              } else {
                Text("未割り当て").foregroundStyle(.secondary)
              }
              Button("編集") { name = declared; purpose = description; kind = declaredKind }
              Menu("デバイスを選ぶ") {
                if candidates.isEmpty {
                  Text("このホストに見つかりません")
                }
                ForEach(candidates.map { $0.device }, id: \.self) { device in
                  let label = candidates.first { $0.device == device }?.label ?? ""
                  Button(label.isEmpty ? device : "\(device)  \(label)") {
                    let selectedScope = scope
                    perform {
                      guard let project = session.projectId else { return }
                      devices = try await Self.setBinding(
                        project: project, scope: selectedScope, name: declared, kind: declaredKind, device: device)
                    }
                  }
                }
              }
              .fixedSize()
              if bound != nil {
                Button("割り当てを解除") {
                  let selectedScope = scope
                  perform {
                    guard let project = session.projectId else { return }
                    devices = try await Self.setBinding(
                      project: project, scope: selectedScope, name: declared, kind: declaredKind, device: nil)
                  }
                }
              }
              Button("削除", role: .destructive) { perform { try await update(remove: declared) } }
            }
            .disabled(!session.isEditable || busy)
          } label: {
            VStack(alignment: .leading) {
              Text(verbatim: "\(declared)  (\(Self.kindLabel(declaredKind)))")
              Text(description).foregroundStyle(.secondary)
            }
          }
        }
      } header: {
        Text("ホストデバイス")
      } footer: {
        Text("名前・用途・種類をプロジェクトに保存します。デバイスの割り当てはこのホストに保存します。")
      }
      Section {
        TextField("名前", text: $name, prompt: Text(verbatim: "jtag"))
        TextField("用途", text: $purpose)
        Picker("種類", selection: $kind) {
          Text("シリアル").tag("serial")
          Text(verbatim: "USB").tag("usb")
        }
        Button("保存") { perform { try await update() } }
          .disabled(!session.isEditable || !validName(name) || purpose.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || busy)
      }
      if let problem { Text(problem).foregroundStyle(.red).textSelection(.enabled) }
    }
    .formStyle(.grouped)
    .task(id: session.connected ? session.projectId : nil) {
      guard session.connected, let project = session.projectId else { return }
      let request = Tsugumi_Host_HostDeviceListRequestT()
      request.projectId = project
      do { devices = try await CoreHostClient.shared.hostCall(.hostdevicelistrequest, request) }
      catch { problem = error.localizedDescription }
    }
  }

  private func perform(_ action: @escaping @MainActor () async throws -> Void) {
    busy = true
    problem = nil
    Task {
      defer { busy = false }
      do { try await action() }
      catch { problem = error.localizedDescription }
    }
  }

  private func update(remove: String? = nil) async throws {
    let selectedScope = scope
    let target = remove ?? name
    let replacement = JSONValue.object([
      ("name", .string(target)), ("description", .string(purpose)), ("kind", .string(kind)),
    ])
    _ = try await session.applyMutation { model in
      let project = selectedScope.isEmpty ? model.project : model.external(selectedScope)?.project
      var rows = project?["devices"]?.array ?? []
      if let remove {
        rows.removeAll { $0["name"]?.string == remove }
      } else if let index = rows.firstIndex(where: { $0["name"]?.string == target }) {
        rows[index] = replacement
      } else {
        rows.append(replacement)
      }
      model.setProjectField("devices", rows.isEmpty ? nil : .array(rows), scope: selectedScope)
    }
    name = ""
    purpose = ""
  }

  @MainActor
  static func setBinding(project: String, scope: String, name: String, kind: String, device: String?) async throws
    -> Tsugumi_Host_HostDevicesT
  {
    let request = Tsugumi_Host_HostDeviceSetRequestT()
    request.projectId = project
    request.scope = scope.isEmpty ? nil : scope
    request.name = name
    request.kind = kind == "usb" ? .usb : .serial
    request.device = device
    request.remove = device == nil
    return try await CoreHostClient.shared.hostCall(.hostdevicesetrequest, request)
  }
}
