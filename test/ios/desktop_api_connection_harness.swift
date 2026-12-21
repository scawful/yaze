import Foundation

private final class MockDesktopProtocol: URLProtocol {
  static var capturedRequests: [URLRequest] = []

  override class func canInit(with request: URLRequest) -> Bool { true }
  override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }
  private var work: DispatchWorkItem?

  override func startLoading() {
    MockDesktopProtocol.capturedRequests.append(request)
    let slow = request.url?.host == "slow.test"
    let path = request.url?.path ?? ""
    let item = DispatchWorkItem { [weak self] in
      guard let self else { return }
      let status = self.request.url?.host == "failed.test" ? 503 : 200
      let response = HTTPURLResponse(
        url: self.request.url!,
        statusCode: status,
        httpVersion: nil,
        headerFields: nil
      )!
      self.client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
      let payload: String
      if path == "/api/v1/proposals" {
        payload = """
        {"proposals_dir":"/tmp/proposals","total_count":0,"waiting_count":0,"proposals":[]}
        """
      } else {
        payload = """
        {"status":"ok","version":"0.8.0","service":"yaze-desktop","rom_sha1":"9e1a707bc77a1f7f","auth_required":true,"board_proxy":true,"capabilities":["proposals","annotations","render","board"],"discovery":"bonjour"}
        """
      }
      self.client?.urlProtocol(self, didLoad: Data(payload.utf8))
      self.client?.urlProtocolDidFinishLoading(self)
    }
    work = item
    DispatchQueue.main.asyncAfter(deadline: .now() + (slow ? 0.15 : 0.01), execute: item)
  }

  override func stopLoading() { work?.cancel() }
}

@main
struct ConnectionHarness {
  static func testRoomZoomRequests() {
    func request(_ zoom: Float, _ layers: [String] = [], room: Int = 116,
                 host: String = "desktop", connected: Bool = true,
                 refresh: Int = 0) -> RemoteRoomRequest {
      RemoteRoomRequest(room: room, scale: zoom, overlays: layers,
                        host: host, connected: connected, refresh: refresh)
    }
    let initial = request(2)
    precondition(initial.scale == 1)
    for zoom: Float in [1, 2, 3, 4] {
      let plain = request(zoom)
      let grid = request(zoom, ["grid"])
      // SwiftUI restarts both HTTP calls only when its task identity changes.
      precondition(plain == initial && grid != plain)
      precondition(grid.scale == zoom)
      let width = CGFloat(512 * zoom)
      precondition(plain.displayWidth(imageWidth: 512, zoom: zoom) == width)
      precondition(grid.displayWidth(imageWidth: width, zoom: zoom) == width)
    }
    precondition(request(2, ["grid"]) != request(4, ["grid"]))
    precondition(request(2, ["grid", "water"]) == request(2, ["water", "grid"]))
    precondition(request(2, room: 117) != initial)
    precondition(request(2, host: "other") != initial)
    precondition(request(2, connected: false) != initial)
    precondition(request(2, refresh: 1) != initial)
  }

