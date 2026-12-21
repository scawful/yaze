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

  @Published var requestedAnnotateTarget: CanvasTarget?
  @Published private(set) var didApplyLaunchBootstrap = false
  private var didStart = false

  private init() {}

  func startIfNeeded() {
    guard !didStart else { return }
    didStart = true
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
    discovery.startBrowsing()
    autoConnector.connectBestAvailable(
      settingsStore: settingsStore,
      discovery: discovery,
      apiClient: apiClient,
      force: true
    )
  }

  func verifyOrFailover() {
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

  @MainActor
  static func openCompanion() {
    #if !YAZE_COMPANION_STANDALONE
    YazeIOSBridge.switchToCompanionWorkspace()
    #endif
  }
}
