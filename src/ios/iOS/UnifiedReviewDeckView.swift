import SwiftUI
import UIKit

private let unifiedFeelTags = [
  "good-direction", "too-crowded", "hard-to-read", "needs-polish", "love-this", "wrong-vibe",
]

struct UnifiedReviewDeckView: View {
  enum FilterKind: String, CaseIterable, Identifiable {
    case waiting = "Waiting"
    case later = "Later"
    case decided = "Decided"
    case all = "All"

    var id: String { rawValue }
  }

  private struct UndoEntry {
    let id: String
    let title: String
    let deadline: Date
  }

  @ObservedObject var apiClient: DesktopAPIClient
  @Binding var waitingCount: Int
  var routeKind: GatewayAutoConnector.RouteKind = .offline
  var isProbing: Bool = false
  var onReconnect: (() -> Void)? = nil
  var onScanQR: (() -> Void)? = nil
  var onOpenConnect: (() -> Void)? = nil
  var onOpenAnnotate: ((CanvasTarget) -> Void)? = nil
  var onOpenImGui: (() -> Void)? = nil

  @State private var items: [ReviewItem] = []
  @State private var listStats: (waiting: Int, deferred: Int, total: Int) = (0, 0, 0)
  @State private var filter: FilterKind = .waiting
  @State private var searchText = ""
  @State private var selectedItemId: String = ""
  @State private var selectedPreviewIndex: Int = 0
  @State private var showCompare: Bool = false
  @State private var compareBeforeImage: UIImage?
  @State private var compareAfterImage: UIImage?
  @State private var answersByItem: [String: [String: ReviewBoardAnswer]] = [:]
  @State private var commentsByItem: [String: String] = [:]
  @State private var tagsByItem: [String: Set<String>] = [:]
  @State private var activeBeatIndex: [String: Int] = [:]
  @State private var beatEditsByItem: [String: [String: [String]]] = [:]
  @State private var isLoading = false
  @State private var isSubmitting = false
  @State private var errorMessage: String?
  @State private var actionStatus: String?
  @State private var undoEntry: UndoEntry?
  @State private var showItemListSheet = false
  @State private var showClassicProposals = false
  @State private var showClassicBoards = false
  @State private var expandTechDetails = false

  private var filteredItems: [ReviewItem] {
    let q = searchText.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
    return items.filter { item in
      switch filter {
      case .waiting:
        if !item.waiting { return false }
      case .later:
        if item.state != "later" { return false }
      case .decided:
        if item.waiting || item.state == "later" || item.state == "archived" { return false }
      case .all:
        break
      }
      if q.isEmpty { return true }
      return item.title.lowercased().contains(q)
        || item.tldr.lowercased().contains(q)
        || item.ask.lowercased().contains(q)
        || item.id.lowercased().contains(q)
        || item.author.lowercased().contains(q)
    }
  }

  private var currentIndex: Int {
    let list = filteredItems
    if let idx = list.firstIndex(where: { $0.id == selectedItemId }) {
      return idx
    }
    return 0
  }

  private var currentItem: ReviewItem? {
    let list = filteredItems
    guard !list.isEmpty else { return nil }
    let idx = max(0, min(list.count - 1, currentIndex))
    return list[idx]
  }

