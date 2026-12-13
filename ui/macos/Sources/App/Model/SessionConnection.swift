import Foundation
import TsugumiAgentClient
import TsugumiLauncher
import TsugumiRPC

/// The connection of a ProjectSession: the project's environment (started
/// through hostd), its trust, and the RPC connection to its tsugumid with
/// reconnection. Notifications arrive here in batches and are handed to
/// `handle` (ProjectSession.swift).
extension ProjectSession {
  func refreshProjectTrust() async throws {
    try await UIScript.shared.registerTrustedFolderIfRequested()
    let result = try await CoreHostClient.shared.call("ProjectTrustRequest", ["path": identity.url.path])
    projectTrust = result["decision"] as? Int ?? 0
    trustedFolder = result["trusted_folder"] as? String ?? ""
  }
  func setProjectTrust(_ trusted: Bool) async {
    do {
      let result = try await CoreHostClient.shared.call("ProjectTrustRequest", ["path": identity.url.path, "decision": UInt8(trusted ? 1 : 2)])
      projectTrust = result["decision"] as? Int ?? 0
      trustedFolder = result["trusted_folder"] as? String ?? ""
    } catch { connectionMessage = String(describing: error) }
  }

  /// `action` is Start, MoveAsideAndOpen or AddRunSettingsAndOpen.
  func start(action: Tsugumi_Host_EnvironmentAction = .start) {
    guard !closed, startTask == nil else { return }
    // Shown as starting at once: the loading screen, never a "stopped" page
    // for the moment before the environment reports its state.
    switch environment {
    case .stopped: environment = .starting(.unspecified)
    default: break
    }
    startTask = Task { [weak self] in
      guard let self else { return }
      defer { startTask = nil }
      if observerToken == nil, endpointOverride == nil {
        let token = await environments.observe(identity) { [weak self] s in
          Task { @MainActor in
            guard let self, !self.closed else { return }
            self.environment = s
          }
        }
        guard !closed else {
          await environments.stopObserving(identity, token)
          return
        }
        observerToken = token
      }
      if !Task.isCancelled { await connect(action: action) }
    }
  }

  /// The one place `connected` changes: terminals open their shells on it.
  func setConnected(_ value: Bool) {
    if !value {
      documentRevisions.disconnect(RPCError.disconnected)
      releaseCardViews()
    }
    connected = value
    terminals.environment(connected: value)
  }

  /// Stop local work before any suspension so a closing window cannot reconnect.
  private func endPresentation() {
    closed = true
    cancelViewUpdates()
    viewEventsTask?.cancel()
    viewEventsTask = nil
    startTask?.cancel()
    attachmentTask?.cancel()
    listenTask?.cancel()
    listenTask = nil
    reconnectTask?.cancel()
    reconnectTask = nil
    setConnected(false)
  }

  /// The last window detaches after settling edits. The resident host keeps running.
  func close() async {
    endPresentation()
    terminals.closeAll()
    let connection = client
    client = nil
    if let t = observerToken {
      observerToken = nil
      await environments.stopObserving(identity, t)
    }
    await connection?.close()
    environment = .stopped
  }

