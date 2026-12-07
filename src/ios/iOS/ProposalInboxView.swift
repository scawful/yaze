import SwiftUI

struct ProposalInboxView: View {
  enum StateFilter: String, CaseIterable, Identifiable {
    case waiting = "Waiting"
    case all = "All"
    case queued = "Queued"
    case inReview = "In Review"
    case later = "Later"
    case applied = "Applied"
    case landed = "Landed"
    case dismissed = "Dismissed"

    var id: String { rawValue }
  }

  @ObservedObject var apiClient: DesktopAPIClient
  @Binding var waitingCount: Int

  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  @ScaledMetric(relativeTo: .body) private var chipSpacing: CGFloat = 6

  @State private var proposals: [ProposalSummary] = []
  @State private var stateFilter: StateFilter = .waiting
  @State private var selectedKind: String = "all"
  @State private var searchText = ""
  @State private var isLoading = false
  @State private var errorMessage = ""
  @State private var offlineBannerMessage = ""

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
      case .applied: matchesState = item.state == .applied
      case .landed: matchesState = item.state == .landed
      case .dismissed: matchesState = item.state == .dismissed
      }
      guard matchesState else { return false }

      if selectedKind != "all" && item.kind != selectedKind {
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
              ProposalDetailView(apiClient: apiClient, initialSummary: proposal) { updated in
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
              if proposal.state == .later || proposal.state == .dismissed {
                Button {
                  Task { await transitionState(proposal, to: .queued) }
                } label: {
                  Label("Requeue", systemImage: "arrow.uturn.left")
                }
                .tint(.blue)
              } else if proposal.state == .queued {
                Button {
                  Task { await transitionState(proposal, to: .inReview) }
                } label: {
                  Label("In Review", systemImage: "eye")
                }
                .tint(.orange)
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
    let color: Color = {
      switch state {
      case .queued: return .blue
      case .inReview: return .orange
      case .later: return .purple
      case .applied: return .green
      case .landed: return .teal
      case .dismissed: return .gray
      }
    }()
    return Text(state.displayName)
      .font(.caption2.weight(.semibold))
      .padding(.horizontal, 6)
      .padding(.vertical, 2)
      .background(color.opacity(0.15))
      .foregroundStyle(color)
      .clipShape(Capsule())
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
      let response = try await apiClient.fetchProposals()
      await MainActor.run {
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
