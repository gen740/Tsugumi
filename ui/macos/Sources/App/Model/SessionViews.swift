import AppKit
import Foundation
import TsugumiAgentClient
import TsugumiRPC
import TsugumiViewPresentation

/// The Card views of a ProjectSession: live views reported to hostd as this
/// window presents them, view actions hostd sends here, and the pictures runs
/// kept of their views shown in the views' places.
extension ProjectSession {
  func applyHostViewEvent(_ event: HostViewEvent) {
    guard !closed, connected, let project = projectId else { return }
    switch event {
    case .connected:
      for opening in cardViews.openings {
        Task { await reportView(opening, project: project) }
      }
    case .command(let command):
      guard command.project == project, cardViews.openings.contains(where: { $0.id == command.session }) else { return }
      Task {
        let png: Data?
        do {
          switch command.action {
          case .canvasSnapshot:
            return  // The mounted GraphCanvas owns this request.
          case .snapshot:
            png = try await cardViews.snapshot(session: command.session)
          case .input(let input):
            let event: CardViewInput
            switch input {
            case let .pointer(kind, x, y, buttons, wheelX, wheelY, modifiers):
              event = .pointer(kind: kind, x: x, y: y, buttons: buttons, wheelX: wheelX, wheelY: wheelY, modifiers: modifiers)
            case let .key(kind, code, modifiers):
              event = .key(kind: kind, code: code, modifiers: modifiers)
            case let .text(text):
              event = .text(text)
            case let .gamepad(pad, kind, buttons, lx, ly, rx, ry, lt, rt):
              event = .gamepad(pad: pad, kind: kind, buttons: buttons, lx: lx, ly: ly, rx: rx, ry: ry, lt: lt, rt: rt)
            }
            try await cardViews.sendInput(event, session: command.session)
            png = nil
          }
        } catch {
          try? await CoreHostClient.shared.completeViewCommand(command, error: error.localizedDescription)
          return
        }
        try? await CoreHostClient.shared.completeViewCommand(command, png: png)
      }
    }
  }

  /// This window stops showing the project's views. Their sessions stay open
  /// for the Cards and the other UIs; only a Card closes a session.
  func releaseCardViews() {
    let released = cardViews.closeAll()
    guard endpointOverride == nil, let projectId else { return }
    for opening in released { Task { await reportView(opening, project: projectId, closed: true) } }
  }

  private static func viewType(_ type: CardViewType) -> Tsugumi_Data_ViewType {
    switch type {
    case .html: return .html
    case .dawn: return .dawn
    case .picture: return .unspecified
    }
  }

  private func reportView(_ opening: CardViewOpening, project: String, closed: Bool = false) async {
    let window = Tsugumi_Host_ViewWindowT()
    window.session = opening.id.uuidString.lowercased()
    window.card.segments = opening.card.map(Optional.some)
    window.name = opening.name; window.type = Self.viewType(opening.type); window.mode = opening.mode.rawValue
    window.width = opening.width; window.height = opening.height; window.flags = opening.flags
    window.x = opening.x; window.y = opening.y
    let host = CoreHostClient.shared
    if !closed && !cardViews.openings.contains(where: { $0.id == opening.id }) { return }
    try? await host.reportView(project: project, window: window, closed: closed)
    if !closed && !cardViews.openings.contains(where: { $0.id == opening.id }) {
      // A close can race connection establishment. Withdraw the registration
      // after it settled, even if the initial close reached hostd first.
      try? await host.reportView(project: project, window: window, closed: true)
    }
  }

  /// A view's notification goes out as a checkpoint's does, from its Card;
  /// views are placed on the screen of the project's window.
  private func installViewRequests() {
    guard cardViews.notify == nil else { return }
    let url = identity.url
    cardViews.notify = { [weak self] opening, title, body, sound in
      guard let self else { return false }
      let card = opening.card.joined(separator: "/")
      let client = rpc, rev = rev
      let notice = CheckpointNotice(
        checkpoint: Checkpoint(run: currentRunId ?? "", card: card, invocation: 0,
                               reachedAt: Int64(Date().timeIntervalSince1970 * 1000),
                               title: title, body: body, sound: sound),
        project: url, projectName: scopeName([]), cardName: displayName(card),
        read: client.map { c in { path in try await c.readFile(path: path, atRev: rev) } },
        view: opening.id)
      Task { await CheckpointNotifier.shared.post(notice) }
      return true
    }
    cardViews.visibleArea = { [weak self] in
      guard let self else { return NSScreen.main?.visibleFrame }
      return (AppModel.shared.mainWindow(showing: self)?.window?.screen ?? NSScreen.main)?.visibleFrame
    }
  }

