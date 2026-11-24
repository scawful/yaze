import Combine
import Foundation
import Network
import SwiftUI
#if canImport(UIKit)
import UIKit
#endif

/// Races saved LAN, Tailscale, and Bonjour endpoints in parallel and keeps
/// connection state aligned with iOS network transitions and foregrounding.
@MainActor
final class GatewayAutoConnector: ObservableObject {
  enum RouteKind: String {
    case lan = "LAN"
    case tailscale = "Tailscale"
    case bonjour = "Bonjour"
    case connecting = "Connecting…"
    case offline = "Offline"
  }

  struct Candidate: Hashable {
    enum Source: Int, Comparable {
      case manualActive = 0
      case bonjour = 1
      case manualSecondary = 2
      case builtinFallback = 3

      static func < (lhs: Source, rhs: Source) -> Bool {
        lhs.rawValue < rhs.rawValue
      }
    }

    let host: DiscoveredHost
    let source: Source
    var routeKind: RouteKind {
      if host.isTailscaleHost {
        return .tailscale
      }
      return source == .bonjour ? .bonjour : .lan
    }
  }

  @Published private(set) var isProbing = false
  @Published private(set) var activeRoute: RouteKind = .offline
  @Published private(set) var lastProbeSummary = ""

  private var pathMonitor: NWPathMonitor?
  private var lastPathStatus: NWPath.Status = .requiresConnection
  private var lastInterfaceTypes: Set<NWInterface.InterfaceType> = []
  private var debounceTask: Task<Void, Never>?
  private var probeTask: Task<Void, Never>?
  private var verifyTask: Task<Void, Never>?
  private var pathIsSatisfied = true

  private static let builtinFallbacks: [DiscoveredHost] = [
    DiscoveredHost(
      id: "builtin-oracle-m5-local",
      name: "Oracle M5 (Bonjour/mDNS)",
      host: "Oracle-M5.local",
      port: 8080,
      useTLS: false
    ),
    DiscoveredHost(
      id: "builtin-oracle-m5-tailscale",
      name: "Oracle M5 (Tailscale)",
      host: "oracle-m5.tail23ff5d.ts.net",
      port: 8080,
      useTLS: false
    )
  ]

  static func routeKind(for host: DiscoveredHost?, connected: Bool, probing: Bool) -> RouteKind {
    if probing && !connected {
      return .connecting
    }
    guard connected, let host else {
      return .offline
    }
    if host.isTailscaleHost {
      return .tailscale
    }
    if host.id.hasPrefix("bonjour-") || host.name.localizedCaseInsensitiveContains("bonjour") {
      return .bonjour
    }
    return .lan
  }

  static func prioritizedCandidates(
    settings: YazeSettings,
    discoveredHosts: [DiscoveredHost]
  ) -> [Candidate] {
    var result: [Candidate] = []
    var seenKeys: Set<String> = []

    func appendIfNew(_ host: DiscoveredHost, source: Candidate.Source) {
      let cleanHost = DesktopDiscoveryService.sanitizeResolvedHost(host.host)
      guard !cleanHost.isEmpty else { return }
      var sanitized = host
      sanitized.host = cleanHost
      let key = "\(sanitized.useTLS ? "https" : "http")://\(cleanHost.lowercased()):\(sanitized.port)"
      guard seenKeys.insert(key).inserted else { return }
      result.append(Candidate(host: sanitized, source: source))
    }

    let activeId = settings.remote.activeDesktopHostId
    if let active = settings.remote.manualHosts.first(where: { $0.id == activeId }) {
      appendIfNew(active.asDiscoveredHost, source: .manualActive)
    }

    for discovered in discoveredHosts where !discovered.host.isEmpty {
      var tagged = discovered
      if !tagged.id.hasPrefix("bonjour-") {
        tagged = DiscoveredHost(
          id: "bonjour-\(discovered.id)",
          name: discovered.name,
          host: discovered.host,
          port: discovered.port,
          useTLS: discovered.useTLS,
          version: discovered.version,
          romTitle: discovered.romTitle,
          capabilities: discovered.capabilities
        )
      }
      appendIfNew(tagged, source: .bonjour)
    }

    for manual in settings.remote.manualHosts where manual.id != activeId {
      appendIfNew(manual.asDiscoveredHost, source: .manualSecondary)
    }

    for fallback in builtinFallbacks {
      appendIfNew(fallback, source: .builtinFallback)
    }

    return result
  }

