import SwiftUI

/// Live view of AFS agent board sections, inbox messages, and Heavy / ROM locks
/// proxied via `/api/v1/board/api/agents`.
struct AgentsStatusView: View {
  @ObservedObject var apiClient: DesktopAPIClient

  @State private var agentsData: BoardAgentsResponse?
  @State private var showClosedAgents = false
  @State private var isLoading = false
  @State private var errorMessage = ""

  private var visibleAgents: [BoardAgentSection] {
    guard let agentsData else { return [] }
    return showClosedAgents ? agentsData.board : agentsData.board.filter { !$0.closed }
  }

  var body: some View {
    List {
      if !apiClient.isConnected {
        Section {
          ContentUnavailableView(
            "Desktop Disconnected",
            systemImage: "person.2.slash",
            description: Text("Connect to Yaze Desktop or z3ed to view live agent status and locks.")
          )
        }
      } else {
        if !errorMessage.isEmpty {
          Section {
            HStack {
              Label(errorMessage, systemImage: "exclamationmark.triangle.fill")
                .font(.caption)
                .foregroundStyle(.orange)
              Spacer()
              Button("Retry") { Task { await refresh() } }
                .font(.caption.weight(.semibold))
            }
          }
        }

        if let data = agentsData {
          locksSection(data.locks)

          if !data.goal.isEmpty {
            Section("Current Goal") {
              Text(data.goal)
                .font(.subheadline)
            }
          }

          Section {
            Toggle("Show Archived / Done Agents", isOn: $showClosedAgents)
            if visibleAgents.isEmpty {
              Text("No active agents")
                .font(.subheadline)
                .foregroundStyle(.secondary)
            } else {
              ForEach(visibleAgents) { agent in
                agentRow(agent)
              }
            }
          } header: {
            Text("Agents (\(visibleAgents.count))")
          }

          if !data.inbox.isEmpty {
            Section("Recent Inbox (\(min(data.inbox.count, 20)))") {
              ForEach(data.inbox.prefix(20)) { msg in
                VStack(alignment: .leading, spacing: 4) {
                  HStack {
                    if !msg.status.isEmpty {
                      Text(msg.status)
                        .font(.caption2.weight(.bold))
                        .padding(.horizontal, 6)
                        .padding(.vertical, 1)
                        .background(statusColor(msg.status).opacity(0.16))
                        .foregroundStyle(statusColor(msg.status))
                        .clipShape(Capsule())
                    }
                    Text("\(msg.sender) → \(msg.recipient)")
                      .font(.caption.weight(.semibold))
                    Spacer()
                    Text("\(msg.date) \(msg.time)")
                      .font(.caption2)
                      .foregroundStyle(.secondary)
                  }
                  Text(msg.text)
                    .font(.caption)
                }
                .padding(.vertical, 2)
              }
            }
          }
        } else if isLoading {
          Section {
            HStack {
              ProgressView()
              Text("Loading agent status…")
                .font(.subheadline)
                .foregroundStyle(.secondary)
            }
          }
        }
      }
    }
    .navigationTitle("Agents & Locks")
    .navigationBarTitleDisplayMode(.inline)
    .toolbar {
      ToolbarItem(placement: .topBarTrailing) {
        Button {
          Task { await refresh() }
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
    .refreshable {
      await refresh()
    }
    .task(id: apiClient.isConnected) {
      if apiClient.isConnected {
        await refresh()
      }
    }
  }

  private func locksSection(_ locks: BoardLocks) -> some View {
    Section("Shared Locks") {
      HStack {
        Image(systemName: locks.isHeavyLocked ? "lock.fill" : "lock.open.fill")
          .foregroundStyle(locks.isHeavyLocked ? .orange : .green)
        VStack(alignment: .leading, spacing: 2) {
          Text("Heavy Build Lock")
            .font(.subheadline.weight(.semibold))
          Text(locks.heavy ?? "Free")
            .font(.caption)
            .foregroundStyle(.secondary)
        }
        Spacer()
        Text(locks.isHeavyLocked ? "HELD" : "FREE")
          .font(.caption2.weight(.bold))
          .padding(.horizontal, 8)
          .padding(.vertical, 3)
          .background((locks.isHeavyLocked ? Color.orange : Color.green).opacity(0.15))
          .foregroundStyle(locks.isHeavyLocked ? .orange : .green)
          .clipShape(Capsule())
      }

      HStack {
        Image(systemName: locks.isRomLocked ? "externaldrive.badge.exclamationmark" : "externaldrive.badge.checkmark")
          .foregroundStyle(locks.isRomLocked ? .red : .green)
        VStack(alignment: .leading, spacing: 2) {
          Text("Project ROM Lock")
            .font(.subheadline.weight(.semibold))
          Text(locks.projectRom)
            .font(.caption)
            .foregroundStyle(.secondary)
        }
        Spacer()
        Text(locks.isRomLocked ? "LOCKED" : "FREE")
          .font(.caption2.weight(.bold))
          .padding(.horizontal, 8)
          .padding(.vertical, 3)
          .background((locks.isRomLocked ? Color.red : Color.green).opacity(0.15))
          .foregroundStyle(locks.isRomLocked ? .red : .green)
          .clipShape(Capsule())
      }
    }
  }

  private func agentRow(_ agent: BoardAgentSection) -> some View {
    VStack(alignment: .leading, spacing: 4) {
      HStack {
        Text(agent.name)
          .font(.subheadline.weight(.semibold))
        Spacer()
        Text(agent.closed ? "Closed" : "Active")
          .font(.caption2.weight(.semibold))
          .padding(.horizontal, 6)
          .padding(.vertical, 2)
          .background((agent.closed ? Color.gray : Color.green).opacity(0.16))
          .foregroundStyle(agent.closed ? .gray : .green)
          .clipShape(Capsule())
      }
      if !agent.title.isEmpty {
        Text(agent.title)
          .font(.caption)
          .foregroundStyle(.secondary)
      }
      if !agent.date.isEmpty {
        Text(agent.date)
          .font(.caption2)
          .foregroundStyle(.tertiary)
      }
      ForEach(agent.lines.prefix(3), id: \.self) { line in
        Text(line)
          .font(.caption2)
          .foregroundStyle(.secondary)
          .lineLimit(2)
      }
    }
    .padding(.vertical, 2)
  }

  private func statusColor(_ status: String) -> Color {
    switch status.uppercased() {
    case "DONE", "LANDED", "READY": return .green
    case "BLOCKED", "STOP": return .red
    case "FYI": return .blue
    default: return .orange
    }
  }

  private func refresh() async {
    guard apiClient.isConnected else { return }
    await MainActor.run {
      isLoading = true
      errorMessage = ""
    }
    do {
      let response = try await apiClient.fetchBoardAgents()
      await MainActor.run {
        agentsData = response
        isLoading = false
      }
    } catch {
      await MainActor.run {
        errorMessage = error.localizedDescription
        isLoading = false
      }
    }
  }
}