  func applyViewNotification(_ payload: Tsugumi_RPC_NotificationPayloadUnion) {
    guard let client, let subscription else { return }
    switch payload.type {
    case .viewopened:
      guard let u = payload.value as? Tsugumi_RPC_ViewOpenedT,
            let id = UUID(uuidString: u.session), let mode = CardViewMode(rawValue: u.mode) else { return }
      let type: CardViewType
      switch u.type {
      case .html: type = .html
      case .dawn: type = .dawn
      case .unspecified: return
      }
      let opening = CardViewOpening(id: id, card: u.card.path, name: u.name, type: type,
                                    mode: mode, width: u.width, height: u.height, flags: u.flags,
                                    x: u.x, y: u.y)
      installViewRequests()
      let hostProject = endpointOverride == nil ? projectId : nil
      let files = CardViewFiles { session, offset in
        let page = try await client.readCardView(session: session, offset: offset)
        return CardViewFilePage(bytes: Data(page.bytes), eof: page.eof == true, nextOffset: page.nextOffset)
      }
      cardViews.open(opening, files: files, send: { to, bytes in
        try await client.sendView(session: id, to: to, bytes: bytes)
      })
      if let hostProject { Task { await reportView(opening, project: hostProject) } }
    case .viewrecipientchanged:
      guard let recipient = payload.value as? Tsugumi_RPC_ViewRecipientChangedT,
            let session = UUID(uuidString: recipient.session) else { return }
      cardViews.setRecipient(recipient.path, registered: recipient.registered, session: session)
    case .viewclosed:
      guard let closed = payload.value as? Tsugumi_RPC_ViewClosedT,
            let id = UUID(uuidString: closed.session),
            let opening = cardViews.openings.first(where: { $0.id == id }) else { return }
      let hostProject = endpointOverride == nil ? projectId : nil
      if closed.freeze {
        // The run ended: its view stays in place as a picture of its last state.
        let run = currentRunId
        Task {
          if let hostProject { await reportView(opening, project: hostProject, closed: true) }
          guard let png = await cardViews.freeze(id, run: run) else { return }
          pictureRun = run
          if closed.record { try? await client.sendViewPicture(subscription: subscription, session: id, png: png) }
        }
      } else {
        cardViews.sessionClosed(id)
        if let hostProject { Task { await reportView(opening, project: hostProject, closed: true) } }
      }
    case .viewpicturerecorded:
      // A view this UI could not capture gets the picture another UI took.
      guard let recorded = payload.value as? Tsugumi_RPC_ViewPictureRecordedT,
            recorded.runId == currentRunId,
            let id = UUID(uuidString: recorded.session), !cardViews.isPicture(id) else { return }
      let run = recorded.runId
      if pictureRun == nil { pictureRun = run }
      Task {
        guard let pictures = try? await client.runViewPictures(runId: run),
              let picture = pictures.first(where: { $0.session == recorded.session }) else { return }
        await showRecordedPicture(picture, run: run, client: client)
      }
    case .displayupdated:
      guard let d = (payload.value as? Tsugumi_RPC_DisplayUpdatedT)?.display,
            let id = UUID(uuidString: d.session) else { return }
      let size = UInt32(d.bytes.count)
      cardViews.receive(id, bytes: Data(d.bytes)) { [credit = d.creditId] in
        guard let credit else { return }
        Task { try? await client.returnViewCredit(subscription: subscription, session: id,
                                                  bytes: size, creditId: credit) }
      }
    default:
      break
    }
  }

  /// Shows the pictures `runId` kept of its views in their places instead of
  /// another run's. Live views stay, and keep the place of their pictures.
  func showRunPictures(_ runId: String?) async {
    pictureRun = runId
    cardViews.removePictures { $0 != runId }
    guard let client, let runId, let pictures = try? await client.runViewPictures(runId: runId) else { return }
    for picture in pictures { await showRecordedPicture(picture, run: runId, client: client) }
  }

  private func showRecordedPicture(_ picture: Tsugumi_RPC_RunViewPictureT, run: String, client: RPCClient) async {
    guard pictureRun == run, let id = UUID(uuidString: picture.session), !cardViews.isPicture(id),
          let png = try? await client.readRunViewPicture(runId: run, session: picture.session),
          pictureRun == run, self.client === client else { return }
    let opening = CardViewOpening(id: id, card: picture.card.path, name: picture.name, type: .picture,
                                  mode: CardViewMode(rawValue: picture.mode) ?? .panel,
                                  width: picture.width, height: picture.height)
    cardViews.showPicture(opening, png: png, run: run)
  }
}
