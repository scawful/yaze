import SwiftUI
import UIKit

struct ProposalInboxView: View {
  enum StateFilter: String, CaseIterable, Identifiable {
    case waiting = "Waiting"
    case all = "All"
    case queued = "Queued"
    case inReview = "In Review"
    case later = "Later"
    case landed = "Landed"
    case applied = "Applied"
    case dismissed = "Dismissed"

    var id: String { rawValue }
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

  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  @ScaledMetric(relativeTo: .body) private var chipSpacing: CGFloat = 6

  @State private var proposals: [ProposalSummary] = []
  @State private var boardEntriesById: [String: BoardProposalEntry] = [:]
  @State private var stateFilter: StateFilter = .waiting
  @State private var selectedKind: String = "all"
  @State private var selectedAuthor: String = "all"
  @State private var hideSameBaseCand = false
  @State private var onlyWithPreviews = false
  @State private var searchText = ""
  @State private var isLoading = false
  @State private var errorMessage = ""
  @State private var offlineBannerMessage = ""
  @State private var showTriageDeck = false

  private var uniqueAuthors: [String] {
    Array(Set(displayProposals.map(\.author).filter { !$0.isEmpty })).sorted()
  }

  private var displayProposals: [ProposalSummary] {
    let source = proposals.isEmpty ? apiClient.cachedProposals : proposals
    return apiClient.applyOptimisticOverlay(to: source)
  }

  private var filteredProposals: [ProposalSummary] {
    displayProposals.filter { item in
      let matchesState: Bool
      switch stateFilter {
      case .waiting: matchesState = item.state.isWaiting
      case .all: matchesState = true
      case .queued: matchesState = item.state == .queued
      case .inReview: matchesState = item.state == .inReview
      case .later: matchesState = item.state == .later
      case .landed: matchesState = item.state == .landed
      case .applied: matchesState = item.state == .applied
      case .dismissed: matchesState = item.state == .dismissed
      }
      guard matchesState else { return false }

      if selectedKind != "all" && item.kind != selectedKind {
        return false
      }
      if selectedAuthor != "all" && item.author != selectedAuthor {
        return false
      }
      let boardEntry = boardEntriesById[item.id]
      if hideSameBaseCand && (boardEntry?.sameBaseCand == true) {
        return false
      }
      if onlyWithPreviews && max(item.previewCount, boardEntry?.previews.count ?? 0) == 0 {
        return false
      }

      let q = searchText.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
      guard !q.isEmpty else { return true }
      return item.displayTitle.lowercased().contains(q)
        || item.summary.lowercased().contains(q)
        || item.target.lowercased().contains(q)
        || item.author.lowercased().contains(q)
        || item.id.lowercased().contains(q)
    }
  }

  var body: some View {
    NavigationStack {
      Group {
        if !apiClient.isConnected && displayProposals.isEmpty {
          VStack(spacing: 12) {
            if apiClient.pendingOfflineActionCount > 0 {
              syncFreshnessPill
                .padding(.horizontal)
            }
            ContentUnavailableView(
              "Desktop Disconnected",
              systemImage: "tray.and.arrow.down",
              description: Text("Connect to Yaze Desktop or z3ed in the Connect tab to triage proposals.")
            )
          }
        } else {
          listContent
        }
      }
      .navigationTitle("Proposals")
      .navigationBarTitleDisplayMode(.inline)
      .searchable(text: $searchText, prompt: "Search title, target, or author")
      .toolbar {
        ToolbarItemGroup(placement: .topBarLeading) {
          ConnectionRoutePill(route: routeKind, onTap: onOpenConnect)
          if apiClient.isConnected && !filteredProposals.isEmpty {
            Button {
              showTriageDeck = true
            } label: {
              Label("Triage", systemImage: "rectangle.stack.fill")
            }
          }
        }
        ToolbarItem(placement: .topBarTrailing) {
          if let onOpenImGui {
            Button {
              onOpenImGui()
            } label: {
              Image(systemName: "macwindow")
            }
            .accessibilityLabel("Open Full ImGui Editor")
          }
        }
        ToolbarItem(placement: .topBarTrailing) {
          Button {
            CompanionHaptics.selectionTick()
            Task { await syncAndLoadProposals() }
          } label: {
            if isLoading || apiClient.isReplayingOfflineQueue {
              ProgressView()
                .frame(minWidth: 44, minHeight: 44)
            } else {
              Image(systemName: "arrow.clockwise")
                .frame(minWidth: 44, minHeight: 44)
            }
          }
          .disabled(!apiClient.isConnected || isLoading || apiClient.isReplayingOfflineQueue)
          .accessibilityLabel("Refresh and sync proposals")
        }
      }
      .onAppear {
        if proposals.isEmpty && !apiClient.cachedProposals.isEmpty {
          proposals = apiClient.cachedProposals
          waitingCount = displayProposals.filter(\.state.isWaiting).count
        }
      }
      .sheet(isPresented: $showTriageDeck) {
        ProposalTriageDeckSheet(
          apiClient: apiClient,
          proposals: filteredProposals,
          boardEntriesById: boardEntriesById
        ) { updated in
          applyLocalUpdate(updated)
        }
      }
      .task(id: apiClient.isConnected) {
        if apiClient.isConnected {
          await syncAndLoadProposals()
        } else if proposals.isEmpty && !apiClient.cachedProposals.isEmpty {
          proposals = apiClient.cachedProposals
          waitingCount = displayProposals.filter(\.state.isWaiting).count
        }
      }
    }
  }

