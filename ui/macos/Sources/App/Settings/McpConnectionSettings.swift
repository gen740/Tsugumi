import SwiftUI
import TsugumiAgentClient

struct McpConnectionSettings: View {
  @State private var rows: [McpConnection] = []
  @State private var problem = ""

  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      Text("外部クライアントからの接続").font(.headline)
      if rows.isEmpty && problem.isEmpty {
        Text("承認待ち・接続中のクライアントはありません。").foregroundStyle(.secondary)
      }
      ForEach(rows) { row in
        Text(verbatim: row.clientId).font(.caption)
        Text(verbatim: row.redirectUri).font(.caption)
        if let code = row.matchCode {
          Text("許可すると、このクライアントはこのホストのプロジェクトを開き、編集・実行できます。確認コードを照合してください。")
          Text(verbatim: code).monospaced().bold()
        }
        HStack {
          ForEach(row.actions, id: \.self) { action in
            switch action {
            case .approve: Button("許可する") { perform(row, action) }
            case .refuse: Button("拒否する") { perform(row, action) }
            case .revoke: Button("接続を取り消す") { perform(row, action) }
            }
          }
        }
      }
      if !problem.isEmpty { Text(verbatim: problem).foregroundStyle(.red) }
    }
    .task {
      while !Task.isCancelled {
        do { rows = try await McpConnection.list(); problem = "" }
        catch { problem = error.localizedDescription }
        do { try await Task.sleep(for: .seconds(2.5)) } catch { return }
      }
    }
  }

  private func perform(_ row: McpConnection, _ action: McpConnection.Action) {
    Task {
      do { rows = try await row.perform(action); problem = "" }
      catch { problem = error.localizedDescription }
    }
  }
}
