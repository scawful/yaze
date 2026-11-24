import SwiftUI
import UIKit

@objc(YazeCompanionHostingController)
final class YazeCompanionHostingController: UIHostingController<CompanionTabView> {
  @objc init() {
    super.init(rootView: CompanionTabView())
  }

  @objc required dynamic init?(coder aDecoder: NSCoder) {
    super.init(coder: aDecoder, rootView: CompanionTabView())
  }
}

@objc(YazeCompanionFactory)
final class YazeCompanionFactory: NSObject {
  @objc static func makeRootViewController() -> UIViewController {
    YazeCompanionHostingController()
  }
}

struct CompanionTabView: View {
  enum Tab: Hashable {
    case proposals
    case annotate
    case board
    case connect
  }

  @StateObject private var settingsStore = YazeSettingsStore()
  @StateObject private var discovery = DesktopDiscoveryService()
  @StateObject private var apiClient = DesktopAPIClient()

  @State private var selectedTab: Tab = .proposals
  @State private var waitingProposalsCount: Int = 0
  @State private var didAttemptAutoConnect = false

  var body: some View {
    TabView(selection: $selectedTab) {
      ProposalInboxView(apiClient: apiClient, waitingCount: $waitingProposalsCount)
        .tabItem {
          Label("Proposals", systemImage: "tray.full")
        }
        .badge(waitingProposalsCount)
        .tag(Tab.proposals)

      RemoteAnnotationReviewView(apiClient: apiClient)
        .tabItem {
          Label("Annotate", systemImage: "pencil.and.outline")
        }
        .tag(Tab.annotate)

      NavigationStack {
        ProgressionDashboardView(apiClient: apiClient)
      }
      .tabItem {
        Label("Board", systemImage: "diamond.fill")
      }
      .tag(Tab.board)

      DesktopConnectionView(
        apiClient: apiClient,
        discovery: discovery,
        settingsStore: settingsStore
      )
      .tabItem {
        Label("Connect", systemImage: "desktopcomputer")
      }
      .tag(Tab.connect)
    }
    .onAppear {
      apiClient.reloadAuthTokenFromKeychain()
      discovery.startBrowsing()
      attemptAutoConnectIfNeeded()
    }
    .onChange(of: discovery.discoveredHosts) { _, _ in
      attemptAutoConnectIfNeeded()
    }
    .onChange(of: apiClient.isConnected) { _, connected in
      if connected {
        Task {
          await refreshWaitingBadge()
        }
      } else {
        waitingProposalsCount = 0
      }
    }
  }

  private func attemptAutoConnectIfNeeded() {
    guard !didAttemptAutoConnect,
          settingsStore.settings.remote.autoConnect,
          !apiClient.isConnected,
          !apiClient.isConnecting else {
      return
    }

    if let active = settingsStore.activeManualRemoteHost,
       !active.host.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
      didAttemptAutoConnect = true
      apiClient.connect(to: active.asDiscoveredHost)
      return
    }

    if let discovered = discovery.discoveredHosts.first(where: { !$0.host.isEmpty }) {
      didAttemptAutoConnect = true
      apiClient.connect(to: discovered)
    }
  }

  private func refreshWaitingBadge() async {
    guard apiClient.isConnected else { return }
    if let list = try? await apiClient.fetchProposals() {
      await MainActor.run {
        waitingProposalsCount = list.waitingCount
      }
    }
  }
}
