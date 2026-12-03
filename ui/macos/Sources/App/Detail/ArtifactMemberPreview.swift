import SwiftUI
import TsugumiRPC

/// Reads sealed file content through the project connection without opening a local file.
struct ArtifactMemberPreview: View {
  let rpc: RPCClient
  let artifact: Tsugumi_RPC_ArtifactInfoT
  let member: Tsugumi_RPC_ArtifactMemberT
  let openAnyway: Bool
  let onIntegrityError: () -> Void

  @State private var content: Content?

  private enum Content {
    case html(String)
    case image(NSImage)
    case text(String, truncated: Bool)
    case unavailable
    case failure(String)
  }

  private static let imageExtensions: Set<String> = ["png", "jpg", "jpeg", "gif", "tif", "tiff", "webp", "heic"]
  private static let imageLimit = 32 * 1024 * 1024
  private static let textLimit: UInt32 = 65536

  static func icon(for path: String) -> String {
    let ext = (path as NSString).pathExtension.lowercased()
    if imageExtensions.contains(ext) { return "photo" }
    if ext == "html" || ext == "htm" { return "globe" }
    if ext == "csv" || ext == "tsv" { return "tablecells" }
    return "doc"
  }

  var body: some View {
    Group {
      switch content {
      case nil:
        ProgressView("読み込み中…")
      case .html(let html):
        ArtifactHTMLPreview(html: html)
      case .image(let image):
        Image(nsImage: image).resizable().scaledToFit().padding(12)
      case .text(let text, let truncated):
        ScrollView {
          VStack(alignment: .leading, spacing: 8) {
            Text(verbatim: text).font(.body.monospaced()).textSelection(.enabled)
            if truncated { Text("先頭 64 KiB を表示").font(.caption).foregroundStyle(.secondary) }
          }
          .frame(maxWidth: .infinity, alignment: .leading)
          .padding(12)
        }
      case .unavailable:
        ContentUnavailableView("プレビューできません", systemImage: "doc.questionmark")
      case .failure(let error):
        ContentUnavailableView {
          Label("ファイルを読み込めませんでした", systemImage: "exclamationmark.triangle")
        } description: {
          Text(verbatim: error).textSelection(.enabled)
        }
      }
    }
    .frame(maxWidth: .infinity, maxHeight: .infinity)
    .task(id: openAnyway) { await load() }
  }

  private func load() async {
    content = nil
    let ext = (member.path as NSString).pathExtension.lowercased()
    let image = Self.imageExtensions.contains(ext)
    let html = ext == "html" || ext == "htm"
    do {
      if image || html {
        let limit = html ? ArtifactHTMLPreview.limit : Self.imageLimit
        guard let size = member.sizeBytes, size <= UInt64(limit) else {
          content = .unavailable
          return
        }
        let data = try await rpc.readArtifact(id: artifact.artifactId, member: member.path, openAnyway: openAnyway)
        guard !Task.isCancelled else { return }
        if html, let text = ArtifactHTMLPreview.text(member: member.path, data: data) {
          content = .html(text)
        } else if image, data.count <= limit, let result = NSImage(data: data) {
          content = .image(result)
        } else {
          content = .unavailable
        }
        return
      }
      let request = Tsugumi_RPC_ArtifactReadRequestT()
      request.artifactId = artifact.artifactId
      request.member = member.path
      request.limitBytes = Self.textLimit
      request.openAnyway = openAnyway
      let response: Tsugumi_RPC_FileContentT = try await rpc.call(.artifactreadrequest, request)
      guard !Task.isCancelled else { return }
      let truncated = response.eof != true
      let bytes = response.bytes
      // A bounded read can end in the middle of a UTF-8 scalar.
      let text = (0...(truncated ? min(3, bytes.count) : 0)).lazy.compactMap {
        String(bytes: bytes.dropLast($0), encoding: .utf8)
      }.first
      if let text, !bytes.contains(0) {
        content = .text(text, truncated: truncated)
      } else {
        content = .unavailable
      }
    } catch let failure as RPCFailure where failure.kind == .integrityError && !openAnyway {
      guard !Task.isCancelled else { return }
      onIntegrityError()
    } catch {
      guard !Task.isCancelled else { return }
      content = .failure(error.localizedDescription)
    }
  }
}
