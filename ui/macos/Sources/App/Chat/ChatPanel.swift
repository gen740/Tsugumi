import AppKit
import SwiftUI
import TsugumiAgentClient
import TsugumiRPC

/// Shared conversation navigation. The docked header floats in the window's top strip (TopStrip).
struct ChatHeader: View {
  @Environment(\.openWindow) private var openWindow
  let chat: ChatController
  @Binding var showList: Bool
  let detached: Bool
  var onClose: (() -> Void)?

  var body: some View {
    HStack(spacing: 8) {
      Button { showList.toggle() } label: { Image(systemName: showList ? "bubble.left.and.bubble.right.fill" : "chevron.backward") }
        .buttonStyle(.borderless)
        .help(showList ? "会話に戻る" : "会話の一覧")
      Text(showList ? String(localized: "会話") : (conversationTitle))
        .font(.headline).lineLimit(1)
      Spacer(minLength: 8)
      Button { chat.newSession(); showList = false } label: { Image(systemName: "square.and.pencil") }
        .buttonStyle(.borderless).help("新しい会話")
      Menu {
        // Only for the conversation that is open, never from the list.
        if !showList {
          Toggle("Agent が始めた実行が終わったら続ける", isOn: Binding(get: { chat.runWake }, set: { chat.setRunWake($0) }))
            .help("この会話で Agent が始めた実行が、回答の後に終わったとき、その結果を見て続けます。あなたが書き込むか回答を停止した後は続けません。")
          Divider()
        }
        Button("Skill を再読込") { chat.reloadSkills() }
        if !detached {
          Button("別ウインドウで開く") { openWindow(id: "chat", value: ProjectRef(path: chat.session.identity.url.path)) }
        }
        Divider()
        SettingsLink { Text("接続設定…") }
      } label: { Image(systemName: "ellipsis.circle") }
        .accessibilityLabel("会話の操作")
        .menuStyle(.borderlessButton).menuIndicator(.hidden).fixedSize()
      if let onClose { ChatToggle(open: true, action: onClose).buttonStyle(.borderless) }
    }
  }

  private var conversationTitle: String {
    let title = chat.sessions.first { $0.id == chat.currentId }?.title.trimmingCharacters(in: .whitespacesAndNewlines)
    return title.flatMap { $0.isEmpty ? nil : $0 } ?? String(localized: "新しい会話")
  }

}

extension Notification.Name {
  /// A UI script's text for the chat input (UIScript `chatdraft`).
  static let chatDraft = Notification.Name("tsugumi.chat.draft")
}

/// The chat input's box with "+", the text and send (in this order). On one
/// line they sit side by side; on several, the text takes the whole width and
/// "+" (left) and send (right) a row under it. One layout for both keeps the
/// text editor, and its focus, while the text grows.
struct ComposerLayout: Layout {
  var multiline: Bool
  var spacing: CGFloat

  func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
    guard subviews.count == 3 else { return .zero }
    let width = proposal.width ?? 320
    let attach = subviews[0].sizeThatFits(.unspecified), send = subviews[2].sizeThatFits(.unspecified)
    let row = max(attach.height, send.height)
    if multiline {
      let text = subviews[1].sizeThatFits(ProposedViewSize(width: width, height: nil))
      return CGSize(width: width, height: text.height + spacing + row)
    }
    let text = subviews[1].sizeThatFits(ProposedViewSize(width: textWidth(width, attach, send), height: nil))
    return CGSize(width: width, height: max(text.height, row))
  }

  func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
    guard subviews.count == 3 else { return }
    let attach = subviews[0].sizeThatFits(.unspecified), send = subviews[2].sizeThatFits(.unspecified)
    if multiline {
      let text = subviews[1].sizeThatFits(ProposedViewSize(width: bounds.width, height: nil))
      subviews[1].place(at: bounds.origin, proposal: ProposedViewSize(width: bounds.width, height: text.height))
      let row = bounds.minY + text.height + spacing + max(attach.height, send.height) / 2
      subviews[0].place(at: CGPoint(x: bounds.minX, y: row), anchor: .leading, proposal: .unspecified)
      subviews[2].place(at: CGPoint(x: bounds.maxX, y: row), anchor: .trailing, proposal: .unspecified)
    } else {
      subviews[0].place(at: CGPoint(x: bounds.minX, y: bounds.midY), anchor: .leading, proposal: .unspecified)
      subviews[1].place(at: CGPoint(x: bounds.minX + attach.width + spacing, y: bounds.midY), anchor: .leading,
                        proposal: ProposedViewSize(width: textWidth(bounds.width, attach, send), height: nil))
      subviews[2].place(at: CGPoint(x: bounds.maxX, y: bounds.midY), anchor: .trailing, proposal: .unspecified)
    }
  }

  private func textWidth(_ width: CGFloat, _ attach: CGSize, _ send: CGSize) -> CGFloat {
    max(0, width - attach.width - send.width - 2 * spacing)
  }
}

struct DetachedChatPanel: View {
  let session: ProjectSession
  let chat: ChatController
  @State private var showList = false

  var body: some View {
    ChatPanel(session: session, chat: chat, detached: true, showList: $showList)
  }
}

/// Chat: session list or the conversation (answers, progress, input, model
/// and send/stop). Usable docked beside the canvas or in its own window.
struct ChatPanel: View {
  @Environment(AppPreferences.self) private var prefs
  let session: ProjectSession
  @Bindable var chat: ChatController
  let detached: Bool
  var tab: WorkflowTab?
  /// Whether the panel is open: opening it again shows the newest message.
  var shown = true
  @Binding var showList: Bool
  @State private var input = ""
  /// Whether the status shows its whole text (a Nix failure's cause is on its last lines).
  @State private var statusExpanded = false
  private var model: String { chat.displayedProvider.model }
  private var displayedProviderID: String { chat.displayedProvider.provider.name }
  /// The connection chosen in Settings > API: the model menu follows it when it changes.
  @HostStorage("agent.provider") private var providerSetting = "anthropic"
  /// The connections set up (keys stored, ChatGPT signed in) with their models.
  @State private var connections: [Connection] = []
  struct Connection: Identifiable {
    let id: String
    let name: String
    let models: [String]
  }
  /// Display names of the ChatGPT account's models (Settings > API).
  @State private var modelNames: [String: String] = [:]
  /// The model menu: it says when it opens, and shows new lists while open.
  @State private var modelMenu = ModelMenu()
  @State private var modelLists = ModelListRefresher(fetch: { id in
    // A connection that fails keeps its saved list.
    try await MessagesProvider(config: AgentSettings.config(for: try ProviderId.named(id))).modelChoices()
  })
  /// "Draw thoughts": the Agent's thinking summarized for the canvas (extra tokens).
  @HostStorage(ThoughtSummarizer.defaultsKey) private var drawThoughts = false
  @HostStorage("agent.drawThoughtsAsked") private var drawThoughtsAsked = false
  @State private var askThoughts = false
  @State private var skillQuery: String?
  /// The highlighted Skill candidate (↑ / ↓, Return or Tab takes it).
  @State private var skillIndex = 0
  /// The highlighted slash command while `/name` is being typed.
  @State private var commandIndex = 0
  @State private var foldersToAttach: [URL]?
  /// The conversation is taller than its area (only then a scroll bar shows).
  @State private var overflows = false
  @State private var follow = ChatFollow()
  @State private var scrollPosition = ScrollPosition(edge: .bottom)
  @FocusState private var inputFocused: Bool
  /// The input box's width, for the text's lines.
  @State private var composerWidth: CGFloat = 320
  @State private var flashing = false