  private var syncFreshnessPill: some View {
    let pendingCount = apiClient.pendingOfflineActionCount
    let iconName: String
    let statusText: String
    let tint: Color

    if apiClient.isReplayingOfflineQueue {
      iconName = "arrow.triangle.2.circlepath"
      statusText = "Syncing \(pendingCount) queued…"
      tint = .blue
    } else if !apiClient.isConnected {
      iconName = "icloud.slash"
      statusText = pendingCount > 0 ? "Offline · \(pendingCount) queued" : "Offline · Cached"
      tint = pendingCount > 0 ? .orange : .secondary
    } else if pendingCount > 0 {
      iconName = "clock.arrow.2.circlepath"
      statusText = "\(pendingCount) pending sync"
      tint = .orange
    } else {
      iconName = "checkmark.icloud.fill"
      statusText = "Synced"
      tint = .green
    }

    return HStack(spacing: 8) {
      Label(statusText, systemImage: iconName)
        .font(.caption.monospacedDigit().weight(.semibold))
        .foregroundStyle(tint)

      if let lastSync = apiClient.lastProposalsSyncDate {
        Text("·")
          .foregroundStyle(.secondary)
          .accessibilityHidden(true)
        Text(lastSync, style: .relative)
          .font(.caption2.monospacedDigit())
          .foregroundStyle(.secondary)
      }

      Spacer(minLength: 4)

      if apiClient.isConnected && pendingCount > 0 && !apiClient.isReplayingOfflineQueue {
        Button("Sync Now") {
          CompanionHaptics.selectionTick()
          Task { await syncAndLoadProposals() }
        }
        .font(.caption.weight(.semibold))
        .frame(minHeight: 44)
        .accessibilityHint("Replays queued offline triage actions to desktop")
      }
    }
    .padding(.horizontal, 10)
    .padding(.vertical, 6)
    .background(tint.opacity(0.12))
    .clipShape(RoundedRectangle(cornerRadius: 10))
    .accessibilityElement(children: .combine)
  }

  private var listContent: some View {
    List {
      Section {
        syncFreshnessPill
          .listRowInsets(EdgeInsets(top: 6, leading: 12, bottom: 6, trailing: 12))
      }

      if !offlineBannerMessage.isEmpty {
        Section {
          HStack(spacing: 8) {
            Image(systemName: "clock.arrow.2.circlepath")
              .foregroundStyle(.orange)
            Text(offlineBannerMessage)
              .font(.caption)
            Spacer()
          }
        }
      }

      if !apiClient.lastQueueReplayError.isEmpty {
        Section {
          HStack(spacing: 8) {
            Image(systemName: "exclamationmark.triangle.fill")
              .foregroundStyle(.orange)
            Text(apiClient.lastQueueReplayError)
              .font(.caption)
          }
        }
      }

      if !errorMessage.isEmpty {
        Section {
          HStack(spacing: 8) {
            Image(systemName: "exclamationmark.triangle.fill")
              .foregroundStyle(.orange)
            Text(errorMessage)
              .font(.caption)
            Spacer()
            Button("Retry") {
              CompanionHaptics.selectionTick()
              Task { await syncAndLoadProposals() }
            }
            .font(.caption.weight(.semibold))
            .frame(minWidth: 44, minHeight: 44)
          }
        }
      }

      Section {
        filterHeader
          .listRowInsets(EdgeInsets(top: 6, leading: 12, bottom: 6, trailing: 12))
      }

      if filteredProposals.isEmpty && !isLoading {
        Section {
          ContentUnavailableView(
            "No Proposals Match",
            systemImage: "checkmark.seal",
            description: Text("Adjust the status or kind filter, or pull down to refresh.")
          )
        }
      } else {
        Section {
          ForEach(filteredProposals, id: \.compositeID) { proposal in
            NavigationLink {
              ProposalDetailView(
                apiClient: apiClient,
                initialSummary: proposal,
                initialBoardEntry: boardEntriesById[proposal.id],
                onOpenAnnotate: onOpenAnnotate
              ) { updated in
                applyLocalUpdate(updated)
              }
            } label: {
              proposalRow(proposal)
            }
            .swipeActions(edge: .trailing, allowsFullSwipe: false) {
              if proposal.state != .dismissed && proposal.state != .applied &&
                 proposal.state != .landed {
                Button(role: .destructive) {
                  Task { await transitionState(proposal, to: .dismissed) }
                } label: {
                  Label("Dismiss", systemImage: "xmark.circle")
                }
              }
              if proposal.state != .later && proposal.state != .applied &&
                 proposal.state != .landed {
                Button {
                  Task { await transitionState(proposal, to: .later) }
                } label: {
                  Label("Later", systemImage: "clock")
                }
                .tint(.purple)
              }
            }
            .swipeActions(edge: .leading, allowsFullSwipe: true) {
              if proposal.state == .queued || proposal.state == .inReview {
                Button {
                  Task { await quickApprove(proposal) }
                } label: {
                  Label("Approve", systemImage: "checkmark.circle.fill")
                }
                .tint(.green)
              } else if proposal.state == .later || proposal.state == .dismissed {
                Button {
                  Task { await transitionState(proposal, to: .queued) }
                } label: {
                  Label("Requeue", systemImage: "arrow.uturn.left")
                }
                .tint(.blue)
              }
            }
          }
        } header: {
          Text("\(filteredProposals.count) Shown · \(waitingCount) Waiting")
            .font(.caption.monospacedDigit())
        }
      }
    }
    .refreshable {
      await syncAndLoadProposals()
    }
  }

