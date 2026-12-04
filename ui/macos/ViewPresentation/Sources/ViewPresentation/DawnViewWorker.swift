import AVFAudio
import Foundation
import ImageIO
import QuartzCore
import TsugumiViewHostC
import UniformTypeIdentifiers

enum DawnViewError: LocalizedError {
  case unavailable, snapshotFailed, stopped

  var errorDescription: String? {
    switch self {
    case .unavailable: String(localized: "ビューを操作できません")
    case .snapshotFailed: String(localized: "ビューのスナップショットを作成できませんでした")
    case .stopped: String(localized: "ビューを停止しました")
    }
  }
}

/// The queue, recipient set and Stop token are shared. The host, GPU and audio
/// producer are owned exclusively by the one thread running the queue.
final class DawnViewWorker: @unchecked Sendable {
  private struct Work {
    let run: (DawnViewWorker) -> Void
    let cancel: () -> Void
  }

  private let condition = NSCondition()
  private var pending: [Work] = []
  private var closed = false
  private var recipients: Set<String>
  private var reverseBytes = 0
  private var reverseCount = 0
  private let stop: OpaquePointer
  private let onWaiting: @MainActor (Bool) -> Void
  private let onSend: @MainActor (String, Data, @escaping () -> Void) -> Void
  private let onAudioFailure: @MainActor (String?) -> Void
  /// Answers a request on the view thread; the window acts on it later.
  private let onRequest: @Sendable (CardViewRequest) -> Int32
  private(set) var native: OpaquePointer?
  var audio: DawnAudioRing?

  init?(recipients: Set<String>, onWaiting: @escaping @MainActor (Bool) -> Void,
        onSend: @escaping @MainActor (String, Data, @escaping () -> Void) -> Void,
        onAudioFailure: @escaping @MainActor (String?) -> Void,
        onRequest: @escaping @Sendable (CardViewRequest) -> Int32 = { _ in -1 }) {
    guard let stop = tsugumi_view_stop_create() else { return nil }
    self.stop = stop
    self.recipients = recipients
    self.onWaiting = onWaiting
    self.onSend = onSend
    self.onAudioFailure = onAudioFailure
    self.onRequest = onRequest
    let thread = Thread { [self] in run() }
    thread.name = "Tsugumi Dawn view"
    thread.qualityOfService = .userInteractive
    thread.start()
  }

  deinit { tsugumi_view_stop_destroy(stop) }

  func submit(_ run: @escaping (DawnViewWorker) -> Void, cancel: @escaping () -> Void = {}) {
    condition.lock()
    guard !closed else { condition.unlock(); cancel(); return }
    pending.append(Work(run: run, cancel: cancel))
    condition.signal()
    condition.unlock()
  }

  func setRecipient(_ card: String, registered: Bool) {
    condition.lock()
    if registered { recipients.insert(card) }
    else { recipients.remove(card) }
    condition.unlock()
  }

  func close() {
    tsugumi_view_stop_request(stop)
    condition.lock()
    closed = true
    let queued = pending
    pending.removeAll()
    condition.signal()
    condition.unlock()
    for work in queued { work.cancel() }
  }

  private func run() {
    defer { if let native { tsugumi_view_host_destroy(native) } }
    while true {
      condition.lock()
      while pending.isEmpty && !closed {
        if audio != nil {
          _ = condition.wait(until: Date(timeIntervalSinceNow: 0.004))
          break
        }
        condition.wait()
      }
      let stop = closed
      let work = pending.isEmpty ? nil : pending.removeFirst()
      condition.unlock()
      if stop { return }
      autoreleasepool {
        work?.run(self)
        if let audio, let native, tsugumi_view_audio_ring_fill(audio.pointer, native) < 0 {
          self.audio = nil
          let error = diagnostic
          DispatchQueue.main.async { self.onAudioFailure(error) }
        }
      }
    }
  }

