import SwiftUI
import UIKit

struct ReviewBoardsView: View {
  enum FilterMode: String, CaseIterable, Identifiable {
    case waiting = "Waiting"
    case all = "All"
    case answered = "Answered"

    var id: String { rawValue }
  }

  @ObservedObject var apiClient: DesktopAPIClient
  @Binding var waitingCount: Int
  var routeKind: GatewayAutoConnector.RouteKind = .offline
  var isProbing: Bool = false
  var onReconnect: (() -> Void)? = nil
  var onScanQR: (() -> Void)? = nil
  var onOpenConnect: (() -> Void)? = nil
  var onOpenImGui: (() -> Void)? = nil

  @State private var boards: [ReviewBoardRecord] = []
  @State private var filterMode: FilterMode = .waiting
  @State private var searchText = ""
  @State private var isLoading = false
  @State private var errorMessage = ""

  private var filteredBoards: [ReviewBoardRecord] {
    boards.filter { board in
      switch filterMode {
      case .waiting:
        guard board.waiting else { return false }
      case .answered:
        guard !board.waiting && board.status == "current" else { return false }
      case .all:
        break
      }

      let q = searchText.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
      guard !q.isEmpty else { return true }
      return board.title.lowercased().contains(q)
        || board.ask.lowercased().contains(q)
        || board.author.lowercased().contains(q)
        || board.group.lowercased().contains(q)
        || board.id.lowercased().contains(q)
    }
  }

  var body: some View {
    NavigationStack {
      Group {
        if !apiClient.isConnected {
          CompanionDisconnectedView(
            title: "Review Boards Offline",
            systemImage: "checklist.checked",
            subtitle: "Reconnect automatically or scan your Mac pairing QR to answer agent Review Boards.",
            isProbing: isProbing,
            onReconnect: onReconnect,
            onScanQR: onScanQR,
            onOpenConnect: onOpenConnect
          )
        } else {
          listContent
        }
      }
      .navigationTitle("Reviews")
      .navigationBarTitleDisplayMode(.inline)
      .searchable(text: $searchText, prompt: "Search title, group, or author")
      .toolbar {
        ToolbarItem(placement: .topBarLeading) {
          ConnectionRoutePill(route: routeKind, onTap: onOpenConnect)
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
            Task { await loadBoards() }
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
          await loadBoards()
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
              Task { await loadBoards() }
            }
            .font(.caption.weight(.semibold))
          }
        }
      }

      Section {
        Picker("Filter", selection: $filterMode) {
          ForEach(FilterMode.allCases) { mode in
            Text(mode.rawValue).tag(mode)
          }
        }
        .pickerStyle(.segmented)
        .listRowInsets(EdgeInsets(top: 6, leading: 12, bottom: 6, trailing: 12))
      }

      if filteredBoards.isEmpty && !isLoading {
        Section {
          ContentUnavailableView(
            filterMode == .waiting ? "All Caught Up" : "No Review Boards",
            systemImage: "checkmark.seal",
            description: Text(
              filterMode == .waiting
                ? "No Review Boards are waiting for answers right now."
                : "Try switching filters or pulling down to refresh."
            )
          )
        }
      } else {
        Section {
          ForEach(filteredBoards) { board in
            NavigationLink {
              ReviewBoardDetailView(
                apiClient: apiClient,
                board: board,
                queueBoards: boards.filter(\.waiting)
              ) { updated in
                applyUpdate(updated)
              }
            } label: {
              boardRow(board)
            }
          }
        } header: {
          Text("\(filteredBoards.count) Shown · \(waitingCount) Waiting")
        }
      }
    }
    .refreshable {
      await loadBoards()
    }
  }

  private func boardRow(_ board: ReviewBoardRecord) -> some View {
    HStack(alignment: .top, spacing: 10) {
      if let thumb = board.media.first {
        BoardRemoteImageView(
          apiClient: apiClient,
          relativePath: thumb.url,
          caption: thumb.caption,
          pixelArt: true,
          enableLightbox: false
        )
        .frame(width: 60, height: 60)
      }

      VStack(alignment: .leading, spacing: 6) {
        HStack(spacing: 6) {
          priorityBadge(board.priority)
          if !board.group.isEmpty {
            Text(board.group)
              .font(.caption2.weight(.medium))
              .padding(.horizontal, 6)
              .padding(.vertical, 2)
              .background(Color.secondary.opacity(0.14))
              .clipShape(Capsule())
          }
          Spacer()
          waitingStatusPill(board)
        }

        Text(board.title)
          .font(.headline)
          .lineLimit(2)

        if !board.ask.isEmpty {
          Text(board.ask)
            .font(.caption)
            .foregroundStyle(.secondary)
            .lineLimit(2)
        }

        HStack(spacing: 10) {
          if !board.author.isEmpty {
            Text(board.author)
              .font(.caption2)
              .foregroundStyle(.secondary)
          }
          if !board.media.isEmpty {
            Label("\(board.media.count)", systemImage: "photo")
              .font(.caption2)
              .foregroundStyle(.secondary)
          }
          if !board.questions.isEmpty {
            Label("\(board.questions.count) Q", systemImage: "list.bullet.clipboard")
              .font(.caption2)
              .foregroundStyle(.secondary)
          }
          Spacer()
          if !board.feedback.decision.isEmpty {
            Text(board.feedback.decision == "looks_good" ? "Looks Good" : "Needs Changes")
              .font(.caption2.weight(.semibold))
              .foregroundStyle(board.feedback.decision == "looks_good" ? .green : .orange)
          }
        }
      }
    }
    .padding(.vertical, 4)
  }

  private func priorityBadge(_ priority: String) -> some View {
    let lower = priority.lowercased()
    let color: Color = lower == "high" ? .red : (lower == "medium" ? .orange : .secondary)
    return Text(lower.uppercased())
      .font(.caption2.weight(.bold))
      .padding(.horizontal, 6)
      .padding(.vertical, 2)
      .background(color.opacity(0.16))
      .foregroundStyle(color)
      .clipShape(Capsule())
  }

  private func waitingStatusPill(_ board: ReviewBoardRecord) -> some View {
    let label = board.waiting ? "Waiting" : (board.status == "current" ? "Answered" : board.status.capitalized)
    let color: Color = board.waiting ? .orange : .green
    return Text(label)
      .font(.caption2.weight(.semibold))
      .padding(.horizontal, 6)
      .padding(.vertical, 2)
      .background(color.opacity(0.15))
      .foregroundStyle(color)
      .clipShape(Capsule())
  }

  private func loadBoards() async {
    guard apiClient.isConnected else { return }
    await MainActor.run {
      isLoading = true
      errorMessage = ""
    }
    do {
      let response = try await apiClient.fetchReviewBoards()
      await MainActor.run {
        boards = response.boards
        waitingCount = response.waiting
        isLoading = false
      }
    } catch {
      await MainActor.run {
        errorMessage = error.localizedDescription
        isLoading = false
      }
    }
  }

  private func applyUpdate(_ updated: ReviewBoardRecord) {
    if let idx = boards.firstIndex(where: { $0.id == updated.id }) {
      boards[idx] = updated
    } else {
      boards.insert(updated, at: 0)
    }
    waitingCount = boards.filter(\.waiting).count
  }
}