  var body: some View {
    NavigationStack {
      Group {
        if !apiClient.isConnected {
          CompanionDisconnectedView(
            title: "Desktop Disconnected",
            systemImage: "tray.full.fill",
            subtitle: "Reconnect automatically or scan your Mac pairing QR to review proposals & boards.",
            isProbing: isProbing,
            onReconnect: onReconnect,
            onScanQR: onScanQR,
            onOpenConnect: onOpenConnect
          )
        } else {
          deckRootView
        }
      }
      .navigationTitle("Review Inbox")
      .navigationBarTitleDisplayMode(.inline)
      .searchable(text: $searchText, prompt: "Search items, rooms, or authors")
      .toolbar {
        ToolbarItemGroup(placement: .topBarLeading) {
          ConnectionRoutePill(route: routeKind, onTap: onOpenConnect)
          if apiClient.isConnected && !filteredItems.isEmpty {
            Button {
              showItemListSheet = true
            } label: {
              Image(systemName: "list.bullet")
            }
            .accessibilityLabel("Browse All Items")
          }
        }
        ToolbarItemGroup(placement: .topBarTrailing) {
          if let onOpenImGui {
            Button {
              onOpenImGui()
            } label: {
              Image(systemName: "macwindow")
            }
            .accessibilityLabel("Open Full ImGui Editor")
          }
          Menu {
            Button {
              showClassicBoards = true
            } label: {
              Label("Classic Review Boards", systemImage: "checklist.checked")
            }
            Button {
              showClassicProposals = true
            } label: {
              Label("Classic Queued Proposals", systemImage: "tray.full")
            }
          } label: {
            Image(systemName: "ellipsis.circle")
          }
        }
      }
      .task(id: apiClient.isConnected) {
        if apiClient.isConnected {
          await reload()
        }
      }
      .sheet(isPresented: $showItemListSheet) {
        itemPickerSheet
      }
      .sheet(isPresented: $showClassicProposals) {
        ProposalInboxView(
          apiClient: apiClient,
          waitingCount: .constant(0),
          routeKind: routeKind,
          isProbing: isProbing,
          onReconnect: onReconnect,
          onScanQR: onScanQR,
          onOpenConnect: onOpenConnect,
          onOpenAnnotate: onOpenAnnotate,
          onOpenImGui: onOpenImGui
        )
      }
      .sheet(isPresented: $showClassicBoards) {
        ReviewBoardsView(
          apiClient: apiClient,
          waitingCount: .constant(0),
          routeKind: routeKind,
          isProbing: isProbing,
          onReconnect: onReconnect,
          onScanQR: onScanQR,
          onOpenConnect: onOpenConnect,
          onOpenImGui: onOpenImGui
        )
      }
    }
  }