  private var filterHeader: some View {
    VStack(alignment: .leading, spacing: chipSpacing) {
      ScrollView(.horizontal, showsIndicators: false) {
        HStack(spacing: chipSpacing) {
          ForEach(StateFilter.allCases) { filter in
            filterChip(
              title: filter.rawValue,
              isSelected: stateFilter == filter
            ) {
              if stateFilter != filter {
                CompanionHaptics.selectionTick()
              }
              if reduceMotion {
                stateFilter = filter
              } else {
                withAnimation(.easeInOut(duration: 0.16)) {
                  stateFilter = filter
                }
              }
            }
          }
        }
      }

      ScrollView(.horizontal, showsIndicators: false) {
        HStack(spacing: chipSpacing) {
          filterChip(title: "All Kinds", isSelected: selectedKind == "all") {
            if selectedKind != "all" {
              CompanionHaptics.selectionTick()
            }
            selectedKind = "all"
          }
          ForEach(ProposalKind.knownCases, id: \.rawValue) { kind in
            filterChip(title: kind.displayName, isSelected: selectedKind == kind.rawValue) {
              if selectedKind != kind.rawValue {
                CompanionHaptics.selectionTick()
              }
              selectedKind = kind.rawValue
            }
          }
        }
      }

      ScrollView(.horizontal, showsIndicators: false) {
        HStack(spacing: 6) {
          filterChip(title: "Hide BASE==CAND", isSelected: hideSameBaseCand) {
            hideSameBaseCand.toggle()
          }
          filterChip(title: "Has Previews", isSelected: onlyWithPreviews) {
            onlyWithPreviews.toggle()
          }
          if uniqueAuthors.count > 1 {
            Menu {
              Button("All Authors") { selectedAuthor = "all" }
              ForEach(uniqueAuthors, id: \.self) { author in
                Button(author) { selectedAuthor = author }
              }
            } label: {
              HStack(spacing: 4) {
                Image(systemName: "person")
                Text(selectedAuthor == "all" ? "Author: All" : selectedAuthor)
              }
              .font(.caption.weight(selectedAuthor == "all" ? .regular : .semibold))
              .padding(.horizontal, 10)
              .padding(.vertical, 5)
              .background(selectedAuthor == "all" ? Color.secondary.opacity(0.14) : Color.accentColor)
              .foregroundStyle(selectedAuthor == "all" ? Color.primary : Color.white)
              .clipShape(Capsule())
            }
          }
        }
      }
    }
  }

  private func filterChip(title: String, isSelected: Bool, action: @escaping () -> Void) -> some View {
    Button(action: action) {
      Text(title)
        .font(.caption.weight(isSelected ? .semibold : .regular))
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
        .background(isSelected ? Color.accentColor : Color.secondary.opacity(0.14))
        .foregroundStyle(isSelected ? Color.white : Color.primary)
        .clipShape(Capsule())
        .frame(minWidth: 44, minHeight: 44)
        .contentShape(Rectangle())
    }
    .buttonStyle(.plain)
    .accessibilityLabel("\(title) filter")
    .accessibilityAddTraits(isSelected ? .isSelected : [])
  }

