import Foundation
import Network
import Combine

/// A host discovered via Bonjour `_yaze._tcp.` or saved manually/Tailscale.
struct DiscoveredHost: Identifiable, Hashable, Codable {
  let id: String          // endpoint description or saved host ID
  let name: String
  var host: String = ""
  var port: UInt16 = 8080
  var useTLS: Bool = false
  var version: String = ""
  var romTitle: String = ""
  var capabilities: String = ""

  var baseURL: String {
    let scheme = useTLS ? "https" : "http"
    return "\(scheme)://\(host):\(port)"
  }

  var isTailscaleHost: Bool {
    let lower = host.lowercased()
    return lower.hasSuffix(".ts.net") || lower == "oracle-m5" || lower.hasPrefix("100.")
  }

  var capabilityList: [String] {
    capabilities
      .split(separator: ",")
      .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
      .filter { !$0.isEmpty }
  }
}

struct BonjourTXTMetadata: Equatable {
  var version: String = ""
  var romTitle: String = ""
  var capabilities: String = ""
}

/// Browses the LAN for `_yaze._tcp.` services using Network framework.
final class DesktopDiscoveryService: ObservableObject {
  @Published var discoveredHosts: [DiscoveredHost] = []
  @Published var isSearching = false

  private var browser: NWBrowser?
  private var connections: [String: NWConnection] = [:]

  static func decodeTXTRecord(_ txtRecord: NWTXTRecord) -> BonjourTXTMetadata {
    func stringValue(for key: String) -> String {
      guard let entry = txtRecord.getEntry(for: key) else { return "" }
      switch entry {
      case .string(let value):
        return value
      case .data(let data):
        return String(data: data, encoding: .utf8) ?? ""
      case .empty, .none:
        return ""
      @unknown default:
        return ""
      }
    }

    return BonjourTXTMetadata(
      version: stringValue(for: "version"),
      romTitle: stringValue(for: "rom"),
      capabilities: stringValue(for: "capabilities")
    )
  }

  static func decodeTXTEntries(_ entries: [String: String]) -> BonjourTXTMetadata {
    var record = NWTXTRecord()
    for (key, value) in entries {
      record[key] = value
    }
    return decodeTXTRecord(record)
  }

  func startBrowsing() {
    guard browser == nil else { return }

    let params = NWParameters()
    params.includePeerToPeer = true
    let descriptor = NWBrowser.Descriptor.bonjour(type: "_yaze._tcp.", domain: nil)
    let browserInstance = NWBrowser(for: descriptor, using: params)

    browserInstance.stateUpdateHandler = { [weak self] state in
      DispatchQueue.main.async {
        switch state {
        case .ready:
          self?.isSearching = true
        case .failed, .cancelled:
          self?.isSearching = false
        default:
          break
        }
      }
    }

    browserInstance.browseResultsChangedHandler = { [weak self] results, _ in
      self?.handleResults(results)
    }

    browserInstance.start(queue: .main)
    browser = browserInstance
    isSearching = true
  }

  func stopBrowsing() {
    browser?.cancel()
    browser = nil
    isSearching = false
    connections.values.forEach { $0.cancel() }
    connections.removeAll()
  }

  private func handleResults(_ results: Set<NWBrowser.Result>) {
    let existingById = Dictionary(uniqueKeysWithValues: discoveredHosts.map { ($0.id, $0) })
    var hosts: [DiscoveredHost] = []

    for result in results {
      guard case let .service(name, _, _, _) = result.endpoint else { continue }

      let hostId = "\(result.endpoint)"
      var host = existingById[hostId] ?? DiscoveredHost(id: hostId, name: name)

      if case let .bonjour(txtRecord) = result.metadata {
        let meta = Self.decodeTXTRecord(txtRecord)
        host.version = meta.version
        host.romTitle = meta.romTitle
        host.capabilities = meta.capabilities
      }

      hosts.append(host)
      resolveEndpoint(result.endpoint, hostId: host.id)
    }

    DispatchQueue.main.async {
      self.discoveredHosts = hosts.sorted { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
    }
  }

  static func sanitizeResolvedHost(_ raw: String) -> String {
    var trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
    let wasBracketed = trimmed.hasPrefix("[") && trimmed.hasSuffix("]")
    if wasBracketed {
      trimmed.removeFirst()
      trimmed.removeLast()
    }
    if let scopeIdx = trimmed.firstIndex(of: "%") {
      trimmed = String(trimmed[..<scopeIdx])
    }
    if trimmed.contains(":") {
      return "[\(trimmed)]"
    }
    return trimmed
  }

  private func resolveEndpoint(_ endpoint: NWEndpoint, hostId: String) {
    connections[hostId]?.cancel()

    let tcpParams = NWParameters.tcp
    if let ipOptions = tcpParams.defaultProtocolStack.internetProtocol as? NWProtocolIP.Options {
      ipOptions.version = .v4
    }
    let connection = NWConnection(to: endpoint, using: tcpParams)
    connections[hostId] = connection

    connection.stateUpdateHandler = { [weak self] state in
      guard case .ready = state else { return }
      if let innerEndpoint = connection.currentPath?.remoteEndpoint,
         case let .hostPort(host, port) = innerEndpoint {
        let rawHost: String
        switch host {
        case .ipv4(let addr):
          rawHost = "\(addr)"
        case .ipv6(let addr):
          rawHost = "\(addr)"
        case .name(let name, _):
          rawHost = name
        @unknown default:
          rawHost = "\(host)"
        }
        let hostStr = Self.sanitizeResolvedHost(rawHost)
        DispatchQueue.main.async {
          if let idx = self?.discoveredHosts.firstIndex(where: { $0.id == hostId }) {
            self?.discoveredHosts[idx].host = hostStr
            self?.discoveredHosts[idx].port = port.rawValue
          }
        }
      }
      connection.cancel()
      DispatchQueue.main.async {
        self?.connections.removeValue(forKey: hostId)
      }
    }

    connection.start(queue: .global(qos: .userInitiated))
  }
}
