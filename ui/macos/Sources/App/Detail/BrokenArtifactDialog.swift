import SwiftUI
import TsugumiRPC

struct BrokenArtifactChoice {
  let runId: String
  let open: () -> Void
}

extension View {
  func brokenArtifactDialog(_ choice: Binding<BrokenArtifactChoice?>, session: ProjectSession,
                            onDeleted: @escaping () -> Void, onError: @escaping (Error) -> Void) -> some View {
    confirmationDialog(
      Text("壊れています。開きますか？削除しますか？"),
      isPresented: Binding(get: { choice.wrappedValue != nil }, set: { if !$0 { choice.wrappedValue = nil } }),
      titleVisibility: .visible, presenting: choice.wrappedValue
    ) { target in
      Button("開く", action: target.open)
      Button("削除", role: .destructive) {
        Task { @MainActor in
          do { try await session.deleteRunCategory(target.runId, .artifacts); onDeleted() }
          catch { onError(error) }
        }
      }.disabled(session.runActive || !session.connected)
      Button("キャンセル", role: .cancel) {}
    } message: { target in
      Text("削除すると、実行 \(target.runId) の成果物がすべて削除されます。元に戻せません。")
    }
  }
}