  private static let send: tsugumi_view_host_send_fn = { context, address, bytes, size in
    guard let context, let address, let to = String(validatingCString: address),
          size == 0 || bytes != nil else { return -1 }
    return Unmanaged<DawnViewWorker>.fromOpaque(context).takeUnretainedValue()
      .send(to, bytes: bytes, size: Int(size))
  }

  /// The tsugumi_view_* requests, already checked by the host.
  private static let request: tsugumi_view_host_request_fn = { context, kind, texts, numbers, count in
    guard let context else { return -1 }
    let worker = Unmanaged<DawnViewWorker>.fromOpaque(context).takeUnretainedValue()
    func text(_ i: Int) -> String? { texts?[i].flatMap { String(validatingCString: $0) } }
    func number(_ i: Int) -> CGFloat { CGFloat(numbers?[i] ?? 0) }
    let request: CardViewRequest
    switch Int(kind) {
    case Int(TSUGUMI_HOST_REQUEST_NOTIFY):
      guard let title = text(0), let body = text(1), let sound = text(2) else { return -1 }
      request = .notify(title: title, body: body, sound: sound)
    case Int(TSUGUMI_HOST_REQUEST_DRAG):
      request = .dragRegions((0..<Int(count)).map {
        CGRect(x: number($0 * 4), y: number($0 * 4 + 1), width: number($0 * 4 + 2), height: number($0 * 4 + 3))
      })
    case Int(TSUGUMI_HOST_REQUEST_SIZE):
      request = .size(width: number(0), height: number(1))
    case Int(TSUGUMI_HOST_REQUEST_COPY):
      guard let copied = text(0) else { return -1 }
      request = .copy(copied)
    default:
      return -1
    }
    return worker.onRequest(request)
  }

  private static let waiting: tsugumi_view_host_waiting_fn = { context, waiting in
    guard let context else { return }
    let worker = Unmanaged<DawnViewWorker>.fromOpaque(context).takeUnretainedValue()
    DispatchQueue.main.async { worker.onWaiting(waiting != 0) }
  }

  func create(wasm: Data, layer: CAMetalLayer, width: UInt32, height: UInt32, scale: Float,
              timeOrigin: Double)
    -> (UInt32?, String) {
    let (created, diagnostic) = dawnDiagnostic { error in
      wasm.withUnsafeBytes { bytes in
        tsugumi_view_host_create(bytes.bindMemory(to: UInt8.self).baseAddress, bytes.count,
          Unmanaged.passUnretained(layer).toOpaque(), width, height, scale, timeOrigin, stop,
          Self.send, Self.waiting, Self.request, Unmanaged.passUnretained(self).toOpaque(),
          error.baseAddress, error.count)
      }
    }
    native = created
    return (created.map(tsugumi_view_host_accepts), diagnostic)
  }

  var diagnostic: String? {
    native.flatMap(tsugumi_view_host_error).map { String(cString: $0) }
  }

  func textArea() -> CGRect? {
    guard let native else { return nil }
    var area = tsugumi_view_host_text_area()
    guard tsugumi_view_host_text_input(native, &area) != 0 else { return nil }
    return CGRect(x: CGFloat(area.x), y: CGFloat(area.y),
                  width: CGFloat(area.width), height: CGFloat(area.height))
  }

  func snapshot(testTime: Double?, surfaceSize: (width: UInt32, height: UInt32, scale: Float)?) -> (Data?, String?) {
    guard let native else { return (nil, nil) }
    let now = testTime ?? CACurrentMediaTime()
    if let size = surfaceSize {
      let logical = CGSize(width: CGFloat(size.width) / CGFloat(size.scale), height: CGFloat(size.height) / CGFloat(size.scale))
      let scale = RunPicture.scale(for: logical)
      if scale > CGFloat(size.scale) {
        let width = UInt32(max(1, (logical.width * scale).rounded()))
        let height = UInt32(max(1, (logical.height * scale).rounded()))
        guard tsugumi_view_host_resize(native, width, height, Float(scale), now) >= 0 else { return (nil, diagnostic) }
        let picture = readPicture(native, at: now)
        guard tsugumi_view_host_resize(native, size.width, size.height, size.scale, now) >= 0 else { return (nil, diagnostic) }
        if picture.0 != nil || picture.1 != nil { return picture }
      }
    }
    return readPicture(native, at: now)
  }