  private func proposalRow(_ item: ProposalSummary) -> some View {
    let pendingActions = apiClient.pendingOfflineActions(for: item.compositeID)
    let trustCue = ProposalTrustCue.evaluate(
      summary: item,
      pendingOfflineCount: pendingActions.count
    )
    return VStack(alignment: .leading, spacing: 6) {
      HStack(spacing: 6) {
        if item.state.isWaiting {
          Circle()
            .fill(item.state == .queued ? Color.blue : Color.orange)
            .frame(width: 8, height: 8)
            .accessibilityHidden(true)
        }
        Label(item.proposalKind.displayName, systemImage: item.proposalKind.systemImage)
          .font(.caption2.weight(.semibold))
          .foregroundStyle(.secondary)
        if !item.target.isEmpty {
          Text(item.target)
            .font(.caption2.monospaced().monospacedDigit())
            .padding(.horizontal, 6)
            .padding(.vertical, 1)
            .background(Color.secondary.opacity(0.14))
            .clipShape(Capsule())
        }
        Spacer()
        stateBadge(item.state)
      }

      Text(item.displayTitle)
        .font(.headline)
        .lineLimit(2)

      if !item.summary.isEmpty {
        Text(item.summary)
          .font(.caption)
          .foregroundStyle(.secondary)
          .lineLimit(2)
      }

      HStack(spacing: 8) {
        trustBadge(trustCue.state)
        if !pendingActions.isEmpty {
          Label("Queued", systemImage: "clock.arrow.2.circlepath")
            .font(.caption2.weight(.semibold))
            .foregroundStyle(.orange)
        }
        if !item.author.isEmpty {
          Text(item.author)
            .font(.caption2)
            .foregroundStyle(.secondary)
        }
        if item.previewCount > 0 {
          Label("\(item.previewCount)", systemImage: "photo")
            .font(.caption2.monospacedDigit())
            .foregroundStyle(.secondary)
        }
        if item.commentCount > 0 {
          Label("\(item.commentCount)", systemImage: "bubble.right")
            .font(.caption2.monospacedDigit())
            .foregroundStyle(.secondary)
        }
        Spacer()
        if item.verdict != .none {
          Label(
            item.verdict.displayName,
            systemImage: item.verdict == .approved ? "checkmark.circle.fill" : "exclamationmark.bubble.fill"
          )
          .font(.caption2.weight(.semibold))
          .foregroundStyle(item.verdict == .approved ? .green : .orange)
        }
      }
    }
    .padding(.vertical, 4)
  }

  private func trustBadge(_ state: ProposalTrustState) -> some View {
    let color: Color = {
      switch state {
      case .verified: return .green
      case .needsAttention: return .orange
      case .unverified: return .secondary
      }
    }()
    return Label(state.label, systemImage: state.systemImage)
      .font(.caption2.weight(.semibold))
      .foregroundStyle(color)
  }

  private func stateBadge(_ state: ProposalQueueState) -> some View {
    ProposalStateBadge(state: state)
  }

  // MARK: - Networking & Offline Sync

  private func syncAndLoadProposals() async {
    if apiClient.isConnected && apiClient.pendingOfflineActionCount > 0 {
      let result = await apiClient.replayOfflineProposalQueue()
      await MainActor.run {
        if result.replayed > 0 {
          offlineBannerMessage = ""
          CompanionHaptics.notify(.success)
        }
      }
    }
    await loadProposals()
  }

  private func loadProposals() async {
    guard apiClient.isConnected else { return }
    await MainActor.run {
      isLoading = true
      errorMessage = ""
    }
    do {
      async let queueTask = apiClient.fetchProposals()
      async let boardTask = fetchBoardProposalsIfAvailable()
      let (response, boardMap) = try await (queueTask, boardTask)
      await MainActor.run {
        boardEntriesById = boardMap
        apiClient.cacheProposals(response.proposals)
        proposals = apiClient.cachedProposals
        waitingCount = displayProposals.filter(\.state.isWaiting).count
        isLoading = false
      }
    } catch {
      await MainActor.run {
        errorMessage = error.localizedDescription
        isLoading = false
      }
    }
  }

  private func fetchBoardProposalsIfAvailable() async -> [String: BoardProposalEntry] {
    guard apiClient.health?.boardProxy == true,
          let boardList = try? await apiClient.fetchBoardProposals() else {
      return [:]
    }
    return Dictionary(boardList.entries.map { ($0.id, $0) }, uniquingKeysWith: { first, _ in first })
  }

  private func quickApprove(_ proposal: ProposalSummary) async {
    do {
      _ = try await apiClient.submitProposalFeedback(
        kind: proposal.kind,
        id: proposal.id,
        request: ProposalFeedbackRequest(
          decision: .approve,
          author: "scawful",
          comment: "Approved via swipe on iPhone",
          revisionSha256: proposal.revisionSha256,
          shapes: []
        )
      )
      await MainActor.run {
        UINotificationFeedbackGenerator().notificationOccurred(.success)
        var updated = proposal
        updated.verdict = .approved
        updated.commentCount += 1
        applyLocalUpdate(updated)
      }
    } catch {
      await MainActor.run {
        errorMessage = error.localizedDescription
      }
    }
  }