  private func connect(endpoint: Endpoint? = nil, action: Tsugumi_Host_EnvironmentAction = .start) async {
    guard !closed else { return }
    connectionMessage = nil
    do {
      try await refreshProjectTrust()
      let ep: Endpoint
      if let o = endpoint ?? endpointOverride {
        ep = o
      } else {
        ep = try await environments.start(identity, action: action)
      }
      try Task.checkCancellation()
      let c = try await reach(ep)
      if Task.isCancelled || closed { await c.close(); return }
      let opened = try await c.open(viewId: viewId)
      if Task.isCancelled || closed { await c.close(); return }
      if endpointOverride == nil, viewEventsTask == nil {
        let events = await CoreHostClient.shared.viewEvents()
        // The session can close or another connection can subscribe during the actor hop.
        if !closed, !Task.isCancelled, viewEventsTask == nil {
          viewEventsTask = Task { [weak self] in
            for await event in events { self?.applyHostViewEvent(event) }
          }
        }
      }
      if Task.isCancelled || closed { await c.close(); return }
      client = c
      receiveProjectSnapshot(opened.snapshot, projectId: ep.projectId)
      if let path = opened.movedState, !path.isEmpty {
        notice = .info(String(localized: "古い保存データを「\(path)」に退避しました。不要になったら削除できます。"))
      }
      subscription = opened.subscriptionId
      lastSeq = opened.seq ?? 1
      listen(c)
      await restoreCardStates(c)
    } catch {
      guard !Task.isCancelled, !closed else { return }
      setConnected(false)
      connectionFailed = error is Unreached
      connectionMessage = "\(error)"
      if let refused = EnvironmentOverlay.refusedStart(environment, error: error) {
        environment = refused
      }
    }
  }

  /// A failure to reach the tsugumid, as opposed to one while reading the project.
  struct Unreached: Error, CustomStringConvertible {
    let underlying: Error
    var description: String { "\(underlying)" }
  }

  private func reach(_ ep: Endpoint) async throws -> RPCClient {
    let c = RPCClient(endpoint: ep.url)
    do {
      _ = try await withTaskCancellationHandler {
        try await c.connect(token: ep.token, expectedProjectId: ep.projectId.isEmpty ? nil : ep.projectId, client: .macos)
      } onCancel: { Task { await c.close() } }
      return c
    } catch {
      await c.close()
      if Self.unreachable(error) { throw Unreached(underlying: error) }
      throw error
    }
  }

  /// The tsugumid was not reached: the connection could not be made or ended
  /// before the hello was answered.
  nonisolated static func unreachable(_ error: Error) -> Bool {
    if case RPCError.disconnected = error { return true }
    guard let e = error as? URLError else { return false }
    return [.cannotConnectToHost, .networkConnectionLost, .timedOut, .cannotFindHost, .notConnectedToInternet].contains(e.code)
  }

  /// Reconnects after a lost connection: Hello -> Open -> re-read state.
  /// Uncommitted edits are kept and saved once connected again (the save is
  /// checked against the revision it was based on, so a change made
  /// elsewhere meanwhile is a conflict, never overwritten).
  func reconnect() {
    guard !closed, attachmentTask == nil, reconnectTask == nil else { return }
    environment = .reconnecting
    listenTask?.cancel()
    reconnectTask = Task {
      defer { reconnectTask = nil }
      await client?.close()
      client = nil
      setConnected(false)
      // Hostd's Start waits for the current environment transition, including
      // a guest restart caused by another chat or client.
      if Task.isCancelled { return }
      await connect()
      if connected || Task.isCancelled { return }
      if case .failed = environment { return }
      if case .invalidDocument = environment { return }
      if case .missingRunSettings = environment { return }
      if case .staleProjectState = environment { return }
      // A completed host start/connection failure remains explicitly retryable.
      environment = .failed(message: String(localized: "tsugumid に再接続できませんでした") + (connectionMessage.map { ": \($0)" } ?? ""), log: "",
                            recovery: String(localized: "「再試行」で接続し直します。未保存の変更は保持しています。"))
    }
  }

  /// Hostd owns sharing, restart, readiness and registration. Suspend the old
  /// listener before asking, then open this view on the returned new endpoint.
  func attachFolders(_ paths: [String]) async throws -> [(folder: String, resource: String)] {
    // Several chats/windows share this session; each opens it only after the
    // preceding attachment has finished reconnecting its view.
    let previous = attachmentTask
    let id = UUID()
    let task = Task {
      if let previous { _ = try? await previous.value }
      guard !closed else { throw RPCError.disconnected }
      return try await performAttachFolders(paths)
    }
    attachmentID = id
    attachmentTask = task
    defer { if attachmentID == id { attachmentTask = nil; attachmentID = nil } }
    return try await task.value
  }