  func startMonitoring(
    settingsStore: YazeSettingsStore,
    discovery: DesktopDiscoveryService,
    apiClient: DesktopAPIClient
  ) {
    guard pathMonitor == nil else { return }
    let monitor = NWPathMonitor()
    pathMonitor = monitor
    monitor.pathUpdateHandler = { [weak self] path in
      Task { @MainActor [weak self] in
        guard let self else { return }
        let satisfied = (path.status == .satisfied)
        let interfaces = Set(path.availableInterfaces.map(\.type))
        let changedStatus = (path.status != self.lastPathStatus)
        let changedInterfaces = (interfaces != self.lastInterfaceTypes)
        self.lastPathStatus = path.status
        self.lastInterfaceTypes = interfaces
        self.pathIsSatisfied = satisfied
        if !satisfied {
          if !apiClient.isConnected {
            self.activeRoute = .offline
            self.lastProbeSummary = "Network offline"
          }
          return
        }
        if !apiClient.isConnected || changedStatus {
          self.scheduleReconnect(
            settingsStore: settingsStore,
            discovery: discovery,
            apiClient: apiClient,
            delaySeconds: 0.45
          )
        } else if changedInterfaces {
          self.verifyOrFailover(
            settingsStore: settingsStore,
            discovery: discovery,
            apiClient: apiClient
          )
        }
      }
    }
    monitor.start(queue: DispatchQueue.global(qos: .utility))
  }

  func stopMonitoring() {
    pathMonitor?.cancel()
    pathMonitor = nil
    debounceTask?.cancel()
    debounceTask = nil
    probeTask?.cancel()
    probeTask = nil
    verifyTask?.cancel()
    verifyTask = nil
  }

  /// Checks that an active connection still responds on foregrounding or interface
  /// transitions, failing over to LAN/Bonjour/Tailscale automatically when stale.
  func verifyOrFailover(
    settingsStore: YazeSettingsStore,
    discovery: DesktopDiscoveryService,
    apiClient: DesktopAPIClient
  ) {
    guard apiClient.isConnected, let current = apiClient.connectedHost else {
      connectBestAvailable(
        settingsStore: settingsStore,
        discovery: discovery,
        apiClient: apiClient,
        force: false
      )
      return
    }
    verifyTask?.cancel()
    verifyTask = Task { @MainActor [weak self] in
      guard let self else { return }
      let healthy = await apiClient.probeHealth(for: current, timeout: 1.8)
      guard !Task.isCancelled else { return }
      if let healthy {
        self.activeRoute = Self.routeKind(for: current, connected: true, probing: false)
        // If connected over Tailscale while Wi-Fi is available, silently prefer LAN/Bonjour.
        if current.isTailscaleHost && self.lastInterfaceTypes.contains(.wifi) {
          let lanCandidates = Self.prioritizedCandidates(
            settings: settingsStore.settings,
            discoveredHosts: discovery.discoveredHosts
          ).filter { $0.routeKind != .tailscale }
          if !lanCandidates.isEmpty,
             let lanWinner = await Self.raceCandidates(lanCandidates, apiClient: apiClient),
             !Task.isCancelled {
            apiClient.adoptConnectedHost(lanWinner.candidate.host, health: lanWinner.health)
            self.activeRoute = lanWinner.candidate.routeKind
            self.lastProbeSummary = "\(lanWinner.candidate.routeKind.rawValue) (\(lanWinner.candidate.host.host):\(lanWinner.candidate.host.port))"
            return
          }
        }
        apiClient.adoptConnectedHost(current, health: healthy)
      } else {
        self.connectBestAvailable(
          settingsStore: settingsStore,
          discovery: discovery,
          apiClient: apiClient,
          force: true
        )
      }
    }
  }