  @MainActor static func main() async throws {
    testRoomZoomRequests()
    let config = URLSessionConfiguration.ephemeral
    config.protocolClasses = [MockDesktopProtocol.self]
    let api = DesktopAPIClient(
      session: URLSession(configuration: config),
      authToken: "",
      loadKeychainToken: false
    )

    api.connectManual(host: "slow.test", port: 8080)
    precondition(api.isConnecting && !api.isConnected)
    try await Task.sleep(nanoseconds: 20_000_000)
    api.disconnect()
    try await Task.sleep(nanoseconds: 250_000_000)
    precondition(!api.isConnected && !api.isConnecting && api.connectedHost == nil)
    precondition(api.lastError.isEmpty)

    api.connectManual(host: "slow.test", port: 8080)
    try await Task.sleep(nanoseconds: 20_000_000)
    api.connectManual(host: "fast.test", port: 8080)
    try await Task.sleep(nanoseconds: 250_000_000)
    precondition(api.isConnected && !api.isConnecting)
    precondition(api.connectedHost?.host == "fast.test")
    precondition(api.lastError.isEmpty)
    precondition(api.health?.boardProxy == true)
    precondition(api.health?.authRequired == true)
    precondition(api.health?.capabilities == ["proposals", "annotations", "render", "board"])
    api.disconnect()
    precondition(!api.isConnected && api.connectedHost == nil)

    api.connectManual(host: "failed.test", port: 8080)
    try await Task.sleep(nanoseconds: 250_000_000)
    precondition(!api.isConnected && !api.isConnecting && !api.lastError.isEmpty)

    // Resilient HealthResponse decode (minimal legacy payload without optional fields).
    let minimalHealth = try JSONDecoder().decode(
      HealthResponse.self,
      from: Data("{\"status\":\"ok\"}".utf8)
    )
    precondition(minimalHealth.status == "ok")
    precondition(minimalHealth.version.isEmpty && minimalHealth.capabilities.isEmpty)
    precondition(!minimalHealth.authRequired && !minimalHealth.boardProxy)

    // Bearer token injection: omitted on /api/v1/health, attached on all other routes.
    api.setAuthToken("secret-test-token", persistToKeychain: false)
    MockDesktopProtocol.capturedRequests.removeAll()
    api.connectManual(host: "fast.test", port: 8080)
    try await Task.sleep(nanoseconds: 250_000_000)
    precondition(api.isConnected)
    let healthReq = try api.makeRequest(path: "/api/v1/health")
    precondition(healthReq.value(forHTTPHeaderField: "Authorization") == nil)
    let proposalsReq = try api.makeRequest(path: "/api/v1/proposals")
    precondition(proposalsReq.value(forHTTPHeaderField: "Authorization") == "Bearer secret-test-token")
    let boardReq = try api.makeRequest(path: "/api/v1/board/api/atlas")
    precondition(boardReq.value(forHTTPHeaderField: "Authorization") == "Bearer secret-test-token")

    _ = try await api.fetchProposals()
    let capturedHealth = MockDesktopProtocol.capturedRequests.first { $0.url?.path == "/api/v1/health" }
    let capturedProposals = MockDesktopProtocol.capturedRequests.first { $0.url?.path == "/api/v1/proposals" }
    precondition(capturedHealth?.value(forHTTPHeaderField: "Authorization") == nil)
    precondition(capturedProposals?.value(forHTTPHeaderField: "Authorization") == "Bearer secret-test-token")
    api.disconnect()

    // Bonjour TXT record decoding fix.
    let txt = DesktopDiscoveryService.decodeTXTEntries([
      "version": "0.8.0",
      "rom": "Oracle of Secrets",
      "capabilities": "proposals,annotations,render,board,commands"
    ])
    precondition(txt.version == "0.8.0")
    precondition(txt.romTitle == "Oracle of Secrets")
    precondition(txt.capabilities == "proposals,annotations,render,board,commands")

    // Tailscale & manual host persistence round-trip.
    let tmpDir = FileManager.default.temporaryDirectory.appendingPathComponent(
      "yaze-settings-test-\(UUID().uuidString)",
      isDirectory: true
    )
    defer { try? FileManager.default.removeItem(at: tmpDir) }
    let settingsFile = tmpDir.appendingPathComponent("settings.json")
    let store = YazeSettingsStore(fileURL: settingsFile, observeNotifications: false)
    let saved = store.saveManualRemoteHost(label: "M5", host: "oracle-m5.tail123.ts.net", port: 8080)
    store.setRemoteAutoConnect(false)
    let reloaded = YazeSettingsStore(fileURL: settingsFile, observeNotifications: false)
    precondition(reloaded.settings.remote.autoConnect == false)
    precondition(reloaded.settings.remote.activeDesktopHostId == saved.id)
    precondition(reloaded.settings.remote.manualHosts.count == 1)
    precondition(reloaded.settings.remote.manualHosts.first?.isTailscale == true)

    // Bonjour scope-ID sanitization (IPv4/IPv6).
    precondition(DesktopDiscoveryService.sanitizeResolvedHost("192.168.1.50%en0") == "192.168.1.50")
    precondition(DesktopDiscoveryService.sanitizeResolvedHost("fe80::1%en0") == "[fe80::1]")
    precondition(DesktopDiscoveryService.sanitizeResolvedHost("[::1%lo0]") == "[::1]")
    precondition(DesktopDiscoveryService.sanitizeResolvedHost("oracle-m5.tail23ff5d.ts.net") == "oracle-m5.tail23ff5d.ts.net")

    print("PASS: connection lifecycle, resilient health, Bearer auth header, Bonjour TXT, Tailscale settings persistence")
  }
}