  private func performAttachFolders(_ paths: [String]) async throws -> [(folder: String, resource: String)] {
    restartingEnvironment = true
    defer { restartingEnvironment = false }
    listenTask?.cancel()
    let reconnecting = reconnectTask
    reconnecting?.cancel()
    await reconnecting?.value
    reconnectTask = nil
    await client?.close()
    client = nil
    setConnected(false)
    environment = .starting(.connecting)
    var registered: [(folder: String, resource: String)]?
    do {
      let (endpoint, folders) = try await environments.attachFolders(identity, paths)
      registered = folders
      await connect(endpoint: endpoint)
      guard connected else { throw RPCError.disconnected }
      return folders
    } catch {
      // Recover this view after either a host rollback or a transient failure
      // to reach its ready endpoint. A completed registration stays successful
      // when the replacement connection has recovered.
      if !connected { await connect() }
      if connected, let registered { return registered }
      throw error
    }
  }

  /// Quit is stopping the host: from here on this view neither reconnects,
  /// restarts its environment nor takes in its state, so the stop is not
  /// queued behind that work. Nothing here waits.
  func endForQuit() {
    endPresentation()
  }

  func stopEnvironment() {
    startTask?.cancel()
    // A stopped environment stays stopped: its connection's end is not a
    // loss to reconnect from (that would start it again).
    listenTask?.cancel()
    reconnectTask?.cancel()
    reconnectTask = nil
    Task {
      await client?.close()
      client = nil
      setConnected(false)
      try? await environments.stop(identity)
    }
  }

  /// Notifications are taken in as they arrive (core never waits for the
  /// UI) and applied in batches at most once per frame: a run with thousands
  /// of short invocations causes one view update per batch, not per event.
  private func listen(_ c: RPCClient) {
    let inbox = NotificationInbox()
    let receiver = Task.detached {
      for await event in c.notifications { inbox.put(event) }
      inbox.finish()
    }
    listenTask = Task { [weak self] in
      while !Task.isCancelled {
        let (batch, finished) = await inbox.take()
        guard !Task.isCancelled, let self else { receiver.cancel(); return }
        if !batch.isEmpty { self.notificationBatches += 1 }
        // A gap ends the batch: the rest is read again after reconnecting.
        for event in batch where await self.handle(event) == false { break }
        if finished { break }
        // Let the frame that shows this batch happen before the next one.
        try? await Task.sleep(for: .milliseconds(16))
      }
      receiver.cancel()
      guard let self, !Task.isCancelled else { return }
      self.setConnected(false)
      self.reconnect()
    }
  }

  var rpc: RPCClient? { client }
}

/// Notifications waiting for the next UI batch (filled off the main actor).
final class NotificationInbox: @unchecked Sendable {
  private let lock = NSLock()
  private var items: [NotificationEvent] = []
  private var done = false
  private var waiter: CheckedContinuation<Void, Never>?

  func put(_ e: NotificationEvent) {
    lock.lock()
    items.append(e)
    let w = waiter
    waiter = nil
    lock.unlock()
    w?.resume()
  }

  func finish() {
    lock.lock()
    done = true
    let w = waiter
    waiter = nil
    lock.unlock()
    w?.resume()
  }

  /// Everything queued so far (waits until there is something or the stream ended).
  func take() async -> ([NotificationEvent], Bool) {
    while true {
      // (scoped: an async function never holds the lock across a suspension)
      let ready: ([NotificationEvent], Bool)? = lock.withLock {
        guard !items.isEmpty || done else { return nil }
        let batch = items
        items.removeAll(keepingCapacity: true)
        return (batch, done)
      }
      if let ready { return ready }
      await withTaskCancellationHandler {
        await withCheckedContinuation { (c: CheckedContinuation<Void, Never>) in
          let ready = lock.withLock {
            if !items.isEmpty || done { return true }
            waiter = c
            return false
          }
          if ready { c.resume() }
        }
      } onCancel: {
        self.finish()
      }
    }
  }
}
