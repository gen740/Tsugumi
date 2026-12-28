import AppKit
import SwiftUI
import TsugumiAgentClient
import TsugumiRPC

/// Binding requests affect the host. Declaration edits go through the project session.
struct HostBindingEdit: DynamicProperty {
  @State private(set) var busy = false
  @State var problem: String?

  @MainActor
  func perform(_ action: @escaping @MainActor () async throws -> Void) {
    guard !busy else { return }
    busy = true
    problem = nil
    Task {
      defer { busy = false }
      do { try await action() }
      catch { problem = error.localizedDescription }
    }
  }
}

struct HostPathsSettings: View {
  let session: ProjectSession
  @State private var scope = ""
  @State private var name = ""
  @State private var purpose = ""
  @State private var bindings: Tsugumi_Host_HostPathBindingsT?
  private var edit = HostBindingEdit()

  init(session: ProjectSession) {
    self.session = session
  }

  private var declarations: [JSONValue] {
    session.hostDeclarations("hostPaths", scope: scope)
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
          let description = declarations.first { $0["name"]?.string == declared }?["description"]?.string ?? ""
          let folder = bindings?.bindings.compactMap { $0 }.first { ($0.scope ?? "") == scope && $0.name == declared }?.path
          LabeledContent {
            HStack {
              if let folder {
                Text(folder).lineLimit(1).truncationMode(.middle).help(folder)
              } else {
                Text("未割り当て").foregroundStyle(.secondary)
              }
              Button("編集") { name = declared; purpose = description }
              Button("フォルダを選ぶ…") {
                let selectedScope = scope
                edit.perform {
                  guard let project = session.projectId,
                        let url = await Self.chooseFolder(declared, description: description, initial: folder) else { return }
                  bindings = try await Self.setBinding(project: project, scope: selectedScope, name: declared, folder: url)
                  session.reconnect()
                }
              }
              if folder != nil {
                Button("割り当てを解除") {
                  let selectedScope = scope
                  edit.perform {
                    guard let project = session.projectId else { return }
                    bindings = try await Self.setBinding(project: project, scope: selectedScope, name: declared, folder: nil)
                    session.reconnect()
                  }
                }
              }
              Button("削除", role: .destructive) { edit.perform { try await update(remove: declared) } }
            }
            .disabled(!session.isEditable || edit.busy)
          } label: {
            VStack(alignment: .leading) {
              Text(declared)
              Text(description).foregroundStyle(.secondary)
            }
          }
        }
      } header: {
        Text("ホストパス")
      } footer: {
        Text("名前と用途をプロジェクトに保存します。フォルダの割り当てはこのホストに保存します。")
      }
      Section {
        TextField("名前", text: $name, prompt: Text(verbatim: "saves"))
        TextField("用途", text: $purpose)
        Button("保存") { edit.perform { try await update() } }
          .disabled(!session.isEditable || !validName(name) || purpose.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || edit.busy)
      }
      if let problem = edit.problem { Text(problem).foregroundStyle(.red).textSelection(.enabled) }
    }
    .formStyle(.grouped)
    .task(id: session.connected ? session.projectId : nil) {
      guard session.connected, let project = session.projectId else { return }
      let request = Tsugumi_Host_HostPathListRequestT()
      request.projectId = project
      do { bindings = try await CoreHostClient.shared.hostCall(.hostpathlistrequest, request) }
      catch { edit.problem = error.localizedDescription }
    }
  }

  private func update(remove: String? = nil) async throws {
    let target = remove ?? name
    let replacement = JSONValue.object([("name", .string(target)), ("description", .string(purpose))])
    try await session.updateHostDeclaration("hostPaths", scope: scope, name: target,
                                            value: remove == nil ? replacement : nil)
    name = ""
    purpose = ""
  }

  @MainActor
  static func chooseFolder(_ name: String, description: String?, initial: String? = nil) async -> URL? {
    let panel = NSOpenPanel()
    panel.canChooseDirectories = true
    panel.canChooseFiles = false
    panel.allowsMultipleSelection = false
    panel.message = String(localized: "ホストパス「\(name)」のフォルダを選んでください。")
    if let description, !description.isEmpty { panel.message += " " + description }
    if let initial { panel.directoryURL = URL(fileURLWithPath: initial, isDirectory: true) }
    return await panel.begin() == .OK ? panel.url : nil
  }

  @MainActor
  static func setBinding(project: String, scope: String, name: String, folder: URL?) async throws -> Tsugumi_Host_HostPathBindingsT {
    let request = Tsugumi_Host_HostPathSetRequestT()
    request.projectId = project
    request.scope = scope.isEmpty ? nil : scope
    request.name = name
    request.path = folder?.path
    request.remove = folder == nil
    return try await CoreHostClient.shared.hostCall(.hostpathsetrequest, request)
  }
}