  @ViewBuilder
  private var deckRootView: some View {
    VStack(spacing: 0) {
      filterStrip
      if isLoading && items.isEmpty {
        Spacer()
        ProgressView("Loading unified inbox…")
        Spacer()
      } else if let item = currentItem {
        ScrollView {
          VStack(alignment: .leading, spacing: 14) {
            deckNavigationHeader(item: item)
            briefHeader(item: item)
            previewStage(item: item)
            if !item.questions.isEmpty {
              questionsSection(item: item)
            }
            if !item.storyBeats.isEmpty {
              storyBeatsSection(item: item)
            }
            tagsAndNoteSection(item: item)
            workspaceActionsSection(item: item)
            if let errorMessage, !errorMessage.isEmpty {
              Text(errorMessage)
                .font(.footnote)
                .foregroundStyle(.red)
                .padding(8)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color.red.opacity(0.1), in: RoundedRectangle(cornerRadius: 8))
            }
            if let actionStatus, !actionStatus.isEmpty {
              Text(actionStatus)
                .font(.footnote)
                .foregroundStyle(.green)
                .padding(8)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color.green.opacity(0.1), in: RoundedRectangle(cornerRadius: 8))
            }
            techDetailsSection(item: item)
          }
          .padding()
        }
        .refreshable {
          await reload()
        }

        if let undo = undoEntry, undo.deadline > Date() {
          undoToastBar(undo)
        }
        stickyDecisionBar(item: item)
      } else {
        Spacer()
        ContentUnavailableView(
          "Queue Clear",
          systemImage: "checkmark.seal.fill",
          description: Text("No review items match '\(filter.rawValue)'.")
        )
        if let undo = undoEntry, undo.deadline > Date() {
          undoToastBar(undo)
        }
        Spacer()
      }
    }
  }

  private var filterStrip: some View {
    ScrollView(.horizontal, showsIndicators: false) {
      HStack(spacing: 8) {
        ForEach(FilterKind.allCases) { f in
          Button {
            filter = f
            selectedPreviewIndex = 0
            showCompare = false
            expandTechDetails = false
            ensureValidSelection()
          } label: {
            Text(filterLabel(f))
              .font(.caption.weight(.semibold))
              .padding(.horizontal, 10)
              .padding(.vertical, 6)
              .background(
                filter == f ? Color.accentColor : Color(.secondarySystemBackground),
                in: Capsule()
              )
              .foregroundStyle(filter == f ? Color.white : Color.primary)
          }
          .buttonStyle(.plain)
        }
      }
      .padding(.horizontal)
      .padding(.vertical, 8)
    }
    .background(Color(.systemGroupedBackground))
  }

  private func filterLabel(_ f: FilterKind) -> String {
    switch f {
    case .waiting: return "Waiting (\(listStats.waiting))"
    case .later: return "Later (\(listStats.deferred))"
    case .decided: return "Decided"
    case .all: return "All (\(listStats.total))"
    }
  }

  @ViewBuilder
  private func deckNavigationHeader(item: ReviewItem) -> some View {
    let list = filteredItems
    HStack {
      Button {
        stepItem(-1)
      } label: {
        Label("Prev", systemImage: "chevron.left")
          .font(.subheadline.weight(.medium))
      }
      .disabled(list.count < 2)

      Spacer()
      Text("Item \(currentIndex + 1) of \(list.count)")
        .font(.caption.monospacedDigit())
        .foregroundStyle(.secondary)
      Spacer()

      Button {
        stepItem(1)
      } label: {
        Label("Next", systemImage: "chevron.right")
          .labelStyle(.titleAndIcon)
          .font(.subheadline.weight(.medium))
      }
      .disabled(list.count < 2)
    }
  }

  @ViewBuilder
  private func briefHeader(item: ReviewItem) -> some View {
    VStack(alignment: .leading, spacing: 8) {
      HStack(alignment: .top, spacing: 8) {
        Text(item.title)
          .font(.headline)
        Spacer()
        statusBadge(for: item)
      }

      HStack(spacing: 6) {
        pill(item.kind.uppercased(), color: .blue)
        if item.romDiff.sameHash {
          pill("Workbench · No Byte Diff", color: .gray)
        } else if item.romDiff.staleVsLive {
          pill("Behind Live ROM", color: .orange)
        } else if item.romDiff.applicable {
          pill("ROM Patch Ready", color: .green)
        }
        if !item.storyBeats.isEmpty {
          pill("\(item.storyBeats.count) Beats", color: .purple)
        }
      }

      if !item.tldr.isEmpty {
        Text(item.tldr)
          .font(.subheadline.weight(.medium))
      }

      if !item.changes.isEmpty {
        VStack(alignment: .leading, spacing: 4) {
          ForEach(item.changes, id: \.self) { bullet in
            HStack(alignment: .top, spacing: 6) {
              Text("•")
                .foregroundStyle(.secondary)
              Text(bullet)
                .font(.caption)
                .foregroundStyle(.secondary)
            }
          }
        }
      }

      Text(item.ask)
        .font(.subheadline.weight(.semibold))
        .padding(10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color.accentColor.opacity(0.12), in: RoundedRectangle(cornerRadius: 10))
    }
  }

  @ViewBuilder
  private func previewStage(item: ReviewItem) -> some View {
    let previews = item.previews
    let gallery = previews.map { BoardGalleryItem(relativePath: $0.url, caption: $0.caption) }

    VStack(alignment: .leading, spacing: 8) {
      if let ba = item.beforeAfter, !ba.before.isEmpty, !ba.after.isEmpty {
        HStack {
          Toggle("Before / After Slider", isOn: $showCompare)
            .font(.caption.weight(.semibold))
        }
      }

      if showCompare, let ba = item.beforeAfter {
        BeforeAfterImageView(
          beforeImage: compareBeforeImage,
          afterImage: compareAfterImage,
          beforeLabel: "Before",
          afterLabel: "After"
        )
        .frame(height: 270)
        .task(id: "\(item.id)-\(showCompare)") {
          await loadBeforeAfterImages(beforePath: ba.before, afterPath: ba.after)
        }
      } else if !previews.isEmpty {
        let clampedIdx = max(0, min(previews.count - 1, selectedPreviewIndex))
        let active = previews[clampedIdx]
        BoardRemoteImageView(
          apiClient: apiClient,
          relativePath: active.url,
          caption: active.caption,
          pixelArt: active.pixel,
          enableLightbox: true,
          galleryItems: gallery,
          galleryIndex: clampedIdx
        )
        .frame(height: 240)

        if !active.caption.isEmpty {
          Text(active.caption)
            .font(.caption)
            .foregroundStyle(.secondary)
        }

        if previews.count > 1 {
          ScrollView(.horizontal, showsIndicators: false) {
            HStack(spacing: 8) {
              ForEach(Array(previews.enumerated()), id: \.offset) { idx, preview in
                Button {
                  selectedPreviewIndex = idx
                } label: {
                  BoardRemoteImageView(
                    apiClient: apiClient,
                    relativePath: preview.url,
                    caption: preview.caption,
                    pixelArt: preview.pixel,
                    enableLightbox: false
                  )
                  .frame(width: 72, height: 54)
                  .overlay(
                    RoundedRectangle(cornerRadius: 8)
                      .stroke(idx == clampedIdx ? Color.accentColor : Color.clear, lineWidth: 2)
                  )
                }
                .buttonStyle(.plain)
              }
            }
          }
        }
      }
    }
  }

  @ViewBuilder
  private func questionsSection(item: ReviewItem) -> some View {
    VStack(alignment: .leading, spacing: 10) {
      ForEach(item.questions) { q in
        VStack(alignment: .leading, spacing: 6) {
          Text(q.prompt)
            .font(.subheadline.weight(.semibold))
          if q.kind == .text {
            TextField(
              q.placeholder.isEmpty ? "Type response…" : q.placeholder,
              text: textAnswerBinding(itemId: item.id, questionId: q.id)
            )
            .textFieldStyle(.roundedBorder)
          } else {
            ForEach(Array(q.options.enumerated()), id: \.element.id) { idx, opt in
              let isSelected = isOptionSelected(item: item, question: q, optionId: opt.id)
              Button {
                toggleOption(item: item, question: q, optionId: opt.id)
              } label: {
                HStack(alignment: .top, spacing: 8) {
                  Image(systemName: isSelected
                    ? (q.kind == .multi ? "checkmark.square.fill" : "largecircle.fill.circle")
                    : (q.kind == .multi ? "square" : "circle"))
                    .foregroundStyle(isSelected ? Color.accentColor : .secondary)
                  VStack(alignment: .leading, spacing: 2) {
                    HStack(spacing: 6) {
                      Text("\(idx + 1). \(opt.label)")
                        .font(.subheadline.weight(.medium))
                      if opt.recommended {
                        pill("Recommended", color: .green)
                      }
                    }
                    if !opt.detail.isEmpty {
                      Text(opt.detail)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    }
                  }
                  Spacer()
                }
                .padding(8)
                .background(
                  isSelected ? Color.accentColor.opacity(0.12) : Color(.secondarySystemBackground),
                  in: RoundedRectangle(cornerRadius: 8)
                )
              }
              .buttonStyle(.plain)
            }
          }
        }
        .padding(10)
        .background(Color(.tertiarySystemBackground), in: RoundedRectangle(cornerRadius: 10))
      }
    }
  }

  @ViewBuilder
  private func storyBeatsSection(item: ReviewItem) -> some View {
    let beats = item.storyBeats
    let idx = max(0, min(beats.count - 1, activeBeatIndex[item.id] ?? 0))
    let beat = beats[idx]

    VStack(alignment: .leading, spacing: 8) {
      Text("Story Beats (\(beats.count)) — SNES 21-Char Box")
        .font(.subheadline.weight(.semibold))

      ScrollView(.horizontal, showsIndicators: false) {
        HStack(spacing: 6) {
          ForEach(Array(beats.enumerated()), id: \.element.id) { bi, b in
            Button {
              activeBeatIndex[item.id] = bi
            } label: {
              Text("\(bi + 1). \(b.npc.isEmpty ? b.beatId : b.npc)")
                .font(.caption.weight(.semibold))
                .padding(.horizontal, 10)
                .padding(.vertical, 5)
                .background(
                  bi == idx ? Color.purple : Color(.secondarySystemBackground),
                  in: Capsule()
                )
                .foregroundStyle(bi == idx ? Color.white : Color.primary)
            }
            .buttonStyle(.plain)
          }
        }
      }

      if !beat.room.isEmpty || !beat.messageId.isEmpty {
        Text("\(beat.room) · \(beat.messageId) · \(beat.npc)")
          .font(.caption2)
          .foregroundStyle(.secondary)
      }

      ForEach(0..<3, id: \.self) { lineIdx in
        let binding = storyLineBinding(item: item, beat: beat, lineIdx: lineIdx)
        HStack {
          TextField("Line \(lineIdx + 1)", text: binding)
            .font(.system(.caption, design: .monospaced))
            .textFieldStyle(.roundedBorder)
          Text("\(binding.wrappedValue.count)/21")
            .font(.caption2.monospacedDigit())
            .foregroundStyle(binding.wrappedValue.count > 21 ? .orange : .secondary)
        }
      }
    }
    .padding(10)
    .background(Color(.tertiarySystemBackground), in: RoundedRectangle(cornerRadius: 10))
  }

  @ViewBuilder
  private func tagsAndNoteSection(item: ReviewItem) -> some View {
    let activeTags = tagsByItem[item.id] ?? []
    VStack(alignment: .leading, spacing: 8) {
      ScrollView(.horizontal, showsIndicators: false) {
        HStack(spacing: 6) {
          ForEach(unifiedFeelTags, id: \.self) { tag in
            let on = activeTags.contains(tag)
            Button {
              var next = tagsByItem[item.id] ?? []
              if on { next.remove(tag) } else { next.insert(tag) }
              tagsByItem[item.id] = next
            } label: {
              Text(tag)
                .font(.caption)
                .padding(.horizontal, 10)
                .padding(.vertical, 5)
                .background(on ? Color.accentColor : Color(.secondarySystemBackground), in: Capsule())
                .foregroundStyle(on ? Color.white : Color.primary)
            }
            .buttonStyle(.plain)
          }
        }
      }

      TextField(
        "Optional note or change request…",
        text: Binding(
          get: { commentsByItem[item.id] ?? "" },
          set: { commentsByItem[item.id] = $0 }
        ),
        axis: .vertical
      )
      .lineLimit(2...4)
      .textFieldStyle(.roundedBorder)
    }
  }

  @ViewBuilder
  private func workspaceActionsSection(item: ReviewItem) -> some View {
    ScrollView(.horizontal, showsIndicators: false) {
      HStack(spacing: 8) {
        Button {
          Task { await triggerPlaytest(item: item, target: "retroid") }
        } label: {
          Label("Retroid", systemImage: "gamecontroller.fill")
            .font(.caption.weight(.semibold))
        }
        .buttonStyle(.bordered)
        .disabled(!item.playtest.retroidSupported)

        Button {
          Task { await triggerPlaytest(item: item, target: "mac") }
        } label: {
          Label("Play Mac", systemImage: "play.fill")
            .font(.caption.weight(.semibold))
        }
        .buttonStyle(.bordered)
        .disabled(!item.playtest.available)

        Button {
          Task { await triggerOpenYaze(item: item) }
        } label: {
          Label(item.openInYaze.label, systemImage: "hammer.fill")
            .font(.caption.weight(.semibold))
        }
        .buttonStyle(.bordered)
      }
    }
  }

  @ViewBuilder
  private func techDetailsSection(item: ReviewItem) -> some View {
    DisclosureGroup("Technical details", isExpanded: $expandTechDetails) {
      VStack(alignment: .leading, spacing: 4) {
        if !item.boardId.isEmpty {
          detailRow("Board", item.boardId)
        }
        if !item.proposalIds.isEmpty {
          detailRow("Proposals", item.proposalIds.joined(separator: ", "))
        }
        if !item.techNotes.branch.isEmpty {
          detailRow("Branch", item.techNotes.branch)
        }
        if !item.romDiff.baselineSha256.isEmpty {
          detailRow("Baseline", String(item.romDiff.baselineSha256.prefix(12)))
        }
        if !item.romDiff.candidateSha256.isEmpty {
          detailRow("Candidate", String(item.romDiff.candidateSha256.prefix(12)))
        }
        if !item.techNotes.rawSummary.isEmpty {
          Text(item.techNotes.rawSummary)
            .font(.caption2)
            .foregroundStyle(.secondary)
            .padding(.top, 4)
        }
      }
      .padding(.top, 6)
    }
    .font(.caption.weight(.semibold))
    .padding(10)
    .background(Color(.secondarySystemBackground), in: RoundedRectangle(cornerRadius: 10))
  }

  private func detailRow(_ label: String, _ value: String) -> some View {
    HStack(alignment: .top) {
      Text(label)
        .font(.caption2.weight(.semibold))
        .foregroundStyle(.secondary)
        .frame(width: 72, alignment: .leading)
      Text(value)
        .font(.caption2.monospaced())
        .textSelection(.enabled)
    }
  }

  @ViewBuilder
  private func undoToastBar(_ undo: UndoEntry) -> some View {
    HStack {
      Text("Updated \(undo.title)")
        .font(.caption.weight(.semibold))
        .lineLimit(1)
      Spacer()
      Button("Undo") {
        Task { await undoLast(undo) }
      }
      .font(.caption.weight(.bold))
      .buttonStyle(.borderedProminent)
    }
    .padding(.horizontal, 14)
    .padding(.vertical, 8)
    .background(Color(.secondarySystemBackground))
  }

  @ViewBuilder
  private func stickyDecisionBar(item: ReviewItem) -> some View {
    HStack(spacing: 10) {
      Button {
        Task { await decide(item: item, decision: "approve") }
      } label: {
        Label("Approve", systemImage: "checkmark.circle.fill")
          .frame(maxWidth: .infinity)
      }
      .buttonStyle(.borderedProminent)
      .tint(.green)
      .disabled(isSubmitting)

      Button {
        Task { await decide(item: item, decision: "needs_changes") }
      } label: {
        Label("Changes", systemImage: "exclamationmark.bubble.fill")
      }
      .buttonStyle(.borderedProminent)
      .tint(.orange)
      .disabled(isSubmitting)

      Button {
        Task { await decide(item: item, decision: "later") }
      } label: {
        Text("Later")
      }
      .buttonStyle(.bordered)
      .disabled(isSubmitting)
    }
    .padding(.horizontal, 14)
    .padding(.vertical, 10)
    .background(.bar)
  }

  private var itemPickerSheet: some View {
    NavigationStack {
      List(filteredItems) { item in
        Button {
          selectedItemId = item.id
          selectedPreviewIndex = 0
          showCompare = false
          showItemListSheet = false
        } label: {
          HStack {
            VStack(alignment: .leading, spacing: 3) {
              Text(item.title)
                .font(.subheadline.weight(.semibold))
                .foregroundStyle(.primary)
              if !item.tldr.isEmpty {
                Text(item.tldr)
                  .font(.caption)
                  .foregroundStyle(.secondary)
                  .lineLimit(2)
              }
            }
            Spacer()
            if item.id == currentItem?.id {
              Image(systemName: "checkmark")
                .foregroundStyle(Color.accentColor)
            }
          }
        }
      }
      .navigationTitle("Items (\(filteredItems.count))")
      .toolbar {
        ToolbarItem(placement: .confirmationAction) {
          Button("Done") { showItemListSheet = false }
        }
      }
    }
  }

  private func statusBadge(for item: ReviewItem) -> some View {
    let text = item.waiting ? "Waiting" : (item.verdictStatus.isEmpty ? item.state : item.verdictStatus)
    let color: Color = item.waiting ? .orange : (item.verdictStatus == "needs_changes" ? .red : .green)
    return pill(text.replacingOccurrences(of: "_", with: " "), color: color)
  }

  private func pill(_ text: String, color: Color) -> some View {
    Text(text)
      .font(.caption2.weight(.bold))
      .padding(.horizontal, 8)
      .padding(.vertical, 3)
      .background(color.opacity(0.16), in: Capsule())
      .foregroundStyle(color)
  }

  // MARK: - State Helpers & Network

  private func ensureDefaultsLoaded(for item: ReviewItem) {
    if answersByItem[item.id] != nil { return }
    var dict: [String: ReviewBoardAnswer] = [:]
    let saved = item.boardFeedback?.answers ?? [:]
    for q in item.questions {
      if let existing = saved[q.id], existing.hasContent {
        dict[q.id] = existing
      } else if let def = q.defaultValue, !def.isEmpty {
        dict[q.id] = ReviewBoardAnswer(stringValue: def)
      } else if q.kind == .single, let rec = q.options.first(where: \.recommended) {
        dict[q.id] = ReviewBoardAnswer(stringValue: rec.id)
      }
    }
    answersByItem[item.id] = dict
  }

  private func isOptionSelected(item: ReviewItem, question: ReviewBoardQuestion, optionId: String) -> Bool {
    let ans = answersByItem[item.id]?[question.id] ?? item.boardFeedback?.answers[question.id]
    if question.kind == .multi {
      return ans?.multiValue?.contains(optionId) ?? false
    }
    if let val = ans?.stringValue, !val.isEmpty {
      return val == optionId
    }
    if let def = question.defaultValue, !def.isEmpty {
      return def == optionId
    }
    return question.options.first(where: \.recommended)?.id == optionId
  }

  private func toggleOption(item: ReviewItem, question: ReviewBoardQuestion, optionId: String) {
    ensureDefaultsLoaded(for: item)
    var map = answersByItem[item.id] ?? [:]
    if question.kind == .multi {
      var list = map[question.id]?.multiValue ?? []
      if let idx = list.firstIndex(of: optionId) {
        list.remove(at: idx)
      } else {
        list.append(optionId)
      }
      map[question.id] = ReviewBoardAnswer(multiValue: list)
    } else {
      map[question.id] = ReviewBoardAnswer(stringValue: optionId)
    }
    answersByItem[item.id] = map
  }

  private func textAnswerBinding(itemId: String, questionId: String) -> Binding<String> {
    Binding(
      get: { answersByItem[itemId]?[questionId]?.stringValue ?? "" },
      set: { val in
        var map = answersByItem[itemId] ?? [:]
        map[questionId] = ReviewBoardAnswer(stringValue: val)
        answersByItem[itemId] = map
      }
    )
  }

  private func storyLineBinding(item: ReviewItem, beat: ReviewItemStoryBeat, lineIdx: Int) -> Binding<String> {
    Binding(
      get: {
        let lines = beatEditsByItem[item.id]?[beat.id] ?? beat.lines
        return lineIdx < lines.count ? lines[lineIdx] : ""
      },
      set: { val in
        var itemMap = beatEditsByItem[item.id] ?? [:]
        var lines = itemMap[beat.id] ?? beat.lines
        while lines.count <= lineIdx { lines.append("") }
        lines[lineIdx] = val
        itemMap[beat.id] = lines
        beatEditsByItem[item.id] = itemMap
      }
    )
  }

  private func stepItem(_ delta: Int) {
    let list = filteredItems
    guard !list.isEmpty else { return }
    let next = (currentIndex + delta + list.count) % list.count
    selectedItemId = list[next].id
    selectedPreviewIndex = 0
    showCompare = false
    expandTechDetails = false
    errorMessage = nil
    actionStatus = nil
  }

  private func ensureValidSelection() {
    let list = filteredItems
    if list.isEmpty {
      selectedItemId = ""
    } else if !list.contains(where: { $0.id == selectedItemId }) {
      selectedItemId = list[0].id
    }
  }

  private func reload() async {
    isLoading = true
    errorMessage = nil
    defer { isLoading = false }
    do {
      let resp = try await apiClient.fetchReviewItems()
      items = resp.items
      listStats = (resp.waiting, resp.deferred, resp.total)
      waitingCount = resp.waiting
      for item in resp.items {
        ensureDefaultsLoaded(for: item)
      }
      ensureValidSelection()
    } catch {
      errorMessage = error.localizedDescription
    }
  }

  private func decide(item: ReviewItem, decision: String) async {
    let comment = (commentsByItem[item.id] ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
    let tags = Array(tagsByItem[item.id] ?? []).sorted()
    if decision == "needs_changes" && comment.isEmpty && tags.isEmpty {
      errorMessage = "Add a quick comment or select a tag when requesting changes."
      return
    }
    ensureDefaultsLoaded(for: item)
    let ansMap = answersByItem[item.id]
    var beatsPayload: [String: ReviewItemBeatEditPayload]? = nil
    if let edits = beatEditsByItem[item.id], !edits.isEmpty {
      var mapped: [String: ReviewItemBeatEditPayload] = [:]
      for (bid, lines) in edits {
        mapped[bid] = ReviewItemBeatEditPayload(
          lines: lines,
          decision: decision == "needs_changes" ? "needs_changes" : "canon_approval"
        )
      }
      beatsPayload = mapped
    }

    isSubmitting = true
    errorMessage = nil
    defer { isSubmitting = false }
    do {
      let listBefore = filteredItems
      let nextFallback = listBefore.first(where: { $0.id != item.id })?.id ?? ""
      let req = ReviewItemDecideRequest(
        decision: decision,
        comment: comment,
        tags: tags,
        answers: ansMap,
        storyBeats: beatsPayload
      )
      _ = try await apiClient.decideReviewItem(id: item.id, request: req)
      undoEntry = UndoEntry(id: item.id, title: item.title, deadline: Date().addingTimeInterval(6))
      if !nextFallback.isEmpty {
        selectedItemId = nextFallback
      }
      await reload()
    } catch {
      errorMessage = error.localizedDescription
    }
  }

  private func undoLast(_ undo: UndoEntry) async {
    undoEntry = nil
    isSubmitting = true
    errorMessage = nil
    defer { isSubmitting = false }
    do {
      _ = try await apiClient.decideReviewItem(id: undo.id, request: ReviewItemDecideRequest(decision: "reopen"))
      filter = .waiting
      selectedItemId = undo.id
      await reload()
    } catch {
      errorMessage = error.localizedDescription
    }
  }

  private func triggerPlaytest(item: ReviewItem, target: String) async {
    errorMessage = nil
    actionStatus = nil
    do {
      let resp = try await apiClient.launchReviewItemPlaytest(id: item.id, target: target)
      actionStatus = target == "retroid"
        ? "Pushed to Retroid (\(resp.serial ?? "USB"))."
        : "Launched Mesen2 (\(resp.instance ?? "oos-review-play"))."
    } catch {
      errorMessage = error.localizedDescription
    }
  }

  private func triggerOpenYaze(item: ReviewItem) async {
    errorMessage = nil
    actionStatus = nil
    do {
      let resp = try await apiClient.openReviewItemInYaze(id: item.id)
      actionStatus = "Opened Yaze (pid \(resp.pid ?? 0))."
    } catch {
      errorMessage = error.localizedDescription
    }
  }

  private func loadBeforeAfterImages(beforePath: String, afterPath: String) async {
    async let bData = try? apiClient.fetchBoardMedia(relativePath: beforePath)
    async let aData = try? apiClient.fetchBoardMedia(relativePath: afterPath)
    let (bd, ad) = await (bData, aData)
    compareBeforeImage = bd.flatMap(UIImage.init(data:))
    compareAfterImage = ad.flatMap(UIImage.init(data:))
  }
}
