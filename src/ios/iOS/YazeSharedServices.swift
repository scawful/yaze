import Combine
import Foundation
import SwiftUI

extension Notification.Name {
  static let yazeWorkspaceSwitchMode = Notification.Name("yaze.workspace.switchMode")
  static let yazePairingOpenURL = Notification.Name("yaze.pairing.openURL")
}

/// Shared services singleton so the SwiftUI Companion hub and ImGui overlay share
/// one gateway connection, Keychain token, Bonjour discovery, and settings store.
@MainActor
final class YazeSharedServices: ObservableObject {
  static let shared = YazeSharedServices()

  let settingsStore = YazeSettingsStore()
  let discovery = DesktopDiscoveryService()
  let apiClient = DesktopAPIClient()
  let autoConnector = GatewayAutoConnector()

  #if !YAZE_COMPANION_STANDALONE
  // The ImGui controller and its overlay are created lazily. A file action
  // requested from Home must survive that first presentation.
  @Published var fileAction: YazeFileAction?
  #endif
  @Published var requestedAnnotateTarget: CanvasTarget?
  @Published private(set) var didApplyLaunchBootstrap = false
  private var didStart = false

  private init() {}

  private var offlineFixture: Bool {
    #if targetEnvironment(simulator)
    return ProcessInfo.processInfo.environment["YAZE_STUDIO_OFFLINE_TEST"] == "1"
    #else
    return false
    #endif
  }

  func startIfNeeded(discover: Bool = false) {
    guard !didStart, !offlineFixture else { return }
    if !didApplyLaunchBootstrap {
      apiClient.reloadAuthTokenFromKeychain()
      applyLaunchBootstrapIfNeeded()
    }
    #if !YAZE_COMPANION_STANDALONE
    // Drawing or opening a local ROM must not trigger a Local Network prompt.
    // Keep automatic reconnect for configured desktop users.
    let remote = settingsStore.settings.remote
    let configured = !remote.manualHosts.isEmpty || !remote.activeDesktopHostId.isEmpty ||
      !apiClient.authToken.isEmpty
    guard discover || apiClient.isConnected || (remote.autoConnect && configured) else { return }
    #endif
    didStart = true
    discovery.startBrowsing()
    autoConnector.startMonitoring(
      settingsStore: settingsStore,
      discovery: discovery,
      apiClient: apiClient
    )
    if settingsStore.settings.remote.autoConnect {
      autoConnector.connectBestAvailable(
        settingsStore: settingsStore,
        discovery: discovery,
        apiClient: apiClient,
        force: false
      )
    }
  }

  func applyLaunchBootstrapIfNeeded() {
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

  func reconnectNow() {
    guard !offlineFixture else { return }
    startIfNeeded(discover:true)
    discovery.startBrowsing()
    autoConnector.connectBestAvailable(
      settingsStore: settingsStore,
      discovery: discovery,
      apiClient: apiClient,
      force: true
    )
  }

  func verifyOrFailover() {
    guard didStart, !offlineFixture,
          settingsStore.settings.remote.autoConnect || apiClient.isConnected else { return }
    discovery.startBrowsing()
    autoConnector.verifyOrFailover(
      settingsStore: settingsStore,
      discovery: discovery,
      apiClient: apiClient
    )
  }

  @discardableResult
  func handlePairingCode(_ raw: String) -> Bool {
    guard CompanionPairingBootstrap.applySmartClipboard(
      raw,
      settingsStore: settingsStore,
      apiClient: apiClient,
      connectNow: false
    ) != nil else {
      apiClient.lastError = "QR code is not a valid yaze://pair link or host URL."
      return false
    }
    reconnectNow()
    return true
  }

  @discardableResult
  func handleIncomingURL(_ url: URL) -> Bool {
    guard let payload = CompanionPairingBootstrap.parseURL(url) else {
      return false
    }
    CompanionPairingBootstrap.apply(
      payload,
      settingsStore: settingsStore,
      apiClient: apiClient,
      connectNow: false
    )
    reconnectNow()
    return true
  }
}

#if !YAZE_COMPANION_STANDALONE
enum YazeFileAction { case openRom, openProject, projects }
#endif

/// Switches between the native SwiftUI Workspace and the live SDL2 + ImGui editor canvas.
enum YazeWorkspaceSwitcher {
  static var isImGuiAvailable: Bool {
    #if YAZE_COMPANION_STANDALONE
    return false
    #else
    return true
    #endif
  }

  @MainActor
  static func openImGui(editor: String? = nil, roomID: Int? = nil) {
    #if !YAZE_COMPANION_STANDALONE
    YazeIOSBridge.switchToImGui(editor: editor, roomID: roomID ?? -1)
    #endif
  }

  #if !YAZE_COMPANION_STANDALONE
  @MainActor
  static func openFiles(_ action: YazeFileAction) {
    openImGui()
    DispatchQueue.main.async { YazeSharedServices.shared.fileAction = action }
  }
  #endif

  @MainActor
  static func openCompanion() {
    #if !YAZE_COMPANION_STANDALONE
    YazeIOSBridge.switchToCompanionWorkspace()
    #endif
  }
}