  private func transitionState(_ proposal: ProposalSummary, to nextState: ProposalQueueState) async {
    do {
      let result = try await apiClient.enqueueOrUpdateProposalState(
        proposal: proposal,
        state: nextState
      )
      await MainActor.run {
        applyLocalUpdate(result.summary)
        if result.queuedOffline {
          offlineBannerMessage = "Queued \"\(nextState.displayName)\" offline — will sync when reconnected."
          CompanionHaptics.notify(.warning)
        } else {
          offlineBannerMessage = ""
          CompanionHaptics.notify(nextState == .dismissed ? .warning : .success)
        }
      }
    } catch {
      await MainActor.run {
        errorMessage = error.localizedDescription
        CompanionHaptics.notify(.error)
      }
    }
  }

  private func applyLocalUpdate(_ updated: ProposalSummary) {
    if proposals.isEmpty && !apiClient.cachedProposals.isEmpty {
      proposals = apiClient.cachedProposals
    }
    if let idx = proposals.firstIndex(where: { $0.compositeID == updated.compositeID }) {
      proposals[idx] = updated
    } else {
      proposals.insert(updated, at: 0)
    }
    waitingCount = displayProposals.filter(\.state.isWaiting).count
  }
}

struct ProposalStateBadge: View {
  let state: ProposalQueueState
  var horizontalPadding: CGFloat = 6
  var verticalPadding: CGFloat = 2

  private var color: Color {
    switch state {
    case .queued: return .blue
    case .inReview: return .orange
    case .later: return .purple
    case .landed: return .teal
    case .applied: return .green
    case .dismissed: return .gray
    }
  }

  var body: some View {
    Text(state.displayName)
      .font(.caption2.weight(.semibold))
      .padding(.horizontal, horizontalPadding)
      .padding(.vertical, verticalPadding)
      .background(color.opacity(0.15))
      .foregroundStyle(color)
      .clipShape(Capsule())
  }
}

/// 30-second single-card triage deck matching PROPOSAL_UX_UPGRADE_SPEC Section 1.
private struct ProposalTriageDeckSheet: View {
  private struct DeckGalleryPresentation: Identifiable {
    let id = UUID()
    let initialIndex: Int
  }

  private struct DeckBoardSheetItem: Identifiable {
    let id: String
  }

  @Environment(\.dismiss) private var dismiss
  @ObservedObject var apiClient: DesktopAPIClient
  let proposals: [ProposalSummary]
  var boardEntriesById: [String: BoardProposalEntry] = [:]
  let onUpdated: (ProposalSummary) -> Void

  @State private var currentIndex: Int = 0
  @State private var detailByKey: [String: ProposalDetail] = [:]
  @State private var imagesByKey: [String: [Int: UIImage]] = [:]
  @State private var isLoadingCard = false
  @State private var isSubmitting = false
  @State private var quickNote = ""
  @State private var selectedTags: Set<String> = []
  @State private var draftShapes: [CanvasShape] = []
  @State private var showMarkupSheet = false
  @State private var galleryPresentation: DeckGalleryPresentation?
  @State private var activeBoardSheet: DeckBoardSheetItem?
  @State private var errorText = ""

  private var currentSummary: ProposalSummary? {
    guard !proposals.isEmpty else { return nil }
    let clamped = max(0, min(currentIndex, proposals.count - 1))
    return proposals[clamped]
  }

  private var currentDetail: ProposalDetail? {
    guard let summary = currentSummary else { return nil }
    return detailByKey[summary.compositeID]
  }

  private var currentBoardEntry: BoardProposalEntry? {
    guard let summary = currentSummary else { return nil }
    return boardEntriesById[summary.id]
  }

  private var resolvedReviewBoardId: String {
    let fromBoard = currentBoardEntry?.reviewBoardId ?? ""
    if !fromBoard.isEmpty { return fromBoard }
    return currentSummary?.reviewBoardId ?? ""
  }

  private func effectivePreviews(for summary: ProposalSummary) -> [ProposalPreviewRef] {
    if let loaded = detailByKey[summary.compositeID]?.previews, !loaded.isEmpty {
      return loaded
    }
    if let boardPreviews = boardEntriesById[summary.id]?.previews, !boardPreviews.isEmpty {
      return boardPreviews.enumerated().map { idx, bp in
        ProposalPreviewRef(index: idx, label: bp.caption, url: bp.displayFullPath)
      }
    }
    return []
  }

