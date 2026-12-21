import Foundation
import SwiftUI

struct CompanionPairingPayload: Equatable {
  var host: String = ""
  var tailscaleHost: String = ""
  var port: UInt16 = 8080
  var token: String = ""
  var label: String = ""
  var useTLS: Bool = false

  var isEmpty: Bool {
    host.isEmpty && tailscaleHost.isEmpty && token.isEmpty
  }
}

enum CompanionPairingBootstrap {
  static func parseArguments(_ arguments: [String] = ProcessInfo.processInfo.arguments) -> CompanionPairingPayload? {
    var payload = CompanionPairingPayload()
    var index = 1

    func nextValue(after idx: inout Int) -> String? {
      guard idx + 1 < arguments.count else { return nil }
      idx += 1
      return arguments[idx].trimmingCharacters(in: .whitespacesAndNewlines)
    }

    while index < arguments.count {
      let arg = arguments[index]
      if arg == "-YazeBootstrapHost", let value = nextValue(after: &index) {
        payload.host = value
      } else if arg == "-YazeBootstrapTailscale", let value = nextValue(after: &index) {
        payload.tailscaleHost = value
      } else if arg == "-YazeBootstrapPort", let value = nextValue(after: &index), let port = UInt16(value), port > 0 {
        payload.port = port
      } else if arg == "-YazeBootstrapToken", let value = nextValue(after: &index) {
        payload.token = value
      } else if arg == "-YazeBootstrapLabel", let value = nextValue(after: &index) {
        payload.label = value
      } else if arg == "-YazeBootstrapTLS", let value = nextValue(after: &index) {
        payload.useTLS = (value == "1" || value.lowercased() == "true" || value.lowercased() == "yes")
      }
      index += 1
    }

    return payload.isEmpty ? nil : payload
  }

  static func parseURL(_ url: URL) -> CompanionPairingPayload? {
    guard let scheme = url.scheme?.lowercased(), scheme == "yaze" else {
      return nil
    }
    let hostAction = (url.host ?? "").lowercased()
    let pathAction = url.path.trimmingCharacters(in: CharacterSet(charactersIn: "/")).lowercased()
    guard hostAction == "pair" || pathAction == "pair" else {
      return nil
    }
    guard let components = URLComponents(url: url, resolvingAgainstBaseURL: false) else {
      return nil
    }

    var payload = CompanionPairingPayload()
    for item in components.queryItems ?? [] {
      let value = (item.value ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
      switch item.name.lowercased() {
      case "host":
        payload.host = value
      case "ts", "tailscale":
        payload.tailscaleHost = value
      case "port":
        if let port = UInt16(value), port > 0 {
          payload.port = port
        }
      case "token":
        payload.token = value
      case "label", "name":
        payload.label = value
      case "tls":
        payload.useTLS = (value == "1" || value.lowercased() == "true")
      default:
        break
      }
    }

    return payload.isEmpty ? nil : payload
  }

  @discardableResult
  static func apply(
    _ payload: CompanionPairingPayload,
    settingsStore: YazeSettingsStore,
    apiClient: DesktopAPIClient,
    connectNow: Bool
  ) -> String? {
    if !payload.token.isEmpty {
      apiClient.setAuthToken(payload.token, persistToKeychain: true)
    }

    let baseLabel = payload.label.isEmpty ? "Oracle M5" : payload.label
    var targetToConnect: YazeSettings.ManualHost?

    if !payload.tailscaleHost.isEmpty {
      let savedTailscale = settingsStore.saveManualRemoteHost(
        label: "\(baseLabel) (Tailscale)",
        host: payload.tailscaleHost,
        port: payload.port,
        useTLS: payload.useTLS
      )
      targetToConnect = savedTailscale
    }

    if !payload.host.isEmpty {
      let savedPrimary = settingsStore.saveManualRemoteHost(
        label: "\(baseLabel) (LAN)",
        host: payload.host,
        port: payload.port,
        useTLS: payload.useTLS
      )
      targetToConnect = savedPrimary
    }

    if !settingsStore.settings.remote.autoConnect {
      settingsStore.setRemoteAutoConnect(true)
    }

    if connectNow, let host = targetToConnect {
      apiClient.connect(to: host.asDiscoveredHost)
      return "Paired \(host.host):\(host.port)"
    }
    if !payload.token.isEmpty {
      return "Saved pairing token"
    }
    return nil
  }

  @discardableResult
  static func applyURLString(
    _ rawString: String,
    settingsStore: YazeSettingsStore,
    apiClient: DesktopAPIClient,
    connectNow: Bool = true
  ) -> String? {
    let trimmed = rawString.trimmingCharacters(in: .whitespacesAndNewlines)
    guard let url = URL(string: trimmed), let payload = parseURL(url) else {
      return nil
    }
    return apply(payload, settingsStore: settingsStore, apiClient: apiClient, connectNow: connectNow)
  }

  /// Accepts a `yaze://pair?...` link, an `http(s)://host[:port]` URL, or a bare Bearer token.
  @discardableResult
  static func applySmartClipboard(
    _ rawString: String,
    settingsStore: YazeSettingsStore,
    apiClient: DesktopAPIClient,
    connectNow: Bool = true
  ) -> String? {
    let trimmed = rawString.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !trimmed.isEmpty else { return nil }

    if let paired = applyURLString(trimmed, settingsStore: settingsStore, apiClient: apiClient, connectNow: connectNow) {
      return paired
    }

    if let components = URLComponents(string: trimmed),
       let scheme = components.scheme?.lowercased(),
       (scheme == "http" || scheme == "https"),
       let host = components.host?.trimmingCharacters(in: .whitespacesAndNewlines),
       !host.isEmpty {
      let port = UInt16(clamping: components.port ?? 8080)
      let saved = settingsStore.saveManualRemoteHost(
        label: host,
        host: host,
        port: port,
        useTLS: scheme == "https"
      )
      if connectNow {
        apiClient.connect(to: saved.asDiscoveredHost)
      }
      return "Saved \(saved.host):\(saved.port)"
    }

    let hasWhitespace = trimmed.rangeOfCharacter(from: .whitespacesAndNewlines) != nil
    if trimmed.count >= 20 && !hasWhitespace && !trimmed.contains("/") && !trimmed.contains(":") {
      apiClient.setAuthToken(trimmed, persistToKeychain: true)
      if connectNow, let active = settingsStore.activeManualRemoteHost {
        apiClient.connect(to: active.asDiscoveredHost)
      }
      return "Saved Bearer token to Keychain"
    }

    return nil
  }
}

#if YAZE_COMPANION_STANDALONE
@main
struct YazeCompanionApp: App {
  var body: some Scene {
    WindowGroup {
      CompanionTabView()
    }
  }
}
#endif
