import AppKit
import SwiftUI
import TsugumiRPC

/// The warnings the core gives a checkpoint, in the app's words.
func checkpointWarnings(_ diagnostics: [Diagnostic]) -> [String] {
  diagnostics.compactMap { d in
    let subject = d.message.components(separatedBy: ": ").first ?? d.message
    switch d.code {
    case .checkpointField: return String(localized: "\(subject): 入力にこのフィールドがありません（空になります）")
    case .checkpointSound: return String(localized: "\(subject): プロジェクトの sounds/ にこの音のファイルがありません")
    default: return nil
    }
  }
}

/// A checkpoint's settings: the notification's title and text, and its sound,
/// chosen by name from the presets and the sound files in the project's sounds/.
struct CheckpointSettings: View {
  @Bindable var model: CardEditorModel

  private func field(_ name: String) -> Binding<String> {
    Binding(
      get: { model.definition?["notification"]?[name]?.string ?? "" },
      set: { value in
        var notice = JSONValue.object(model.definition?["notification"]?.object ?? [])
        notice[name] = .string(value)
        model.definition?["notification"] = notice
      })
  }

  var body: some View {
    let session = model.session
    let warnings = checkpointWarnings(session.diagnostics.filter { $0.card?.joined(separator: "/") == model.cardKey })
    Section {
      CheckpointNotificationStatus()
      TextField("タイトル", text: field("title"), prompt: Text(session.displayName(model.cardKey)))
      TextField("本文", text: field("body"), prompt: Text("例: loss ${input.loss}"), axis: .vertical)
        .lineLimit(2...6)
        .font(.body.monospaced())
      ForEach(warnings, id: \.self) { w in
        Label(w, systemImage: "exclamationmark.triangle").font(.caption).foregroundStyle(.orange)
      }
      LabeledContent("音") {
        SoundPicker(value: field("sound"), files: session.sourcePaths) { sound in
          Task {
            await CheckpointSounds.play(sound) { path in
              guard let rpc = session.rpc else { throw CancellationError() }
              return try await rpc.readFile(path: path, atRev: session.rev)
            }
          }
        }
      }
    } header: {
      Text("通知")
    } footer: {
      Text("${input} で届いた値の全体を、${input.loss} や ${input.metrics.loss} でそのフィールドを書けます。保存すると、入力にないフィールドを知らせます。")
    }
  }
}

/// Says when the system shows no banner for a checkpoint (notifications off
/// for the app, or refused), with the way to System Settings; nothing while
/// banners can be shown.
struct CheckpointNotificationStatus: View {
  @Environment(\.openURL) private var openURL
  private var notifier: CheckpointNotifier { .shared }

  var body: some View {
    Group {
      switch notifier.permission {
      case .unknown, .allowed:
        EmptyView()
      case .notAsked:
        line(String(localized: "通知はまだ許可されていません。最初のチェックポイントで macOS が確認します。"),
             symbol: "bell.badge") {
          Button("今すぐ許可を求める") { Task { await notifier.askPermission() } }
        }
      case .noBanner:
        line(String(localized: "通知のスタイルが「なし」のため、バナーは出ません。音だけで知らせます。"),
             symbol: "bell.slash") { settingsButton }
      case .off:
        line(String(localized: "このアプリの通知はオフです。チェックポイントはバナーを出さず、音だけで知らせます。"),
             symbol: "bell.slash") { settingsButton }
      case .failed(let reason):
        line(String(localized: "macOS が通知を受け付けませんでした（\(reason)）。音だけで知らせます。"),
             symbol: "exclamationmark.triangle") { settingsButton }
      }
    }
    .task { await notifier.refreshPermission() }
    .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
      Task { await notifier.refreshPermission() }
    }
  }

  private var settingsButton: some View {
    Button("システム設定の「通知」を開く") {
      if let url = CheckpointNotifier.settingsURL { openURL(url) }
    }
  }

  private func line(_ text: String, symbol: String, @ViewBuilder action: () -> some View) -> some View {
    VStack(alignment: .leading, spacing: 6) {
      Label(text, systemImage: symbol)
        .foregroundStyle(.orange)
        .fixedSize(horizontal: false, vertical: true)
      action()
    }
    .accessibilityIdentifier("checkpoint.notifications")
  }
}

/// Type to narrow the sounds by name; each has a preview button.
struct SoundPicker: View {
  @Binding var value: String
  let files: [String]
  let play: (String) -> Void
  @State private var query = ""

  var body: some View {
    let found = CheckpointSounds.search(query, files: files)
    VStack(alignment: .leading, spacing: 6) {
      HStack {
        Text(CheckpointSounds.label(value))
        Spacer()
        Button { play(value) } label: { Image(systemName: "play.fill") }
          .buttonStyle(.borderless).disabled(value.isEmpty).help("試聴")
      }
      TextField("名前で探す", text: $query).textFieldStyle(.roundedBorder)
      VStack(alignment: .leading, spacing: 2) {
        ForEach(found) { choice in
          HStack {
            Button {
              value = choice.value
            } label: {
              HStack(spacing: 4) {
                Image(systemName: choice.value == value ? "checkmark" : "speaker.wave.1")
                  .frame(width: 14).foregroundStyle(choice.value == value ? Color.accentColor : .secondary)
                Text(choice.label).lineLimit(1).truncationMode(.middle)
                if choice.kind == .project { Text("プロジェクト").font(.caption).foregroundStyle(.secondary) }
              }
            }
            .buttonStyle(.plain)
            Spacer()
            if choice.kind != .none {
              Button { play(choice.value) } label: { Image(systemName: "play.fill") }.buttonStyle(.borderless).help("試聴")
            }
          }
        }
        if found.isEmpty { Text("見つかりません").font(.caption).foregroundStyle(.secondary) }
      }
      .frame(maxHeight: 180, alignment: .top)
    }
  }
}
