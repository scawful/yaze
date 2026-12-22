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

  @ObservedObject private var sharedServices = YazeSharedServices.shared
  @ObservedObject private var settingsStore = YazeSharedServices.shared.settingsStore
  @ObservedObject private var discovery = YazeSharedServices.shared.discovery
  @ObservedObject private var apiClient = YazeSharedServices.shared.apiClient
  @ObservedObject private var autoConnector = YazeSharedServices.shared.autoConnector

  @State private var selectedTab: Tab = .proposals
  @State private var reviewing = false
  @State private var waitingProposalsCount: Int = 0
  @State private var waitingReviewsCount: Int = 0
  @State private var showQRScanner = false

  private var openImGuiHandler: (() -> Void)? {
    YazeWorkspaceSwitcher.isImGuiAvailable ? { YazeWorkspaceSwitcher.openImGui() } : nil
  }

  private func openInAnnotate(_ target: CanvasTarget) {
    sharedServices.requestedAnnotateTarget = target
    selectedTab = .annotate
  }

  private func showConnection() {
    selectedTab = .connect
    reviewing = true
  }

  private func reconnectNow() {
    sharedServices.reconnectNow()
  }

  private func handlePairingCode(_ raw: String) {
    if !sharedServices.handlePairingCode(raw) {
      showConnection()
    }
  }

  private var reviewTabs: some View {
    TabView(selection: $selectedTab) {
      UnifiedReviewDeckView(
        apiClient: apiClient,
        waitingCount: $waitingProposalsCount,
        routeKind: autoConnector.activeRoute,
        isProbing: autoConnector.isProbing,
        onReconnect: reconnectNow,
        onScanQR: { showQRScanner = true },
        onOpenConnect: showConnection,
        onOpenAnnotate: openInAnnotate,
        onOpenImGui: openImGuiHandler
      )
      .tabItem {
        Label("Inbox", systemImage: "tray.full.fill")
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
        onOpenConnect: showConnection,
        onOpenImGui: openImGuiHandler
      )
      .tabItem {
        Label("Reviews", systemImage: "checklist.checked")
      }
      .badge(waitingReviewsCount)
      .tag(Tab.reviews)

      RemoteAnnotationReviewView(
        apiClient: apiClient,
        requestedTarget: $sharedServices.requestedAnnotateTarget,
        isProbing: autoConnector.isProbing,
        onReconnect: reconnectNow,
        onScanQR: { showQRScanner = true },
        onOpenConnect: showConnection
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
          onOpenConnect: showConnection,
          onOpenAnnotate: openInAnnotate,
          onOpenImGui: openImGuiHandler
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
        onScanQR: { showQRScanner = true },
        onOpenImGui: openImGuiHandler
      )
      .tabItem {
        Label("Connect", systemImage: "desktopcomputer")
      }
      .tag(Tab.connect)
    }
  }

  var body: some View {
    Group {
      #if YAZE_COMPANION_STANDALONE
      reviewTabs
      #else
      if reviewing {
        reviewTabs.onAppear { sharedServices.startIfNeeded(discover:true) }
          .safeAreaInset(edge: .top, spacing: 0) {
          HStack {
            Button("Home", systemImage:"house") { reviewing = false }
              .frame(minHeight:44).accessibilityIdentifier("review.home")
            Spacer()
            Button("ImGui editors", systemImage:"macwindow") { YazeWorkspaceSwitcher.openImGui() }
              .frame(minHeight:44)
          }.padding(.horizontal).background(.bar)
        }
      } else {
        YazeHome(reviews: {
          selectedTab = .proposals
          reviewing = true
        }, openTab: { tab in
          selectedTab = tab
          reviewing = true
        })
      }
      #endif
    }
    .onReceive(NotificationCenter.default.publisher(for:.yazeWorkspaceSwitchMode)) { note in
      if note.userInfo?["mode"] as? String == "companion" { reviewing = false }
    }
    .fullScreenCover(isPresented: $showQRScanner) {
      QRPairingScannerView { code in
        handlePairingCode(code)
      }
    }
    .onAppear {
      sharedServices.startIfNeeded()
      if apiClient.isConnected {
        Task {
          await refreshWaitingBadge()
        }
      }
    }
    .onChange(of: scenePhase) { _, phase in
      guard phase == .active else { return }
      sharedServices.verifyOrFailover()
      if apiClient.isConnected {
        Task {
          await refreshWaitingBadge()
        }
      }
    }
    .onReceive(NotificationCenter.default.publisher(for: .yazePairingOpenURL)) { notification in
      if let url = notification.userInfo?["url"] as? URL {
        _ = sharedServices.handleIncomingURL(url)
      }
    }
    .onOpenURL { url in
      _ = sharedServices.handleIncomingURL(url)
    }
    .onChange(of: discovery.discoveredHosts) { _, hosts in
      if settingsStore.settings.remote.autoConnect && !apiClient.isConnected && hosts.contains(where: { !$0.host.isEmpty }) {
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

  private func refreshWaitingBadge() async {
    guard apiClient.isConnected else { return }
    async let unifiedTask = try? apiClient.fetchReviewItems()
    async let reviewsTask = try? apiClient.fetchReviewBoards()
    let (unifiedList, reviewsList) = await (unifiedTask, reviewsTask)
    await MainActor.run {
      if let unifiedList {
        waitingProposalsCount = unifiedList.waiting
      }
      if let reviewsList {
        waitingReviewsCount = reviewsList.waiting
      }
    }
  }
}