  func scheduleReconnect(
    settingsStore: YazeSettingsStore,
    discovery: DesktopDiscoveryService,
    apiClient: DesktopAPIClient,
    delaySeconds: TimeInterval = 0.45
  ) {
    guard settingsStore.settings.remote.autoConnect || apiClient.isConnected else { return }
    debounceTask?.cancel()
    debounceTask = Task { @MainActor [weak self] in
      let ns = UInt64(max(0.05, delaySeconds) * 1_000_000_000)
      try? await Task.sleep(nanoseconds: ns)
      guard !Task.isCancelled, let self else { return }
      self.connectBestAvailable(
        settingsStore: settingsStore,
        discovery: discovery,
        apiClient: apiClient,
        force: false
      )
    }
  }

  func connectBestAvailable(
    settingsStore: YazeSettingsStore,
    discovery: DesktopDiscoveryService,
    apiClient: DesktopAPIClient,
    force: Bool = false
  ) {
    if !force && apiClient.isConnected {
      activeRoute = Self.routeKind(for: apiClient.connectedHost, connected: true, probing: false)
      return
    }
    if !force && isProbing {
      return
    }
    guard pathIsSatisfied || force else {
      activeRoute = .offline
      return
    }

    let candidates = Self.prioritizedCandidates(
      settings: settingsStore.settings,
      discoveredHosts: discovery.discoveredHosts
    )
    guard !candidates.isEmpty else {
      activeRoute = .offline
      lastProbeSummary = "No hosts configured yet"
      return
    }

    probeTask?.cancel()
    isProbing = true
    activeRoute = .connecting
    lastProbeSummary = "Probing \(candidates.count) route(s)…"

    probeTask = Task { @MainActor [weak self] in
      guard let self else { return }
      let winner = await Self.raceCandidates(candidates, apiClient: apiClient)
      guard !Task.isCancelled else { return }
      self.isProbing = false

      if let winner {
        apiClient.adoptConnectedHost(winner.candidate.host, health: winner.health)
        self.activeRoute = winner.candidate.routeKind
        self.lastProbeSummary = "\(winner.candidate.routeKind.rawValue) (\(winner.candidate.host.host):\(winner.candidate.host.port))"
        Self.triggerHapticSuccess()
      } else {
        if apiClient.isConnected && !force {
          self.activeRoute = Self.routeKind(for: apiClient.connectedHost, connected: true, probing: false)
        } else {
          if force {
            apiClient.disconnect()
          }
          self.activeRoute = .offline
          apiClient.lastError = "No gateway responded on LAN, Bonjour, or Tailscale"
          self.lastProbeSummary = "Tried \(candidates.map(\.host.host).joined(separator: ", "))"
        }
      }
    }
  }

  private struct ProbeWinner {
    let candidate: Candidate
    let health: HealthResponse
  }

  private static func raceCandidates(
    _ candidates: [Candidate],
    apiClient: DesktopAPIClient
  ) async -> ProbeWinner? {
    await withTaskGroup(of: ProbeWinner?.self) { group in
      for candidate in candidates {
        group.addTask {
          guard let health = await apiClient.probeHealth(for: candidate.host, timeout: 2.5) else {
            return nil
          }
          return ProbeWinner(candidate: candidate, health: health)
        }
      }

      var best: ProbeWinner?
      while let next = await group.next() {
        guard let found = next else { continue }
        if best == nil || found.candidate.source < best!.candidate.source {
          best = found
        }
        // Prefer LAN / Bonjour immediately without waiting on slower fallbacks;
        // if Tailscale responds first, allow 120ms for a fast LAN reply to win.
        if found.candidate.routeKind != .tailscale {
          group.cancelAll()
          return best
        } else if let earlyWin = best {
          try? await Task.sleep(nanoseconds: 120_000_000)
          while let poll = group.isEmpty ? nil : await group.next() {
            if let poll, poll.candidate.source < best!.candidate.source {
              best = poll
            }
          }
          group.cancelAll()
          return best ?? earlyWin
        }
      }
      return best
    }
  }

  private static func triggerHapticSuccess() {
    #if canImport(UIKit)
    let generator = UINotificationFeedbackGenerator()
    generator.notificationOccurred(.success)
    #endif
  }
}
