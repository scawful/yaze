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
  @State private var didApplyLaunchBootstrap = false
  @State private var fallbackHostsQueue: [YazeSettings.ManualHost] = []
  @State private var isAutoFallbackEnabled = false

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
      applyLaunchBootstrapIfNeeded()
      discovery.startBrowsing()
      attemptAutoConnectIfNeeded()
    }
    .onOpenURL { url in
      guard let payload = CompanionPairingBootstrap.parseURL(url) else { return }
      isAutoFallbackEnabled = false
      fallbackHostsQueue.removeAll()
      didAttemptAutoConnect = true
      CompanionPairingBootstrap.apply(
        payload,
        settingsStore: settingsStore,
        apiClient: apiClient,
        connectNow: true
      )
      queueRemainingFallbackHosts(excludingId: settingsStore.activeManualRemoteHost?.id)
    }
    .onChange(of: discovery.discoveredHosts) { _, _ in
      attemptAutoConnectIfNeeded()
    }
    .onChange(of: apiClient.lastError) { _, errorText in
      guard !errorText.isEmpty,
            isAutoFallbackEnabled,
            !apiClient.isConnected,
            !apiClient.isConnecting,
            !fallbackHostsQueue.isEmpty else {
        return
      }
      let nextHost = fallbackHostsQueue.removeFirst()
      settingsStore.setActiveRemoteHostId(nextHost.id)
      apiClient.connect(to: nextHost.asDiscoveredHost)
    }
    .onChange(of: apiClient.isConnected) { _, connected in
      if connected {
        isAutoFallbackEnabled = false
        fallbackHostsQueue.removeAll()
        Task {
          await refreshWaitingBadge()
        }
      } else {
        waitingProposalsCount = 0
      }
    }
  }

  private func applyLaunchBootstrapIfNeeded() {
    guard !didApplyLaunchBootstrap else { return }
    didApplyLaunchBootstrap = true
    if let payload = CompanionPairingBootstrap.parseArguments() {
      CompanionPairingBootstrap.apply(
        payload,
        settingsStore: settingsStore,
        apiClient: apiClient,
        connectNow: false
      )
    }
  }

  private func queueRemainingFallbackHosts(excludingId: String?) {
    fallbackHostsQueue = settingsStore.settings.remote.manualHosts.filter {
      $0.id != excludingId && !$0.host.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
    }
    isAutoFallbackEnabled = !fallbackHostsQueue.isEmpty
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
      queueRemainingFallbackHosts(excludingId: active.id)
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
