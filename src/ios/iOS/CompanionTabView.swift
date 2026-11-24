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
    case reviews
    case annotate
    case board
    case connect
  }

  @Environment(\.scenePhase) private var scenePhase

  @StateObject private var settingsStore = YazeSettingsStore()
  @StateObject private var discovery = DesktopDiscoveryService()
  @StateObject private var apiClient = DesktopAPIClient()
  @StateObject private var autoConnector = GatewayAutoConnector()

  @State private var selectedTab: Tab = .proposals
  @State private var waitingProposalsCount: Int = 0
  @State private var waitingReviewsCount: Int = 0
  @State private var requestedAnnotateTarget: CanvasTarget?
  @State private var didApplyLaunchBootstrap = false
  @State private var showQRScanner = false

  private func openInAnnotate(_ target: CanvasTarget) {
    requestedAnnotateTarget = target
    selectedTab = .annotate
  }

  private func reconnectNow() {
    discovery.startBrowsing()
    autoConnector.connectBestAvailable(
      settingsStore: settingsStore,
      discovery: discovery,
      apiClient: apiClient,
      force: true
    )
  }

  private func handlePairingCode(_ raw: String) {
    guard let result = CompanionPairingBootstrap.applySmartClipboard(
      raw,
      settingsStore: settingsStore,
      apiClient: apiClient,
      connectNow: false
    ) else {
      selectedTab = .connect
      apiClient.lastError = "QR code is not a valid yaze://pair link or host URL."
      return
    }
    _ = result
    reconnectNow()
  }

  var body: some View {
    TabView(selection: $selectedTab) {
      ProposalInboxView(
        apiClient: apiClient,
        waitingCount: $waitingProposalsCount,
        routeKind: autoConnector.activeRoute,
        isProbing: autoConnector.isProbing,
        onReconnect: reconnectNow,
        onScanQR: { showQRScanner = true },
        onOpenConnect: { selectedTab = .connect },
        onOpenAnnotate: openInAnnotate
      )
      .tabItem {
        Label("Proposals", systemImage: "tray.full")
      }
      .badge(waitingProposalsCount)
      .tag(Tab.proposals)

      ReviewBoardsView(
        apiClient: apiClient,
        waitingCount: $waitingReviewsCount,
        routeKind: autoConnector.activeRoute,
        isProbing: autoConnector.isProbing,
        onReconnect: reconnectNow,
        onScanQR: { showQRScanner = true },
        onOpenConnect: { selectedTab = .connect }
      )
      .tabItem {
        Label("Reviews", systemImage: "checklist.checked")
      }
      .badge(waitingReviewsCount)
      .tag(Tab.reviews)

      RemoteAnnotationReviewView(
        apiClient: apiClient,
        requestedTarget: $requestedAnnotateTarget,
        isProbing: autoConnector.isProbing,
        onReconnect: reconnectNow,
        onScanQR: { showQRScanner = true },
        onOpenConnect: { selectedTab = .connect }
      )
      .tabItem {
        Label("Annotate", systemImage: "pencil.and.outline")
      }
      .tag(Tab.annotate)

      NavigationStack {
        ProgressionDashboardView(
          apiClient: apiClient,
          routeKind: autoConnector.activeRoute,
          isProbing: autoConnector.isProbing,
          onReconnect: reconnectNow,
          onScanQR: { showQRScanner = true },
          onOpenConnect: { selectedTab = .connect },
          onOpenAnnotate: openInAnnotate
        )
      }
      .tabItem {
        Label("Board", systemImage: "diamond.fill")
      }
      .tag(Tab.board)

      DesktopConnectionView(
        apiClient: apiClient,
        discovery: discovery,
        settingsStore: settingsStore,
        autoConnector: autoConnector,
        onScanQR: { showQRScanner = true }
      )
      .tabItem {
        Label("Connect", systemImage: "desktopcomputer")
      }
      .tag(Tab.connect)
    }
    .sheet(isPresented: $showQRScanner) {
      QRPairingScannerView { code in
        handlePairingCode(code)
      }
    }
    .onAppear {
      apiClient.reloadAuthTokenFromKeychain()
      applyLaunchBootstrapIfNeeded()
      discovery.startBrowsing()
      autoConnector.startMonitoring(
        settingsStore: settingsStore,
        discovery: discovery,
        apiClient: apiClient
      )
      autoConnector.connectBestAvailable(
        settingsStore: settingsStore,
        discovery: discovery,
        apiClient: apiClient,
        force: false
      )
    }
    .onChange(of: scenePhase) { _, phase in
      guard phase == .active else { return }
      discovery.startBrowsing()
      autoConnector.verifyOrFailover(
        settingsStore: settingsStore,
        discovery: discovery,
        apiClient: apiClient
      )
      if apiClient.isConnected {
        Task {
          await refreshWaitingBadge()
        }
      }
    }
    .onOpenURL { url in
      if let payload = CompanionPairingBootstrap.parseURL(url) {
        CompanionPairingBootstrap.apply(
          payload,
          settingsStore: settingsStore,
          apiClient: apiClient,
          connectNow: false
        )
        reconnectNow()
      }
    }
    .onChange(of: discovery.discoveredHosts) { _, hosts in
      if !apiClient.isConnected && hosts.contains(where: { !$0.host.isEmpty }) {
        autoConnector.connectBestAvailable(
          settingsStore: settingsStore,
          discovery: discovery,
          apiClient: apiClient,
          force: false
        )
      }
    }
    .onChange(of: apiClient.isConnected) { _, connected in
      if connected {
        Task {
          await refreshWaitingBadge()
        }
      } else {
        waitingProposalsCount = 0
        waitingReviewsCount = 0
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

  private func refreshWaitingBadge() async {
    guard apiClient.isConnected else { return }
    async let proposalsTask = try? apiClient.fetchProposals()
    async let reviewsTask = try? apiClient.fetchReviewBoards()
    let (proposalsList, reviewsList) = await (proposalsTask, reviewsTask)
    await MainActor.run {
      if let proposalsList {
        waitingProposalsCount = proposalsList.waitingCount
      }
      if let reviewsList {
        waitingReviewsCount = reviewsList.waiting
      }
    }
  }
}