  var body: some View {
    VStack(spacing: 0) {
      if detached {
        ChatHeader(chat: chat, showList: $showList, detached: true)
          .padding(.horizontal, 10).padding(.vertical, 7)
        Divider()
      }
      if showList { sessionList } else { conversation }
    }
    .background(Color(nsColor: .windowBackgroundColor))
    .sheet(item: Binding(get: { detached ? chat.permissionPrompt : nil }, set: { _ in })) { p in
      PermissionPromptView(prompt: p) { allow, selected in chat.answerPermissions(id: p.id, allow: allow, selected: selected) }
    }
  }

  // MARK: - Session list

  private var sessionList: some View {
    List(chat.sessions) { s in
      Button {
        chat.select(s.id)
        showList = false
      } label: {
        VStack(alignment: .leading, spacing: 2) {
          Text(s.title).lineLimit(1).fontWeight(s.id == chat.currentId ? .semibold : .regular)
          Text("\(s.updatedAt.formatted(date: .abbreviated, time: .shortened)) · \(s.messages) 件").font(.caption).foregroundStyle(.secondary)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .contentShape(Rectangle())
      }
      .buttonStyle(.plain)
      .contextMenu { Button("削除", role: .destructive) { chat.delete(s.id) } }
    }
    .overlay { if chat.sessions.isEmpty { ContentUnavailableView("会話はまだありません", systemImage: "bubble.left") } }
  }

  // MARK: - Conversation

  private var conversation: some View {
    VStack(spacing: 0) {
      ScrollViewReader { proxy in
        ScrollView {
          LazyVStack(alignment: .leading, spacing: 12) {
            if chat.loading { ProgressView("会話を読み込んでいます…").controlSize(.small) }
            if chat.items.isEmpty && !chat.loading {
              VStack(alignment: .leading, spacing: 6) {
                Text(GuideController.shared.connected ? String(localized: "ツグミです。Workflow の相談・生成・編集も、使い方の質問もどうぞ。")
                                                       : String(localized: "Workflow の相談・生成・編集を依頼できます。")).font(.callout)
                Text("Card を右クリックして参照に追加、$ で Skill を選べます。").font(.caption).foregroundStyle(.secondary)
              }
              .padding(.top, 16)
            }
            ForEach(chat.items) { item in
              row(item).id(item.id)
                .background(alignment: .leading) {
                  // Tsugumi's bubble sent the user here: its answer is marked for a moment.
                  if flashing, item.id == chat.items.last(where: { $0.role == "assistant" })?.id {
                    RoundedRectangle(cornerRadius: 6).fill(TsugumiPalette.rufous.opacity(0.12)).padding(-6)
                      .overlay(alignment: .leading) { Rectangle().fill(TsugumiPalette.rufous).frame(width: 3).padding(.leading, -6) }
                      .transition(.opacity)
                  }
                }
            }
            if chat.busy { activity }
          }
          .padding(.horizontal, 14).padding(.vertical, 12)
          .frame(maxWidth: 720, alignment: .leading)
        }
        .scrollIndicators(overflows ? .automatic : .never)
        .onScrollGeometryChange(for: Bool.self) { g in g.contentSize.height > g.containerSize.height + 1 } action: { _, v in overflows = v }
        // Opens at the newest message and keeps it, whatever changes the height
        // (messages, Markdown and math measured, the composer, the panel's width),
        // until the reader scrolls up.
        .defaultScrollAnchor(.bottom, for: .initialOffset)
        .scrollPosition($scrollPosition)
        .onScrollGeometryChange(for: ChatFollow.View.self) { g in
          ChatFollow.View(top: g.visibleRect.minY, bottom: g.visibleRect.maxY, content: g.contentSize.height)
        } action: { _, now in
          if follow.update(now) { scrollPosition.scrollTo(edge: .bottom) }
        }
        .onScrollPhaseChange { _, phase in
          follow.readerScrolling = phase == .interacting || phase == .decelerating
          // (rows measured while the reader's hand was on it left the end further away)
          if phase == .idle, follow.following { scrollPosition.scrollTo(edge: .bottom) }
        }
        .onAppear { followEnd() }
        .onChange(of: chat.currentId) { followEnd() }
        // (the inspector keeps its views while closed: nothing appears again)
        .onChange(of: shown) { if shown { followEnd() } }
        .onChange(of: chat.items.last.flatMap { $0.role == "user" ? $0.id : nil }) { _, sent in
          if sent != nil { followEnd() }
        }
        .onChange(of: GuideController.shared.chatFlash) { _, d in
          guard d != nil, GuideController.shared.speakingChat === chat, let last = chat.items.last(where: { $0.role == "assistant" }) else { return }
          withAnimation { proxy.scrollTo(last.id, anchor: .top) }
          withAnimation(.easeOut(duration: 0.2)) { flashing = true }
          Task { @MainActor in
            try? await Task.sleep(for: .seconds(2))
            withAnimation(.easeOut(duration: 0.6)) { flashing = false }
          }
        }
      }
      if let s = chat.status {
        HStack(spacing: 6) {
          Label(s.message, systemImage: s.symbol)
            .font(.caption).foregroundStyle(s.color).lineLimit(statusExpanded ? nil : 3).textSelection(.enabled)
          if s.message.contains("\n") || s.message.count > 200 {
            Button(statusExpanded ? "折りたたむ" : "全文を表示") { statusExpanded.toggle() }
              .controlSize(.small).buttonStyle(.link)
          }
          Spacer()
          if chat.usageLimited {
            Button("Manage usage") { NSWorkspace.shared.open(ChatGPTAuth.usageURL) }.controlSize(.small).buttonStyle(.borderedProminent)
          } else if chat.contextFull {
            Button("新しい会話") { chat.newSession() }.controlSize(.small).buttonStyle(.borderedProminent)
          } else if chat.failed { Button("再試行") { chat.retry() }.controlSize(.small) }
          if !chat.ready && !chat.loading { Button("再読込") { chat.retryLoad() }.controlSize(.small) }
          if chat.interrupted && !chat.busy { Button("再開") { chat.resume() }.controlSize(.small) }
          if chat.canContinue && !chat.busy { Button("続ける") { chat.continueWork() }.controlSize(.small) }
        }
        .padding(.horizontal, 12).padding(.vertical, 5)
      }
      if !detached { ChatChoices(chat: chat, tab: tab) }
      composer
    }
  }

  private func followEnd() {
    follow.restart()
    scrollPosition.scrollTo(edge: .bottom)
  }

  /// What the agent is doing right now (no internal reasoning, only the step).
  private var activity: some View {
    HStack(spacing: 6) {
      ProgressView().controlSize(.small)
      Text(currentStep).font(.caption).foregroundStyle(.secondary).lineLimit(1)
    }
  }

  private var currentStep: String {
    if let step = chat.items.last(where: { $0.presentation?.kind == .step && $0.presentation?.state == .running })?.presentation {
      return AppPreferences.Language.running == .en ? step.summaryEn : step.summaryJa
    }
    if let t = chat.items.last(where: { $0.role == "tool" && $0.tool?.ok == nil }), let name = t.tool?.name {
      return ToolStep(name: name, args: t.text).running
    }
    if chat.items.last?.role == "assistant" { return String(localized: "回答を書いています…") }
    return String(localized: "考えています…")
  }

  private var composer: some View {
    VStack(alignment: .leading, spacing: 6) {
      if !chat.folders.isEmpty {
        ScrollView(.horizontal, showsIndicators: false) {
          HStack {
            ForEach(chat.folders, id: \.self) { f in
              HStack(spacing: 3) {
                Image(systemName: "folder").font(.caption2)
                Text(chat.folders.filter { ($0 as NSString).lastPathComponent == (f as NSString).lastPathComponent }.count > 1
                     ? f : (f as NSString).lastPathComponent).font(.caption)
                ReadOnlyMark(why: String(localized: "読み取り専用で共有しています。Agent だけが読みます。"))
                Button { chat.detach(folder: f) } label: { Image(systemName: "xmark.circle.fill") }
                  .buttonStyle(.borderless).font(.caption)
                  .disabled(chat.attaching)
                  .help("添付を外す")
              }
              .help(f)
              .padding(.horizontal, 6).padding(.vertical, 2)
              .background(Color.secondary.opacity(0.12), in: Capsule())
            }
          }
        }
      }
      if !chat.references.isEmpty {
        ScrollView(.horizontal, showsIndicators: false) {
          HStack {
            ForEach(chat.references) { r in
              HStack(spacing: 3) {
                Image(systemName: "paperclip").font(.caption2)
                Text(r.displayLabel(session)).font(.caption)
                Button { chat.references.removeAll { $0 == r } } label: { Image(systemName: "xmark.circle.fill") }
                  .buttonStyle(.borderless).font(.caption)
                  .help("参照を外す")
              }
              .padding(.horizontal, 6).padding(.vertical, 2)
              .background(Color.accentColor.opacity(0.12), in: Capsule())
            }
          }
        }
      }
      if !commandMatches.isEmpty {
        VStack(alignment: .leading, spacing: 0) {
          ForEach(commandMatches) { c in
            Button { insertCommand(c) } label: {
              VStack(alignment: .leading) {
                Text(c.usage).font(.callout.monospaced())
                Text(c.description).font(.caption).foregroundStyle(.secondary).lineLimit(1)
              }
              .frame(maxWidth: .infinity, alignment: .leading)
              .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .padding(.horizontal, 6).padding(.vertical, 3)
            .background(c == highlightedCommand ? Color.accentColor.opacity(0.18) : .clear, in: RoundedRectangle(cornerRadius: 4))
          }
        }
        .background(.background.secondary, in: RoundedRectangle(cornerRadius: 6))
      }
      if skillQuery != nil {
        let matches = skillMatches
        VStack(alignment: .leading, spacing: 0) {
          if matches.isEmpty {
            Text(chat.skills.isEmpty ? "Skill がありません（設定 > Skills でフォルダを追加、またはプロジェクトの skills/）" : "一致する Skill はありません")
              .font(.caption).foregroundStyle(.secondary).padding(6)
          }
          ForEach(Array(matches.enumerated()), id: \.element.id) { i, s in
            Button { insertSkill(s) } label: {
              VStack(alignment: .leading) {
                Text("$" + s.name).font(.callout.monospaced())
                Text("\(s.description) · \(s.source)").font(.caption).foregroundStyle(.secondary).lineLimit(1)
              }
              .frame(maxWidth: .infinity, alignment: .leading)
              .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .padding(.horizontal, 6).padding(.vertical, 3)
            .background(i == skillIndex ? Color.accentColor.opacity(0.18) : .clear, in: RoundedRectangle(cornerRadius: 4))
          }
        }
        .background(.background.secondary, in: RoundedRectangle(cornerRadius: 6))
      }
      // A pill: "+", the text, send. Text beyond its one line: a rounded box,
      // the text over a row with "+" and send.
      let multiline = composerMultiline
      let textHeight = inputHeight(multiline: multiline)
      ComposerLayout(multiline: multiline, spacing: Self.composerSpacing) {
        Menu {
          Button("選択した Card を参照に追加") { if let tab { for k in tab.selection.sorted() { chat.addReference(.card(k)) } } }
            .disabled(tab?.selection.isEmpty ?? true)
          Button("フォルダを添付…") { chooseFolder() }
            .disabled(chat.attaching || !session.connected)
        } label: { Image(systemName: chat.attaching ? "hourglass" : "plus") }
          .menuStyle(.borderlessButton).menuIndicator(.hidden).fixedSize()
          .frame(width: Self.composerButton, height: Self.composerButton)
          .contentShape(Circle())
          .help("参照・フォルダを添付")
          .accessibilityLabel("参照・フォルダを添付")
        // Starts one line high and grows with the text (up to a limit).
        ZStack(alignment: multiline ? .topLeading : .leading) {
          // Gone while typing (and while an input method composes, which the
          // text binding does not see yet).
          if input.isEmpty && !inputFocused {
            Text("メッセージ（\(prefs.sendKey == .returnKey ? "Return" : "⌘Return") で送信）")
              .lineLimit(1)
              .font(.body).foregroundStyle(.tertiary).padding(.leading, 5)
              .allowsHitTesting(false)
          }
          TextEditor(text: $input)
            .font(.body)
            .scrollContentBackground(.hidden)
            .frame(height: min(160, textHeight))
            .scrollIndicators(textHeight > 160 ? .automatic : .never)
            .focused($inputFocused)
            .onChange(of: input) { updateSkillQuery(); commandIndex = 0 }
            .onKeyPress(.return, phases: .down) { press in
              let cmd = press.modifiers.contains(.command), shift = press.modifiers.contains(.shift)
              if !cmd && !shift, let s = highlightedSkill {
                insertSkill(s)
                return .handled
              }
              if !cmd && !shift, let c = highlightedCommand, input != "/" + c.name.rawValue {
                insertCommand(c)
                return .handled
              }
              // ⌘Return always sends; Return too with the standard setting; ⇧Return is a new line.
              let sends = cmd || (prefs.sendKey == .returnKey && !shift)
              if sends {
                send()
                return .handled
              }
              return .ignored
            }
            .onKeyPress(.tab) {
              if let c = highlightedCommand {
                insertCommand(c)
                return .handled
              }
              guard let s = highlightedSkill else { return .ignored }
              insertSkill(s)
              return .handled
            }
            .onKeyPress(.upArrow) {
              if !commandMatches.isEmpty {
                commandIndex = (commandIndex + commandMatches.count - 1) % commandMatches.count
                return .handled
              }
              guard skillQuery != nil, !skillMatches.isEmpty else { return .ignored }
              skillIndex = (skillIndex + skillMatches.count - 1) % skillMatches.count
              return .handled
            }
            .onKeyPress(.downArrow) {
              if !commandMatches.isEmpty {
                commandIndex = (commandIndex + 1) % commandMatches.count
                return .handled
              }
              guard skillQuery != nil, !skillMatches.isEmpty else { return .ignored }
              skillIndex = (skillIndex + 1) % skillMatches.count
              return .handled
            }
            .onKeyPress(.escape) {
              guard skillQuery != nil else { return .ignored }
              skillQuery = nil
              return .handled
            }
        }
        .padding(.horizontal, multiline ? Self.composerTextInset : 0)
        if chat.busy {
          Button(action: chat.cancel) {
            Image(systemName: "stop.fill").font(.system(size: 10, weight: .bold))
              .foregroundStyle(.white)
              .frame(width: Self.composerButton, height: Self.composerButton)
              .background(Circle().fill(Color.accentColor))
              .contentShape(Circle())
          }
          .buttonStyle(.plain)
          .help("回答を停止（Workflow の実行は止まりません）")
          .accessibilityLabel("回答を停止")
        } else {
          Button(action: send) {
            Image(systemName: "arrow.up").font(.system(size: 13, weight: .bold))
              .foregroundStyle(.white)
              .frame(width: Self.composerButton, height: Self.composerButton)
              .background(Circle().fill(canSend ? Color.accentColor : Color.secondary.opacity(0.35)))
              .contentShape(Circle())
          }
          .buttonStyle(.plain)
          .disabled(!canSend)
          .help(prefs.sendKey == .returnKey ? "送信（Return）" : "送信（⌘Return）")
          .accessibilityLabel("送信")
        }
      }
      .padding(.horizontal, Self.composerPadding)
      .padding(.top, multiline ? 8 : Self.composerPadding).padding(.bottom, Self.composerPadding)
      .background(.background, in: composerShape(multiline))
      .overlay(composerShape(multiline).strokeBorder(.secondary.opacity(inputFocused ? 0.5 : 0.25)))
      .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { composerWidth = $0 }
      // The conversation's settings, as quiet text under the input (menus, not pop-up boxes).
      HStack(spacing: 10) {
        Button { modelMenu.show() } label: {
          HStack(spacing: 3) {
            Text(modelLabel).lineLimit(1)
            Image(systemName: "chevron.down").font(.system(size: 8, weight: .semibold))
          }
          .font(.caption)
          .foregroundStyle(.secondary)
          .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .layoutPriority(1)
        .background(ModelMenuAnchor(menu: modelMenu))
        .disabled(!chat.provider.isRemote)
        .help("モデル（接続先: \(chat.provider.name)）")
        thoughtsToggle
        Spacer(minLength: 0)
        ContextGauge(context: chat.context)
      }
      .padding(.horizontal, 12)
    }
    .padding(10)
    .task {
      modelMenu.beforeOpen = {
        await chat.refreshModelSettings()
        showConnections(chatGPT: connections.contains { $0.id == "chatgpt" })
      }
      modelMenu.onOpen = { refreshModels() }
      modelMenu.onChoose = { provider, m in choose(provider, m) }
      UIScript.shared.modelMenu = modelMenu
      modelMenu.onEffort = { level in
        CorePreferences.shared.set(level, forKey: AgentSettings.effortKey)
        showChoices()
      }
      modelMenu.onFast = { on in
        CorePreferences.shared.set(on ? AgentSettings.current().model : "", forKey: AgentSettings.fastModelKey)
        showChoices()
      }
      await loadModels()
      await chat.refreshModelBinding()
    }
    .onChange(of: shown) { if shown { Task { await chat.refreshModelSettings() } } }
    .onReceive(NotificationCenter.default.publisher(for: .chatDraft)) { input = ($0.object as? String) ?? "" }
    .onReceive(NotificationCenter.default.publisher(for: NSWindow.didBecomeKeyNotification)) { notification in
      guard let window = notification.object as? NSWindow, window === modelMenu.anchor?.window else { return }
      Task { await chat.refreshModelSettings() }
    }
    .onDisappear {
      modelMenu.beforeOpen = nil
      modelMenu.onOpen = nil
      modelMenu.onChoose = nil
      modelMenu.onEffort = nil
      modelMenu.onFast = nil
    }
    // Settings > API switched the connection (ChatGPT, OpenAI, Anthropic): its model and list.
    .onChange(of: providerSetting) { Task { await loadModels() } }
    .onChange(of: chat.displayedProvider) { showConnections(chatGPT: connections.contains { $0.id == "chatgpt" }) }
    .confirmationDialog("思考の過程を描きますか？", isPresented: $askThoughts) {
      Button("描く") { drawThoughtsAsked = true; drawThoughts = true }
      Button("キャンセル", role: .cancel) {}
    } message: {
      Text("Agent の発言とツールの結果を、数秒ごとに小さなモデル（\(ThoughtSummarizer.config()?.model ?? "なし")、接続先: \(chat.provider.name)）に送って要約し、Canvas の鶫の吹き出しに出します。Agent とは別に token を使います。オフにすると、吹き出しはツール呼び出しから作る短い文だけになります。")
    }
    .confirmationDialog("フォルダを添付しますか？", isPresented: Binding(get: { foldersToAttach != nil }, set: { if !$0 { foldersToAttach = nil } }),
                        presenting: foldersToAttach) { urls in
      Button("添付（環境を再起動）") { Task { await chat.attach(folders: urls) } }
      Button("キャンセル", role: .cancel) {}
    } message: { urls in
      Text("「\(urls.map(\.path).joined(separator: "\n"))」を読み取り専用で実行環境に共有し、Agent が読めるようにします。Agent が読んだファイルの中身は、接続先（\(chat.provider.name)）に送られます。共有のため実行環境を再起動します（実行中の Run は止まります）。")
    }
  }

  private func chooseFolder() {
    let panel = NSOpenPanel()
    panel.canChooseDirectories = true
    panel.canChooseFiles = false
    panel.allowsMultipleSelection = true
    panel.message = String(localized: "チャットに添付するフォルダ（中身は Agent が読み、接続先に送られます）")
    if panel.runModal() == .OK, !panel.urls.isEmpty { foldersToAttach = panel.urls }
  }

  private static let composerButton: CGFloat = 26
  private static let composerSpacing: CGFloat = 6
  private static let composerPadding: CGFloat = 4
  /// The text's inset in the rounded box (none in the pill: "+" and send are beside it).
  private static let composerTextInset: CGFloat = 5
  /// The text editor's own margins around its lines.
  private static let editorMargins: CGFloat = 10

  /// The width the text's lines have: beside "+" and send in the pill, or the box's whole width.
  private func lineWidth(multiline: Bool) -> CGFloat {
    let inner = composerWidth - 2 * Self.composerPadding - Self.editorMargins
    return max(40, multiline ? inner - 2 * Self.composerTextInset : inner - 2 * (Self.composerButton + Self.composerSpacing))
  }

  private static let inputFont = NSFont.preferredFont(forTextStyle: .body)

  private static let inputLineHeight = NSLayoutManager().defaultLineHeight(for: inputFont)

  private var composerMultiline: Bool {
    input.contains("\n") || (input as NSString).size(withAttributes: [.font: Self.inputFont]).width > lineWidth(multiline: false)
  }

  private func inputHeight(multiline: Bool) -> CGFloat {
    guard multiline else { return Self.inputLineHeight }
    // Give a trailing empty line its insertion point when measuring the editor.
    let text = input.hasSuffix("\n") ? input + "\u{200B}" : input
    let bounds = (text as NSString).boundingRect(
      with: CGSize(width: lineWidth(multiline: true), height: .greatestFiniteMagnitude),
      options: [.usesLineFragmentOrigin, .usesFontLeading], attributes: [.font: Self.inputFont])
    return max(Self.inputLineHeight, ceil(bounds.height))
  }

  private var canSend: Bool {
    !input.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty && session.connected && chat.available && !chat.attaching
  }

  /// A capsule on one line (half its height), a large rounded rectangle on several.
  private func composerShape(_ multiline: Bool) -> RoundedRectangle {
    RoundedRectangle(cornerRadius: multiline ? 18 : (Self.composerButton + 2 * Self.composerPadding) / 2, style: .continuous)
  }

  @ViewBuilder private func row(_ item: ChatController.Item) -> some View {
    switch item.role {
    case "user":
      HStack {
        Spacer(minLength: 40)
        Text(item.text).textSelection(.enabled)
          .padding(.horizontal, 11).padding(.vertical, 7)
          .background(Color.accentColor.opacity(0.14), in: RoundedRectangle(cornerRadius: 12))
      }
      .opacity(item.archived ? 0.6 : 1)
    case "tool":
      ToolRow(item: item, tab: tab, session: session).opacity(item.archived ? 0.6 : 1)
    case "step", "helper":
      if let row = item.presentation { StructuredChatRow(row: row, tab: tab, session: session) }
    case "note":
      Label(item.text, systemImage: item.presentation?.name == "run_ended" ? "flag.checkered" : "rectangle.compress.vertical")
        .font(.caption).foregroundStyle(.secondary)
        .frame(maxWidth: .infinity)
    default:
      if chat.busy && item.id == chat.items.last?.id {
        StreamingText(text: item.text)
      } else {
        ChatMarkdown(text: item.text).modifier(EvidenceMarkup(text: item.text, session: session, tab: tab)).opacity(item.archived ? 0.6 : 1)
        if !item.archived {
          ForEach(ChatFinding.list(item.text)) { finding in
            HStack {
              Text("\(finding.target.file ?? ""):\(finding.target.lineStart ?? 1)-\(finding.target.lineEnd ?? 1)").font(.caption)
              Button("指摘をコメントに残す") { session.performCardEdit { try await session.addComment(key(finding.target.card!), finding.text, finding: true) } }.disabled(!session.isEditable)
            }
          }
        }
      }
    }
  }

  private func send() {
    let text = input
    guard !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty, !chat.busy, chat.ready, !chat.attaching, session.connected else { return }
    if let slash = SlashCommand.parse(text) {
      runSlash(slash.name, slash.argument)
    } else {
      chat.send(text)
    }
    input = ""
    skillQuery = nil
  }

  /// A slash command: what its button or menu does, from the composer.
  private func runSlash(_ name: SlashCommand.Name, _ argument: String) {
    switch name {
    case .compact:
      chat.compact(focus: argument)
    case .run:
      switch argument {
      case "": RunActions.runAll(session)
      case "workflow": RunActions.runAll(session, reuseRecorded: false)
      case "experiment": RunActions.runAll(session, reuseRecorded: true)
      default: session.notice = .info(String(localized: "/run [workflow|experiment]"))
      }
    case .model:
      let models = connections.flatMap { c in c.models.map { (c.id, $0) } }
      if argument.isEmpty {
        let list = models.map { modelName($0.1) }.joined(separator: ", ")
        session.notice = .info(String(localized: "モデル: \(list)（/model 名前 で切り替え）"))
        return
      }
      guard let found = models.first(where: { $0.1 == argument || modelName($0.1) == argument }) else {
        session.notice = .error(String(localized: "モデル \(argument) はありません"))
        return
      }
      choose(found.0, found.1)
    }
  }

  private var commandMatches: [SlashCommand] { SlashCommand.candidates(input) }

  private var highlightedCommand: SlashCommand? {
    let m = commandMatches
    return m.isEmpty ? nil : m[min(commandIndex, m.count - 1)]
  }

  private func insertCommand(_ c: SlashCommand) {
    input = "/\(c.name.rawValue) "
    commandIndex = 0
    inputFocused = true
  }

  private var skillMatches: [Skill] {
    guard let q = skillQuery else { return [] }
    return Array(chat.skills.filter { q.isEmpty || $0.name.localizedCaseInsensitiveContains(q) }.prefix(8))
  }

  private var highlightedSkill: Skill? {
    let m = skillMatches
    return m.isEmpty ? nil : m[min(skillIndex, m.count - 1)]
  }

  /// `$` at the start of the word being typed opens the Skill picker.
  private func updateSkillQuery() {
    skillIndex = 0
    guard let last = input.split(separator: " ", omittingEmptySubsequences: false).last?
      .split(separator: "\n", omittingEmptySubsequences: false).last, last.hasPrefix("$") else {
      skillQuery = nil
      return
    }
    let q = String(last.dropFirst())
    skillQuery = chat.skills.contains { $0.name == q } ? nil : q
  }

  private func insertSkill(_ s: Skill) {
    if let r = input.range(of: "$" + (skillQuery ?? ""), options: .backwards) { input.replaceSubrange(r, with: "$\(s.name) ") }
    skillQuery = nil
    inputFocused = true
  }

  /// The connections set up, each with the models saved for it. Opening the
  /// panel reads account and key status from hostd only.
  private func loadModels() async {
    await CorePreferences.shared.reload()
    let accounts = await ChatGPTAuth.shared().accounts()
    for id in [ProviderId.anthropic, .openai, .chatgpt] {
      _ = try? await CoreHostClient.shared.storedModels(id)
    }
    showConnections(chatGPT: accounts.contains { $0.active && $0.signedIn && $0.planEnabled })
  }

  /// Everything saved, on the panel and in the menu. Without waiting for
  /// anything, as the main actor does not run while the menu is open.
  private func showConnections(chatGPT: Bool) {
    let current = model
    let names = Dictionary(ModelCatalogSnapshot.shared.models("chatgpt").map { ($0.id, $0.name) }, uniquingKeysWith: { a, _ in a })
    var out: [Connection] = []
    func add(_ provider: ProviderId, _ name: String) {
      let id = provider.name
      let chosen = AgentSettings.config(for: provider).model
      let listed = ModelCatalogSnapshot.shared.models(id).map(\.id)
      out.append(Connection(id: id, name: name, models: Array(Set(listed + [chosen] + (id == displayedProviderID ? [current] : []))).sorted()))
    }
    if ProviderCredentials.exists(.anthropic) { add(.anthropic, "Anthropic API") }
    if ProviderCredentials.exists(.openai) { add(.openai, "OpenAI API") }
    if chatGPT || (chat.busy && chat.displayedProvider.provider == .chatgpt) { add(.chatgpt, String(localized: "ChatGPT プラン")) }
    if providerSetting == "fixture" { add(.fixture, "Local fixture") }
    modelNames = names
    connections = out
    modelMenu.setContents(connections: out, provider: displayedProviderID, model: current, names: names)
    showChoices()
  }

  /// What the requests carry, in the menu.
  private func showChoices() {
    let c = chat.displayedProvider
    modelMenu.setChoices(effort: c.effort, fast: c.fast)
  }

  /// The model with what its requests carry beyond the defaults.
  private var modelLabel: String {
    let c = chat.displayedProvider
    return ([modelName(model), c.effort, c.fast ? "Fast" : nil] as [String?]).compactMap { $0 }.joined(separator: " · ")
  }

  /// The menu opened: the models of every connection are listed again. It
  /// shows the saved lists at once, and each new list when it comes; a
  /// connection that fails or is slow keeps what it has.
  private func refreshModels() {
    UIScript.shared.say("model menu opened")
    let wasOn = connections.contains { $0.id == "chatgpt" }
    let lists = modelLists
    let show = showConnections
    Task.detached {
      for id in [ProviderId.anthropic, .openai, .chatgpt] {
        _ = try? await CoreHostClient.shared.storedModels(id)
      }
      for config in [ProviderConfig.anthropic, .openAI, .chatGPT] {
        _ = try? await CoreHostClient.shared.usable(config)
      }
      let accounts = await ChatGPTAuth.shared().accountsWithoutAsking()
      // A record that cannot be read without asking says nothing: the connection stays as it was.
      let chatGPT = accounts.map { $0.contains { $0.active && $0.signedIn && $0.planEnabled } } ?? wasOn
      onMainWhileMenuTracks {
        show(chatGPT)
        var ids = [ProviderId.anthropic, .openai].filter { ProviderCredentials.exists($0) }.map(\.name)
        if chatGPT { ids.append("chatgpt") }
        lists.refresh(ids) { id, outcome in
          UIScript.shared.say("model list \(id): \(outcome)")
          show(chatGPT)
        }
      }
    }
  }

  /// A model of a connection chosen in the menu: that connection is used from now on.
  private func choose(_ provider: String, _ m: String) {
    guard let id = ProviderId(name: provider) else { return }
    CorePreferences.shared.set(m, forKey: AgentSettings.modelKey(id))
    providerSetting = provider
    showConnections(chatGPT: connections.contains { $0.id == "chatgpt" })
    GuideController.shared.refreshAvailability()
  }

  private func modelName(_ m: String) -> String { modelNames[m] ?? m }

  /// "Draw thoughts": on, a small model writes what the Agent is thinking
  /// for the tsugumi's bubble (asks once before the first time).
  private var thoughtsToggle: some View {
    Button {
      if drawThoughts { drawThoughts = false } else if drawThoughtsAsked { drawThoughts = true } else { askThoughts = true }
    } label: {
      HStack(spacing: 3) {
        Image(systemName: drawThoughts ? "bubble.left.and.text.bubble.right.fill" : "bubble.left.and.text.bubble.right")
        Text("思考の過程を描く").lineLimit(1)
      }
      .font(.caption)
      .foregroundStyle(drawThoughts ? Color.accentColor : .secondary)
      .contentShape(Rectangle())
    }
    .buttonStyle(.plain)
    .disabled(ThoughtSummarizer.config() == nil)
    .help(drawThoughts
      ? String(localized: "思考の過程を描く: オン（使った token: 入力 \(chat.thoughts.usage.inputTokens)、出力 \(chat.thoughts.usage.outputTokens)）")
      : String(localized: "思考の過程を描く: Agent の考えを要約して Canvas に出します（追加の token を使います）"))
    .accessibilityLabel("思考の過程を描く")
  }
}

/// A tool call in words: what is being done and on which Card or file.
struct ToolStep {
  let name: String
  let args: String
  var display: (CardKey) -> String = { $0 }

  private var target: String? {
    if let card { return display(card) }
    guard let v = try? JSONValue.parse(args.components(separatedBy: "\n→ ").first ?? args) else { return nil }
    if let c = v["card"]?.array?.compactMap(\.string), !c.isEmpty { return c.joined(separator: "/") }
    if let c = v["card"]?["segments"]?.array?.compactMap(\.string), !c.isEmpty { return c.joined(separator: "/") }
    if let c = v["card"]?.string { return c }
    return v["path"]?.string ?? v["definition"]?.string ?? v["query"]?.string
  }

  var card: CardKey? {
    guard let v = try? JSONValue.parse(args.components(separatedBy: "\n→ ").first ?? args) else { return nil }
    if let c = v["card"]?.array?.compactMap(\.string), !c.isEmpty { return key(c) }
    // (a CardPath as the model writes it)
    if let c = v["card"]?["segments"]?.array?.compactMap(\.string), !c.isEmpty { return key(c) }
    return v["card"]?.string
  }

  /// What the save did to the comments on Cards, one line each.
  var savedComments: [String] {
    guard let from = args.range(of: "\n→ comments: "), let end = args[from.upperBound...].firstIndex(of: "\n"),
          let list = (try? JSONValue.parse(String(args[from.upperBound..<end])))?.array else { return [] }
    return list.map { c in
      var line = String(localized: "\(display(c["card"]?.string ?? "")) · コメントを\(CardComment.change(c["change"]?.string ?? "", by: c["by"]?.string)): \(c["text"]?.string ?? "")")
      if let r = c["resolution"]?.string, !r.isEmpty { line += " — " + r }
      let cards = c["cards"]?.array?.compactMap(\.string) ?? []
      if !cards.isEmpty { line += String(localized: "（変更した Card: \(cards.map(display).joined(separator: "、"))）") }
      return line
    }
  }

  private var verb: (running: String, done: String) {
    let n = name.lowercased()
    if n == "project_reload" { return (String(localized: "プロジェクトを再読込しています"), String(localized: "プロジェクトを再読込")) }
    if n == "project_shell" { return (String(localized: "シェルコマンドを実行しています"), String(localized: "シェルコマンドを実行")) }
    if n == "evaluate_nix" { return (String(localized: "Nix 式を評価しています"), String(localized: "Nix 式を評価")) }
    if n == "layout_arrange" || n == "layout_untangle" { return (String(localized: "配置を整えています"), String(localized: "配置を整理")) }
    if n == "project_cache_clear" { return (String(localized: "ビルドキャッシュを削除しています"), String(localized: "ビルドキャッシュを削除")) }
    if n == "version_find" { return (String(localized: "過去の試行を探しています"), String(localized: "過去の試行を探しました")) }
    if n == "version_checkout" { return (String(localized: "版を切り替えています"), String(localized: "版を切替")) }
    if n == "version_mark" { return (String(localized: "版を記録しています"), String(localized: "版を記録")) }
    if n == "card_id" { return (String(localized: "Card の識別子を予約しています"), String(localized: "Card の識別子を予約")) }
    if n == "artifact_list" { return (String(localized: "出力を一覧しています"), String(localized: "出力を一覧")) }
    if n == "project_file_list" { return (String(localized: "ファイルを一覧しています"), String(localized: "ファイルを一覧")) }
    if n == "demo_list" { return (String(localized: "デモを一覧しています"), String(localized: "デモを一覧")) }
    if n == "operation_approval" { return (String(localized: "操作の承認を待っています"), String(localized: "操作の承認")) }
    if n == "guide_show" { return (String(localized: "案内を表示しています"), String(localized: "案内を表示")) }
    if n == "delegate" { return (String(localized: "手分けして進めています"), String(localized: "手分けして進めました")) }
    if n == "web_search" { return (String(localized: "Web を検索しています"), String(localized: "Web を検索")) }
    if ["project_file_stat", "output_types", "version_graph", "version_canvas", "version_diff", "project_cache_usage"].contains(n) { return (String(localized: "確認しています"), String(localized: "確認")) }
    if n.contains("save") || n.contains("put") || n.contains("write") { return (String(localized: "変更を保存しています"), String(localized: "変更を保存")) }
    if n.contains("run") && !n.contains("status") { return (String(localized: "実行しています"), String(localized: "実行")) }
    if n.contains("read") || n.contains("inspect") || n.contains("get") { return (String(localized: "確認しています"), String(localized: "確認")) }
    if n.contains("log") { return (String(localized: "ログを読んでいます"), String(localized: "ログを確認")) }
    if n.contains("validate") || n.contains("check") { return (String(localized: "検証しています"), String(localized: "検証")) }
    if n.contains("format") { return (String(localized: "整形しています"), String(localized: "整形")) }
    if n.contains("status") || n.contains("record") || n.contains("history") { return (String(localized: "結果を確認しています"), String(localized: "結果を確認")) }
    return (String(localized: "\(name) を実行しています"), name)
  }

  var running: String { verb.running + (target.map { "（\($0)）" } ?? "") + "…" }
  var done: String { verb.done + (target.map { "（\($0)）" } ?? "") }
  /// The folded row: the verb, then what it acted on as written.
  var verbOnly: (running: String, done: String) { (verb.running + "…", verb.done) }
  var subject: String? {
    target ?? toolArgumentTarget(try? JSONValue.parse(args.components(separatedBy: "\n→ ").first ?? args))
  }
}

/// A helper at work (delegate): its name in its bird's colour and what it
/// does now, or how its work ended.
private struct StructuredChatRow: View {
  let row: ChatRow
  let tab: WorkflowTab?
  let session: ProjectSession
  private var english: Bool { AppPreferences.Language.running == .en }
  private var state: String {
    switch row.state {
    case .queued: return String(localized: "待機中")
    case .running: return String(localized: "作業中")
    case .completed: return String(localized: "終わりました")
    case .interrupted: return String(localized: "止めました")
    default: return String(localized: "失敗")
    }
  }
  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      if row.kind == .step || row.kind == .helper {
        DisclosureGroup {
          VStack(alignment: .leading, spacing: 8) {
            ForEach(row.children) { child in StructuredChatRow(row: child, tab: tab, session: session) }
            if !row.instruction.isEmpty {
              DisclosureGroup("指示の全文") {
                Text(row.instruction).font(.caption).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
              }
            }
          }.padding(.leading, 8)
        } label: {
          if row.kind == .step { Text(english ? row.summaryEn : row.summaryJa).font(.caption).foregroundStyle(row.failed > 0 ? .red : .secondary) }
          else { Text(row.name + " · " + state + (english ? row.summaryEn : row.summaryJa)).font(.caption.weight(.semibold)).foregroundStyle(row.failed > 0 ? .red : .primary) }
        }
        if row.kind == .helper {
          Text(helperScope(row.scope)).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
          if !row.text.isEmpty { ChatMarkdown(text: row.text).modifier(EvidenceMarkup(text: row.text, session: session, tab: tab)) }
        }
        // Unresolved failures remain visible even when the step is folded.
        ForEach(row.children.filter { $0.kind == .tool && $0.state == .failed }) { failure in
          Text(english ? failure.summaryEn : failure.summaryJa).font(.caption).foregroundStyle(.red).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
        }
      } else if row.kind == .tool {
        ToolRow(item: ChatController.presentedItem(row), tab: tab, session: session)
        if row.state == .recovered { Text("再試行で成功").font(.caption).foregroundStyle(.secondary) }
      } else {
        ChatMarkdown(text: row.text).modifier(EvidenceMarkup(text: row.text, session: session, tab: tab))
      }
      if !row.links.isEmpty {
        let text = row.links.map { "[\($0.title)](\($0.url))" }.joined(separator: " · ")
        ChatMarkdown(text: text).modifier(EvidenceMarkup(text: text, session: session, tab: tab))
      }
    }.opacity(row.archived ? 0.6 : 1)
  }
}

/// A folded tool step: one line saying what was done; details on demand.
struct ToolRow: View {
  let item: ChatController.Item
  let tab: WorkflowTab?
  let session: ProjectSession
  @State private var open = false

  /// A search's details with its sources as links (only http and https).
  static func linked(_ text: String) -> AttributedString {
    var out = AttributedString(text)
    guard let detector = try? NSDataDetector(types: NSTextCheckingResult.CheckingType.link.rawValue) else { return out }
    for m in detector.matches(in: text, range: NSRange(text.startIndex..., in: text)) {
      guard let url = m.url, ["http", "https"].contains(url.scheme?.lowercased() ?? ""),
            let r = Range(m.range, in: text), let a = Range(r, in: out) else { continue }
      out[a].link = url
    }
    return out
  }

  var body: some View {
    let step = ToolStep(name: item.tool?.name ?? "", args: item.text, display: { session.displayPath(path($0)) })
    let title = item.presentation.map { AppPreferences.Language.running == .en ? $0.summaryEn : $0.summaryJa } ?? ""
    VStack(alignment: .leading, spacing: 4) {
      HStack(spacing: 5) {
        // Stopped before its result came back: neither running nor failed.
        let interrupted = item.presentation?.state == .interrupted
        Group {
          if interrupted { Image(systemName: "pause.circle").foregroundStyle(.secondary) }
          else if item.tool?.ok == nil { ProgressView().controlSize(.mini) } else {
            Image(systemName: item.tool!.ok! ? "checkmark.circle" : "xmark.circle.fill")
              .foregroundStyle(item.tool!.ok! ? Color.secondary : Color.red)
          }
        }
        .frame(width: 14)
        let failed = item.tool?.ok == false && !interrupted
        let name = item.tool?.name ?? ""
        let row = name != "web_search" ? item.presentation : nil
        // A failure names its error; without one, the host's summary says what failed.
        let found = row.map { toolTrail(name: name, arguments: $0.arguments, result: $0.result, failed: failed) } ?? ""
        let trail = interrupted ? String(localized: "止めました")
          : !found.isEmpty ? found : failed ? (!title.isEmpty ? title : String(localized: "失敗")) : ""
        let subject = step.subject
        // A shell command reads as typed at a prompt.
        let verb = name == "project_shell" && subject != nil ? "$"
          : item.tool?.ok == nil && !interrupted ? step.verbOnly.running : step.verbOnly.done
        HStack(spacing: 4) {
          Text(verbatim: verb).layoutPriority(2)
          if let subject {
            // Shortened before how it ended, which says more.
            Text(verbatim: trail.isEmpty || subject.count <= 32 ? subject : subject.prefix(32) + "…")
              .font(.caption.monospaced()).foregroundStyle(failed ? Color.red : Color.primary)
              .layoutPriority(trail.isEmpty ? 0 : 1)
          }
          if !trail.isEmpty {
            Text(verbatim: "· " + trail).foregroundStyle(interrupted ? Color.secondary : Color.red)
          }
        }
        .font(.caption).foregroundStyle(failed ? .red : .secondary).lineLimit(1)
        .contentShape(Rectangle())
        .onTapGesture { open.toggle() }
        .help([verb, subject ?? "", trail].filter { !$0.isEmpty }.joined(separator: " "))
        if let k = step.card, let tab, session.instance(k) != nil {
          Button("Card を表示") {
            tab.enter(Array(path(k).dropLast()))
            tab.selection = [k]
            NotificationCenter.default.post(name: .canvasReveal, object: tab.id, userInfo: ["card": k])
          }
          .buttonStyle(.link).font(.caption)
        }
        Spacer()
        Button { open.toggle() } label: { Image(systemName: open ? "chevron.up" : "chevron.down").font(.caption2) }
          .buttonStyle(.borderless).foregroundStyle(.secondary)
          .help(open ? "詳細を閉じる" : "ツールの詳細")
      }
      ForEach(Array(step.savedComments.enumerated()), id: \.offset) { _, line in
        Text(verbatim: line)
          .font(.caption).foregroundStyle(.secondary).textSelection(.enabled)
          .padding(.leading, 19)
          .fixedSize(horizontal: false, vertical: true)
      }
      // The arguments and the result stay folded, failures included.
      if open {
        if item.tool?.name != "web_search", let row = item.presentation {
          ToolCallDetail(name: item.tool?.name ?? "", arguments: row.arguments, result: row.result,
                         failed: item.tool?.ok == false && row.state != .interrupted)
        } else {
          (item.tool?.name == "web_search" ? Text(Self.linked(item.text)) : Text(item.text))
            .font(.caption.monospaced()).textSelection(.enabled)
            .lineLimit(40)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(6)
            .background(.background.secondary, in: RoundedRectangle(cornerRadius: 6))
        }
      }
    }
  }
}

/// The answer being written: shown at a steady pace that catches up with
/// what arrived (no jumps of whole chunks), new blocks fading in.
struct StreamingText: View {
  let text: String
  @State private var shown = 0

  var body: some View {
    MarkdownView(text: String(text.prefix(shown)), fontSize: 13, codeTools: true, fadeIn: true)
      .frame(maxWidth: .infinity, alignment: .leading)
      .task(id: text.count) {
        // About 0.25 s to catch up with whatever arrived, a few characters per frame at least.
        while shown < text.count {
          let behind = text.count - shown
          shown = min(text.count, shown + max(2, behind / 15))
          try? await Task.sleep(for: .milliseconds(16))
          if Task.isCancelled { break }
        }
      }
  }
}

/// A finished answer as Markdown with math; very long answers are folded.
struct ChatMarkdown: View {
  let text: String
  @State private var expanded = false

  var body: some View {
    let long = text.count > 6000 && !expanded
    VStack(alignment: .leading, spacing: 8) {
      MarkdownView(text: long ? Self.fold(text) : text, fontSize: 13, codeTools: true)
      if long {
        Button("続きを表示") { expanded = true }.buttonStyle(.link).font(.caption)
      }
    }
    .frame(maxWidth: .infinity, alignment: .leading)
  }

  /// The first part of a long answer, cut between paragraphs (never inside code).
  static func fold(_ text: String) -> String {
    var out = ""
    var fence = false
    for line in text.components(separatedBy: "\n") {
      if line.hasPrefix("```") { fence.toggle() }
      out += line + "\n"
      if out.count > 4000 && !fence && line.trimmingCharacters(in: .whitespaces).isEmpty { break }
    }
    return out
  }
}

struct ChatCodeBlock: View {
  let code: String
  let language: String
  @State private var copied = false
  @State private var expanded = false

  var body: some View {
    let lines = code.components(separatedBy: "\n")
    let folded = lines.count > 30 && !expanded
    VStack(alignment: .leading, spacing: 0) {
      HStack {
        Text(language.isEmpty ? "code" : language).font(.caption2).foregroundStyle(.secondary)
        Spacer()
        Button(copied ? "コピーしました" : "コピー") {
          NSPasteboard.general.clearContents()
          NSPasteboard.general.setString(code, forType: .string)
          copied = true
        }
        .buttonStyle(.borderless).font(.caption2)
      }
      .padding(.horizontal, 8).padding(.vertical, 4)
      ScrollView(.horizontal, showsIndicators: false) {
        Text(folded ? lines.prefix(30).joined(separator: "\n") : code)
          .font(.system(size: 11.5, design: .monospaced))
          .textSelection(.enabled)
          .padding(.horizontal, 8).padding(.bottom, 6)
      }
      if folded {
        Button("残り \(lines.count - 30) 行を表示") { expanded = true }.buttonStyle(.link).font(.caption).padding([.horizontal, .bottom], 8)
      }
    }
    .background(.background.secondary, in: RoundedRectangle(cornerRadius: 8))
  }
}

/// The Cards a helper may read, change and run.
func helperScope(_ scope: ChatRow.Scope?) -> String {
  func list(_ cards: [String]?) -> String {
    guard let cards else { return String(localized: "制限なし") }
    return cards.isEmpty ? String(localized: "なし") : cards.joined(separator: ", ")
  }
  return [String(localized: "読む Card: \(list(scope?.read))"),
          String(localized: "変更する Card: \(list(scope?.write))"),
          String(localized: "実行する Card: \(list(scope?.run))")].joined(separator: ", ")
}

/// How full the model's context is: a ring filled to the share of the window
/// the latest request used, then the window's size ("200k", "1m").
struct ContextGauge: View {
  let context: ContextSize

  var body: some View {
    let window = context.windowTokens
    let fraction = window > 0 ? min(1, Double(context.tokens) / Double(window)) : 0
    let used = context.tokens.formatted(), total = window.formatted()
    let percent = "\(Int((fraction * 100).rounded()))%"
    HStack(spacing: 3) {
      ZStack {
        Circle().stroke(.tertiary, lineWidth: 1.5)
        Circle().trim(from: 0, to: fraction)
          .stroke(.secondary, style: StrokeStyle(lineWidth: 1.5, lineCap: .round))
          .rotationEffect(.degrees(-90))
      }
      .frame(width: 10, height: 10)
      Text(window > 0 ? Self.size(window) : "–").font(.caption).foregroundStyle(.tertiary)
    }
    .fixedSize()
    .help(window > 0 ? String(localized: "\(used) / \(total) トークン（\(percent)）") : "")
  }

  /// 1,000,000 as "1m", 200,000 as "200k".
  static func size(_ tokens: Int) -> String {
    if tokens < 1_000_000 { return "\(tokens / 1000)k" }
    let millions = Double(tokens) / 1_000_000
    return millions == millions.rounded() ? "\(Int(millions))m" : String(format: "%.1fm", millions)
  }
}
