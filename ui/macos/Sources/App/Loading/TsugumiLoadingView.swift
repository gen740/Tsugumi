import SwiftUI

/// What a loading screen says. `fraction == nil` is indeterminate.
struct LoadingContent: Equatable {
  var title: String
  var message: String = ""
  var fraction: Double?
  var detail: String?
  /// Unsaved edits exist and are being kept.
  var dirty = false
  /// Offers the execution environment's console (its start log).
  var showsConsole = false
}

/// The loading screen: the bird, still, over a progress bar and the stage
/// it is at.
struct TsugumiLoadingView: View {
  let content: LoadingContent
  var onCancel: (() -> Void)?

  var body: some View {
    let f = content.fraction.map { min(1, max(0, $0)) }
    VStack(spacing: 10) {
      StillBird().frame(height: 72).padding(.bottom, 6)
      Text(content.title).font(.title3.weight(.semibold))
      Group {
        if let f { ProgressView(value: f) } else { ProgressView().progressViewStyle(.linear) }
      }
      .frame(width: 280)
      if !content.message.isEmpty {
        Text(content.message).font(.callout).foregroundStyle(.secondary)
          .multilineTextAlignment(.center).lineLimit(3)
      }
      if let d = content.detail {
        Text(d).font(.caption.monospaced()).foregroundStyle(.tertiary).lineLimit(1).truncationMode(.middle)
      }
      if content.dirty {
        Label("未保存の変更があります（保持しています）", systemImage: "pencil.circle")
          .font(.callout).foregroundStyle(TsugumiPalette.rufous)
      }
      if content.showsConsole {
        OpenVMStartupLogButton()
          .buttonStyle(.link).font(.callout)
      }
      if let onCancel {
        Button("キャンセル", action: onCancel).controlSize(.regular).padding(.top, 2)
      }
    }
    .frame(width: 380)
    .accessibilityElement(children: .contain)
    .accessibilityLabel(content.title)
    .accessibilityValue(f.map { "\(Int($0 * 100))%" } ?? content.message)
  }
}

#Preview("割合あり") {
  TsugumiLoadingView(content: LoadingContent(title: "初回の準備をしています", message: "実行環境イメージを読み込んでいます",
                                             fraction: 0.62, detail: "508 MB / 820 MB"), onCancel: {})
    .padding(40)
}

#Preview("割合なし") {
  TsugumiLoadingView(content: LoadingContent(title: "起動しています", message: "VM を起動しています"))
    .padding(40)
}