  var body: some View {
    NavigationStack {
      VStack(spacing: 12) {
        if let summary = currentSummary {
          headerStrip(summary)
          previewArea(summary)
          if !summary.summary.isEmpty {
            Text(summary.summary)
              .font(.subheadline)
              .foregroundStyle(.secondary)
              .lineLimit(2)
              .frame(maxWidth: .infinity, alignment: .leading)
              .padding(.horizontal)
          }
          if !errorText.isEmpty {
            Text(errorText)
              .font(.caption)
              .foregroundStyle(.orange)
              .padding(.horizontal)
          }
          quickUtilityBar(summary)
          ProposalQuickTagsStrip(selectedTags: $selectedTags)
            .padding(.horizontal)
          TextField("Optional 1-line note…", text: $quickNote)
            .textFieldStyle(.roundedBorder)
            .padding(.horizontal)
          bottomActionBar(summary)
        } else {
          ContentUnavailableView(
            "Deck Empty",
            systemImage: "checkmark.circle",
            description: Text("No proposals in the current filter.")
          )
        }
      }
      .padding(.vertical, 8)
      .navigationTitle("Triage Deck")
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .cancellationAction) {
          Button("Done") { dismiss() }
        }
        ToolbarItemGroup(placement: .topBarTrailing) {
          Button {
            stepCard(-1)
          } label: {
            Image(systemName: "chevron.left")
          }
          .disabled(currentIndex <= 0)

          Button {
            stepCard(1)
          } label: {
            Image(systemName: "chevron.right")
          }
          .disabled(currentIndex + 1 >= proposals.count)
        }
      }
      .sheet(item: $galleryPresentation) { presentation in
        if let summary = currentSummary {
          let payload = ProposalGalleryBuilder.build(
            summary: summary,
            previews: effectivePreviews(for: summary),
            images: imagesByKey[summary.compositeID] ?? [:]
          )
          BoardGalleryLightboxSheet(
            apiClient: apiClient,
            items: payload.items,
            initialIndex: presentation.initialIndex,
            initialPixelMode: true,
            preloadedImagesByPath: payload.preloaded
          )
        }
      }
      .sheet(isPresented: $showMarkupSheet) {
        if let summary = currentSummary,
           let markupRef = markupPreviewRef(for: summary),
           let img = (imagesByKey[summary.compositeID] ?? [:])[markupRef.index] {
          let target = CanvasTarget(parsing: summary.target)
          let space = CanvasCoordinateSpace.forTarget(target, imagePixelSize: img.size)
          NavigationStack {
            PixelImageAnnotatorView(
              image: img,
              coordinateSpace: space,
              existingAnnotations: [],
              draftShapes: $draftShapes
            )
            .navigationTitle("Mark Up Preview")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
              ToolbarItem(placement: .confirmationAction) {
                Button("Done") { showMarkupSheet = false }
              }
            }
          }
        }
      }
      .sheet(item: $activeBoardSheet) { item in
        NavigationStack {
          ReviewBoardDetailView(apiClient: apiClient, boardId: item.id)
            .toolbar {
              ToolbarItem(placement: .cancellationAction) {
                Button("Close") { activeBoardSheet = nil }
              }
            }
        }
      }
      .task(id: currentSummary?.compositeID ?? "") {
        await loadCurrentCard()
      }
    }
  }

  private func markupPreviewRef(for summary: ProposalSummary) -> ProposalPreviewRef? {
    let previews = effectivePreviews(for: summary)
    if let pair = ProposalPreviewPairDetector.defaultComparisonIndices(in: previews) {
      return previews.first(where: { $0.index == pair.after }) ?? previews.first
    }
    return previews.first
  }

  @ViewBuilder
  private func quickUtilityBar(_ summary: ProposalSummary) -> some View {
    let previews = effectivePreviews(for: summary)
    let imgs = imagesByKey[summary.compositeID] ?? [:]
    let hasMarkupImage = markupPreviewRef(for: summary).flatMap { imgs[$0.index] } != nil
    let hasBoard = !resolvedReviewBoardId.isEmpty
    if !previews.isEmpty || hasBoard || !draftShapes.isEmpty {
      HStack(spacing: 8) {
        if !previews.isEmpty {
          Button {
            galleryPresentation = DeckGalleryPresentation(initialIndex: 0)
          } label: {
            Label("Zoom (\(previews.count))", systemImage: "arrow.up.left.and.arrow.down.right")
              .font(.caption2.weight(.semibold))
          }
          .buttonStyle(.bordered)
        }
        if hasMarkupImage {
          Button {
            showMarkupSheet = true
          } label: {
            Label(draftShapes.isEmpty ? "Mark Up" : "Marks (\(draftShapes.count))",
                  systemImage: "pencil.tip.crop.circle")
              .font(.caption2.weight(.semibold))
          }
          .buttonStyle(.bordered)
          .tint(draftShapes.isEmpty ? .accentColor : .purple)
        }
        if hasBoard {
          Button {
            activeBoardSheet = DeckBoardSheetItem(id: resolvedReviewBoardId)
          } label: {
            Label("Board ↗", systemImage: "checklist.checked")
              .font(.caption2.weight(.semibold))
          }
          .buttonStyle(.bordered)
          .tint(.blue)
        }
        Spacer()
      }
      .padding(.horizontal)
    }
  }

  private func headerStrip(_ summary: ProposalSummary) -> some View {
    VStack(alignment: .leading, spacing: 4) {
      HStack {
        Menu {
          ForEach(Array(proposals.enumerated()), id: \.element.compositeID) { idx, item in
            Button {
              jumpToCard(idx)
            } label: {
              let prefix = idx == currentIndex ? "✓ " : ""
              Text("\(prefix)\(idx + 1). \(item.displayTitle)")
            }
          }
        } label: {
          HStack(spacing: 4) {
            Text("\(min(currentIndex + 1, proposals.count)) / \(proposals.count)")
            Image(systemName: "chevron.down")
              .font(.caption2)
          }
          .font(.caption.monospacedDigit().weight(.semibold))
          .padding(.horizontal, 8)
          .padding(.vertical, 3)
          .background(Color.accentColor.opacity(0.15))
          .clipShape(Capsule())
        }

        if let viewer = summary.viewerKind, !viewer.isEmpty {
          Text(viewer)
            .font(.caption2.monospaced())
            .padding(.horizontal, 7)
            .padding(.vertical, 2)
            .background(Color.secondary.opacity(0.14))
            .clipShape(Capsule())
        } else if !summary.target.isEmpty {
          Text(summary.target)
            .font(.caption2.monospaced())
            .foregroundStyle(.secondary)
        }
        Spacer()
        Text(summary.author)
          .font(.caption2)
          .foregroundStyle(.secondary)
      }
      Text(summary.displayTitle)
        .font(.headline)
        .lineLimit(2)
      if let entry = currentBoardEntry {
        ProposalV2BadgesView(entry: entry, showBoardTag: false)
      }
    }
    .padding(.horizontal)
  }

  @ViewBuilder
  private func previewArea(_ summary: ProposalSummary) -> some View {
    let imgs = imagesByKey[summary.compositeID] ?? [:]
    let previews = effectivePreviews(for: summary)
    if let pair = ProposalPreviewPairDetector.defaultComparisonIndices(in: previews) {
      BeforeAfterImageView(
        beforeImage: imgs[pair.before],
        afterImage: imgs[pair.after],
        beforeLabel: previews.first(where: { $0.index == pair.before })?.label ?? "Before",
        afterLabel: previews.first(where: { $0.index == pair.after })?.label ?? "After"
      )
      .frame(maxHeight: 340)
      .padding(.horizontal)
    } else if let firstRef = previews.first, let img = imgs[firstRef.index] {
      ZStack {
        RoundedRectangle(cornerRadius: 12)
          .fill(Color.black.opacity(0.92))
        NearestNeighborImageView(image: img)
          .padding(6)
      }
      .frame(maxHeight: 340)
      .padding(.horizontal)
      .contentShape(Rectangle())
      .onTapGesture {
        galleryPresentation = DeckGalleryPresentation(initialIndex: 0)
      }
    } else if isLoadingCard {
      RoundedRectangle(cornerRadius: 12)
        .fill(Color.secondary.opacity(0.1))
        .overlay {
          ProgressView("Loading preview…")
        }
        .frame(height: 240)
        .padding(.horizontal)
    } else {
      ContentUnavailableView(
        "No Preview Frame",
        systemImage: "photo",
        description: Text("No rendered preview attached yet for \(summary.id).")
      )
      .frame(height: 220)
    }
  }

  private func bottomActionBar(_ summary: ProposalSummary) -> some View {
    HStack(spacing: 10) {
      Button {
        Task { await submitDecision(.needsChanges, for: summary) }
      } label: {
        Label("Changes", systemImage: "exclamationmark.bubble")
          .frame(maxWidth: .infinity)
      }
      .buttonStyle(.bordered)
      .tint(.orange)
      .disabled(isSubmitting)

      Button {
        Task { await snoozeCard(summary) }
      } label: {
        Label("Later", systemImage: "clock")
          .frame(maxWidth: .infinity)
      }
      .buttonStyle(.bordered)
      .tint(.purple)
      .disabled(isSubmitting)

      Button {
        Task { await submitDecision(.approve, for: summary) }
      } label: {
        Label("Approve", systemImage: "checkmark.circle.fill")
          .frame(maxWidth: .infinity)
      }
      .buttonStyle(.borderedProminent)
      .tint(.green)
      .disabled(isSubmitting)
    }
    .padding(.horizontal)
    .padding(.bottom, 4)
  }

  private func jumpToCard(_ next: Int) {
    guard proposals.indices.contains(next) else { return }
    currentIndex = next
    errorText = ""
    draftShapes.removeAll()
    selectedTags = Set(boardEntriesById[proposals[next].id]?.verdict?.tags ?? [])
  }

  private func stepCard(_ delta: Int) {
    jumpToCard(currentIndex + delta)
  }

  private func advanceOrDismiss() {
    quickNote = ""
    draftShapes.removeAll()
    if currentIndex + 1 < proposals.count {
      currentIndex += 1
      selectedTags = Set(boardEntriesById[proposals[currentIndex].id]?.verdict?.tags ?? [])
    } else {
      selectedTags.removeAll()
      dismiss()
    }
  }

  private func loadCurrentCard() async {
    guard let summary = currentSummary else { return }
    let key = summary.compositeID
    await MainActor.run {
      isLoadingCard = true
      errorText = ""
      if selectedTags.isEmpty, let initialTags = boardEntriesById[summary.id]?.verdict?.tags {
        selectedTags = Set(initialTags)
      }
    }
    do {
      let detail: ProposalDetail
      if let cached = detailByKey[key] {
        detail = cached
      } else {
        detail = try await apiClient.fetchProposalDetail(kind: summary.kind, id: summary.id)
        await MainActor.run { detailByKey[key] = detail }
      }
      let existingImgs = imagesByKey[key] ?? [:]
      let usesPacketPreviews = !detail.previews.isEmpty
      let allRefs = usesPacketPreviews
        ? detail.previews
        : (boardEntriesById[summary.id]?.previews ?? []).enumerated().map { idx, bp in
            ProposalPreviewRef(index: idx, label: bp.caption, url: bp.displayFullPath)
          }
      let refsToLoad: [ProposalPreviewRef]
      if let pair = ProposalPreviewPairDetector.defaultComparisonIndices(in: allRefs) {
        refsToLoad = allRefs.filter { $0.index == pair.before || $0.index == pair.after }
      } else if let first = allRefs.first {
        refsToLoad = [first]
      } else {
        refsToLoad = []
      }
      for ref in refsToLoad where existingImgs[ref.index] == nil {
        let data: Data?
        if usesPacketPreviews {
          data = try? await apiClient.fetchProposalPreviewImage(kind: summary.kind, id: summary.id, index: ref.index)
        } else if !ref.url.isEmpty {
          data = try? await apiClient.fetchBoardMedia(relativePath: ref.url)
        } else {
          data = nil
        }
        if let data, let uiImg = UIImage(data: data) {
          await MainActor.run {
            var dict = imagesByKey[key] ?? [:]
            dict[ref.index] = uiImg
            imagesByKey[key] = dict
          }
        }
      }
      await MainActor.run { isLoadingCard = false }
    } catch {
      await MainActor.run {
        errorText = error.localizedDescription
        isLoadingCard = false
      }
    }
  }

  private func submitDecision(_ decision: ProposalDecision, for summary: ProposalSummary) async {
    let note = quickNote.trimmingCharacters(in: .whitespacesAndNewlines)
    let fallbackComment = decision == .approve ? "Approved in Triage Deck" : "Needs changes (flagged in Triage Deck)"
    let tags = Array(selectedTags).sorted()
    await MainActor.run {
      isSubmitting = true
      errorText = ""
    }
    do {
      if apiClient.health?.boardProxy == true && draftShapes.isEmpty {
        let commentValue = note.isEmpty && tags.isEmpty ? fallbackComment : note
        _ = try await apiClient.submitBoardProposalVerdict(
          id: summary.id,
          request: BoardProposalVerdictRequest(
            decision: decision.rawValue,
            comment: commentValue,
            tags: tags
          )
        )
      } else {
        _ = try await apiClient.submitProposalFeedback(
          kind: summary.kind,
          id: summary.id,
          request: ProposalFeedbackRequest(
            decision: decision,
            author: "scawful",
            comment: note.isEmpty ? fallbackComment : note,
            revisionSha256: summary.revisionSha256,
            shapes: draftShapes
          )
        )
      }
      await MainActor.run {
        UINotificationFeedbackGenerator().notificationOccurred(decision == .approve ? .success : .warning)
        var updated = summary
        updated.verdict = decision == .approve ? .approved : .needsChanges
        updated.commentCount += 1
        onUpdated(updated)
        isSubmitting = false
        advanceOrDismiss()
      }
    } catch {
      await MainActor.run {
        errorText = error.localizedDescription
        isSubmitting = false
      }
    }
  }

  private func snoozeCard(_ summary: ProposalSummary) async {
    await MainActor.run {
      isSubmitting = true
      errorText = ""
    }
    do {
      let updated = try await apiClient.updateProposalState(
        kind: summary.kind,
        id: summary.id,
        state: .later,
        expectedRevisionSha256: summary.revisionSha256
      )
      await MainActor.run {
        UINotificationFeedbackGenerator().notificationOccurred(.success)
        onUpdated(updated)
        isSubmitting = false
        advanceOrDismiss()
      }
    } catch {
      await MainActor.run {
        errorText = error.localizedDescription
        isSubmitting = false
      }
    }
  }
}
