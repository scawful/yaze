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

  @State private var proposals: [ProposalSummary] = []
  @State private var stateFilter: StateFilter = .waiting
  @State private var selectedKind: String = "all"
  @State private var searchText = ""
  @State private var isLoading = false
  @State private var errorMessage = ""

  private var filteredProposals: [ProposalSummary] {
    proposals.filter { item in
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
        if !apiClient.isConnected {
          ContentUnavailableView(
            "Desktop Disconnected",
            systemImage: "tray.and.arrow.down",
            description: Text("Connect to Yaze Desktop or z3ed in the Connect tab to triage proposals.")
          )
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
            Task { await loadProposals() }
          } label: {
            if isLoading {
              ProgressView()
            } else {
              Image(systemName: "arrow.clockwise")
            }
          }
          .disabled(!apiClient.isConnected || isLoading)
        }
      }
      .task(id: apiClient.isConnected) {
        if apiClient.isConnected {
          await loadProposals()
        }
      }
    }
  }

  private var listContent: some View {
    List {
      if !errorMessage.isEmpty {
        Section {
          HStack(spacing: 8) {
            Image(systemName: "exclamationmark.triangle.fill")
              .foregroundStyle(.orange)
            Text(errorMessage)
              .font(.caption)
            Spacer()
            Button("Retry") {
              Task { await loadProposals() }
            }
            .font(.caption.weight(.semibold))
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
        }
      }
    }
    .refreshable {
      await loadProposals()
    }
  }

  private var filterHeader: some View {
    VStack(alignment: .leading, spacing: 8) {
      ScrollView(.horizontal, showsIndicators: false) {
        HStack(spacing: 6) {
          ForEach(StateFilter.allCases) { filter in
            filterChip(
              title: filter.rawValue,
              isSelected: stateFilter == filter
            ) {
              stateFilter = filter
            }
          }
        }
      }

      ScrollView(.horizontal, showsIndicators: false) {
        HStack(spacing: 6) {
          filterChip(title: "All Kinds", isSelected: selectedKind == "all") {
            selectedKind = "all"
          }
          ForEach(ProposalKind.knownCases, id: \.rawValue) { kind in
            filterChip(title: kind.displayName, isSelected: selectedKind == kind.rawValue) {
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
        .padding(.vertical, 5)
        .background(isSelected ? Color.accentColor : Color.secondary.opacity(0.14))
        .foregroundStyle(isSelected ? Color.white : Color.primary)
        .clipShape(Capsule())
    }
    .buttonStyle(.plain)
  }

  private func proposalRow(_ item: ProposalSummary) -> some View {
    VStack(alignment: .leading, spacing: 6) {
      HStack(spacing: 6) {
        if item.state.isWaiting {
          Circle()
            .fill(item.state == .queued ? Color.blue : Color.orange)
            .frame(width: 8, height: 8)
        }
        Label(item.proposalKind.displayName, systemImage: item.proposalKind.systemImage)
          .font(.caption2.weight(.semibold))
          .foregroundStyle(.secondary)
        if !item.target.isEmpty {
          Text(item.target)
            .font(.caption2.monospaced())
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

      HStack(spacing: 10) {
        if !item.author.isEmpty {
          Text(item.author)
            .font(.caption2)
            .foregroundStyle(.secondary)
        }
        if item.previewCount > 0 {
          Label("\(item.previewCount)", systemImage: "photo")
            .font(.caption2)
            .foregroundStyle(.secondary)
        }
        if item.commentCount > 0 {
          Label("\(item.commentCount)", systemImage: "bubble.right")
            .font(.caption2)
            .foregroundStyle(.secondary)
        }
        Spacer()
        if item.verdict != .none {
          Text(item.verdict.displayName)
            .font(.caption2.weight(.semibold))
            .foregroundStyle(item.verdict == .approved ? .green : .orange)
        }
      }
    }
    .padding(.vertical, 4)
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

  // MARK: - Networking

  private func loadProposals() async {
    guard apiClient.isConnected else { return }
    await MainActor.run {
      isLoading = true
      errorMessage = ""
    }
    do {
      let response = try await apiClient.fetchProposals()
      await MainActor.run {
        proposals = response.proposals
        waitingCount = response.waitingCount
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
      let updated = try await apiClient.updateProposalState(
        kind: proposal.kind,
        id: proposal.id,
        state: nextState,
        expectedRevisionSha256: proposal.revisionSha256
      )
      await MainActor.run {
        applyLocalUpdate(updated)
      }
    } catch {
      await MainActor.run {
        errorMessage = error.localizedDescription
      }
    }
  }

  private func applyLocalUpdate(_ updated: ProposalSummary) {
    if let idx = proposals.firstIndex(where: { $0.compositeID == updated.compositeID }) {
      proposals[idx] = updated
    } else {
      proposals.insert(updated, at: 0)
    }
    waitingCount = proposals.filter(\.state.isWaiting).count
  }
}