  private func readPicture(_ native: OpaquePointer, at time: Double) -> (Data?, String?) {
    let image = DawnSnapshot()
    let result = tsugumi_view_host_snapshot(native, time, DawnSnapshot.copy,
      Unmanaged.passUnretained(image).toOpaque())
    return (image.png, result == -1 ? diagnostic : nil)
  }

  private func send(_ to: String, bytes: UnsafePointer<UInt8>?, size: Int) -> Int32 {
    condition.lock()
    guard !closed, to == "*" ? !recipients.isEmpty : recipients.contains(to),
          size <= 1 << 24, reverseBytes <= 1 << 24, reverseCount < 4096 else {
      condition.unlock()
      return -1
    }
    reverseBytes += max(1, size)
    reverseCount += 1
    condition.unlock()
    let data = bytes.map { Data(bytes: $0, count: size) } ?? Data()
    DispatchQueue.main.async {
      self.onSend(to, data) {
        self.condition.lock()
        self.reverseBytes -= max(1, size)
        self.reverseCount -= 1
        self.condition.unlock()
      }
    }
    return 0
  }
}

private final class DawnSnapshot {
  var png: Data?

  static let copy: tsugumi_view_host_pixels_fn = { context, bgra, width, height, stride in
    guard let context, let bgra else { return }
    let snapshot = Unmanaged<DawnSnapshot>.fromOpaque(context).takeUnretainedValue()
    let data = Data(bytes: bgra, count: Int(stride) * Int(height))
    let info = CGBitmapInfo.byteOrder32Little.union(
      CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipFirst.rawValue))
    guard let provider = CGDataProvider(data: data as CFData),
          let color = CGColorSpace(name: CGColorSpace.sRGB),
          let image = CGImage(width: Int(width), height: Int(height), bitsPerComponent: 8,
            bitsPerPixel: 32, bytesPerRow: Int(stride), space: color, bitmapInfo: info,
            provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent) else { return }
    let png = NSMutableData()
    guard let destination = CGImageDestinationCreateWithData(png, UTType.png.identifier as CFString, 1, nil) else { return }
    CGImageDestinationAddImage(destination, image, nil)
    if CGImageDestinationFinalize(destination) { snapshot.png = png as Data }
  }
}

final class DawnAudioRing: @unchecked Sendable {
  let pointer: OpaquePointer
  init?() {
    guard let pointer = tsugumi_view_audio_ring_create() else { return nil }
    self.pointer = pointer
  }
  deinit { tsugumi_view_audio_ring_destroy(pointer) }
}

@MainActor final class DawnAudio {
  let ring: DawnAudioRing
  private let engine = AVAudioEngine()

  init?() throws {
    guard engine.outputNode.outputFormat(forBus: 0).channelCount > 0,
          let ring = DawnAudioRing(),
          let format = AVAudioFormat(standardFormatWithSampleRate: 48_000, channels: 2) else { return nil }
    self.ring = ring
    let source = AVAudioSourceNode(format: format) { _, timestamp, frames, buffers in
      let channels = UnsafeMutableAudioBufferListPointer(buffers)
      guard channels.count == 2, let left = channels[0].mData, let right = channels[1].mData else { return -1 }
      let time = timestamp.pointee.mHostTime
      let now = time == 0 ? CACurrentMediaTime() : AVAudioTime.seconds(forHostTime: time)
      tsugumi_view_audio_ring_read(ring.pointer, left.assumingMemoryBound(to: Float.self),
        right.assumingMemoryBound(to: Float.self), frames, now)
      return 0
    }
    engine.attach(source)
    engine.connect(source, to: engine.mainMixerNode, format: format)
    engine.prepare()
    try engine.start()
    tsugumi_view_audio_ring_set_latency(ring.pointer, source.outputPresentationLatency)
  }

  func stop() { engine.stop() }
}
