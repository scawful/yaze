import Foundation
import Combine
#if os(iOS)
import UIKit
#endif

/// Lightweight iOS haptic feedback helpers used across companion canvas,
/// before/after comparison, room viewer, and proposal triage interactions.
enum CompanionHaptics {
  enum NotificationKind {
    case success
    case warning
    case error
  }

  static func selectionTick() {
    #if os(iOS)
    DispatchQueue.main.async {
      let generator = UISelectionFeedbackGenerator()
      generator.prepare()
      generator.selectionChanged()
    }
    #endif
  }

  static func lightImpact() {
    #if os(iOS)
    DispatchQueue.main.async {
      let generator = UIImpactFeedbackGenerator(style: .light)
      generator.prepare()
      generator.impactOccurred()
    }
    #endif
  }

  static func notify(_ kind: NotificationKind) {
    #if os(iOS)
    DispatchQueue.main.async {
      let generator = UINotificationFeedbackGenerator()
      generator.prepare()
      switch kind {
      case .success:
        generator.notificationOccurred(.success)
      case .warning:
        generator.notificationOccurred(.warning)
      case .error:
        generator.notificationOccurred(.error)
      }
    }
    #endif
  }
}

/// Trust calibration state matching desktop ReviewBoard verification cues.
enum ProposalTrustState: Equatable {
  case verified
  case needsAttention
  case unverified

  var label: String {
    switch self {
    case .verified: return "Verified"
    case .needsAttention: return "Needs Review"
    case .unverified: return "Unverified"
    }
  }

  var systemImage: String {
    switch self {
    case .verified: return "checkmark.seal.fill"
    case .needsAttention: return "exclamationmark.triangle.fill"
    case .unverified: return "questionmark.circle.fill"
    }
  }
}

struct ProposalTrustCue: Equatable {
  let state: ProposalTrustState
  let reason: String
  let provenanceSummary: String

  static func evaluate(
    summary: ProposalSummary,
    previews: [ProposalPreviewRef] = [],
    pendingOfflineCount: Int = 0
  ) -> ProposalTrustCue {
    var provenanceParts: [String] = []
    if !summary.author.isEmpty {
      provenanceParts.append(summary.author)
    }
    if !summary.branch.isEmpty {
      provenanceParts.append(summary.branch)
    }
    if !summary.revisionSha256.isEmpty {
      provenanceParts.append("SHA \(summary.revisionSha256.prefix(8))")
    }
    let provenance = provenanceParts.joined(separator: " · ")

    let hasRevisionHash = !summary.revisionSha256.isEmpty
    let hasPreviewEvidence = summary.previewCount > 0 || !previews.isEmpty
    let hasVerifiedPreviewHashes = !previews.isEmpty && previews.allSatisfy { !$0.sha256.isEmpty }

    if pendingOfflineCount > 0 {
      return ProposalTrustCue(
        state: .needsAttention,
        reason: "\(pendingOfflineCount) offline triage action(s) awaiting desktop confirmation",
        provenanceSummary: provenance
      )
    }
    if summary.verdict == .needsChanges {
      return ProposalTrustCue(
        state: .needsAttention,
        reason: "Changes requested in prior review",
        provenanceSummary: provenance
      )
    }
    if hasRevisionHash && (summary.verdict == .approved || summary.state == .applied || summary.state == .landed || hasVerifiedPreviewHashes || hasPreviewEvidence) {
      let reason = summary.verdict == .approved
        ? "Revision hash & review approval recorded"
        : (hasVerifiedPreviewHashes ? "Revision & preview checksums verified" : "Revision checksum & preview evidence attached")
      return ProposalTrustCue(
        state: .verified,
        reason: reason,
        provenanceSummary: provenance
      )
    }
    return ProposalTrustCue(
      state: .unverified,
      reason: hasRevisionHash ? "No preview or check evidence attached yet" : "Missing revision checksum",
      provenanceSummary: provenance
    )
  }
}

/// Persistent offline-first triage mutation queued for idempotent replay on reconnect.
struct QueuedProposalAction: Identifiable, Codable, Equatable {
  enum Payload: Codable, Equatable {
    case stateUpdate(ProposalQueueState)
    case feedback(ProposalFeedbackRequest)
  }

  let id: String
  let kind: String
  let proposalId: String
  let expectedRevisionSha256: String
  let payload: Payload
  let createdAt: Date

  var compositeID: String { "\(kind):\(proposalId)" }

  var summaryLabel: String {
    switch payload {
    case .stateUpdate(let state):
      return "Move to \(state.displayName)"
    case .feedback(let req):
      return req.decision.displayName
    }
  }
}

/// Response types for the desktop API (Wire Contract v1).
struct HealthResponse: Codable, Equatable {
  let status: String
  let version: String
  let service: String
  let romSha1: String?
  let authRequired: Bool
  let boardProxy: Bool
  let capabilities: [String]
  let discovery: String?

  enum CodingKeys: String, CodingKey {
    case status, version, service, capabilities, discovery
    case romSha1 = "rom_sha1"
    case authRequired = "auth_required"
    case boardProxy = "board_proxy"
  }

  init(
    status: String,
    version: String = "",
    service: String = "",
    romSha1: String? = nil,
    authRequired: Bool = false,
    boardProxy: Bool = false,
    capabilities: [String] = [],
    discovery: String? = nil
  ) {
    self.status = status
    self.version = version
    self.service = service
    self.romSha1 = romSha1
    self.authRequired = authRequired
    self.boardProxy = boardProxy
    self.capabilities = capabilities
    self.discovery = discovery
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    status = try container.decode(String.self, forKey: .status)
    version = try container.decodeIfPresent(String.self, forKey: .version) ?? ""
    service = try container.decodeIfPresent(String.self, forKey: .service) ?? ""
    romSha1 = try container.decodeIfPresent(String.self, forKey: .romSha1)
    authRequired = try container.decodeIfPresent(Bool.self, forKey: .authRequired) ?? false
    boardProxy = try container.decodeIfPresent(Bool.self, forKey: .boardProxy) ?? false
    capabilities = try container.decodeIfPresent([String].self, forKey: .capabilities) ?? []
    discovery = try container.decodeIfPresent(String.self, forKey: .discovery)
  }
}

struct CommandInfo: Identifiable, Codable {
  var id: String { name }
  let name: String
  let category: String
  let description: String
  let usage: String
  let requiresRom: Bool

  enum CodingKeys: String, CodingKey {
    case name, category, description, usage
    case requiresRom = "requires_rom"
  }
}

struct CommandListResponse: Codable {
  let commands: [CommandInfo]
  let count: Int
}

struct CommandExecuteResponse: Codable {
  let status: String
  let command: String
  let result: AnyCodable?
}

/// Identity of a Room Viewer's desktop render. Plain rooms are nearest-neighbor
/// pixels, so their zoom is local. Overlay strokes depend on the output scale.
struct RemoteRoomRequest: Hashable {
  let room: Int
  let scale: Float
  let overlays: [String]
  let host: String?
  let connected: Bool
  let refresh: Int

  init(room: Int, scale: Float, overlays: [String], host: String?, connected: Bool, refresh: Int) {
    self.room = room
    self.scale = overlays.isEmpty ? 1 : scale
    self.overlays = overlays.sorted()
    self.host = host
    self.connected = connected
    self.refresh = refresh
  }

  func displayWidth(imageWidth: CGFloat, zoom: Float) -> CGFloat {
    imageWidth * CGFloat(zoom / scale)
  }
}

struct RoomMetadataResponse: Codable {
  let roomId: Int
  let blockset: Int
  let spriteset: Int
  let palette: Int
  let layoutId: Int
  let effect: Int
  let collision: Int
  let tag1: Int
  let tag2: Int
  let messageId: Int
  let hasCustomCollision: Bool
  let objectCount: Int
  let spriteCount: Int

  enum CodingKeys: String, CodingKey {
    case roomId = "room_id"
    case blockset, spriteset, palette
    case layoutId = "layout_id"
    case effect, collision, tag1, tag2
    case messageId = "message_id"
    case hasCustomCollision = "has_custom_collision"
    case objectCount = "object_count"
    case spriteCount = "sprite_count"
  }
}

/// Legacy room-only annotation shape kept for AnnotationStore backwards compatibility.
struct RemoteAnnotation: Identifiable, Codable {
  var id: String
  var roomID: Int
  var text: String
  var priority: Int
  var category: String
  var createdAt: String?
  var modifiedAt: String?
  var createdBy: String?

  enum CodingKeys: String, CodingKey {
    case id
    case roomID = "room_id"
    case text, priority, category
    case createdAt = "created_at"
    case modifiedAt = "modified_at"
    case createdBy = "created_by"
  }
}

/// Type-erased Codable wrapper for arbitrary JSON values in command results.
struct AnyCodable: Codable {
  let value: Any

  init(_ value: Any) {
    self.value = value
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.singleValueContainer()
    if let str = try? container.decode(String.self) {
      value = str
    } else if let int = try? container.decode(Int.self) {
      value = int
    } else if let double = try? container.decode(Double.self) {
      value = double
    } else if let bool = try? container.decode(Bool.self) {
      value = bool
    } else if let dict = try? container.decode([String: AnyCodable].self) {
      value = dict.mapValues { $0.value }
    } else if let arr = try? container.decode([AnyCodable].self) {
      value = arr.map { $0.value }
    } else {
      value = NSNull()
    }
  }

  func encode(to encoder: Encoder) throws {
    var container = encoder.singleValueContainer()
    if let str = value as? String {
      try container.encode(str)
    } else if let int = value as? Int {
      try container.encode(int)
    } else if let double = value as? Double {
      try container.encode(double)
    } else if let bool = value as? Bool {
      try container.encode(bool)
    } else {
      try container.encodeNil()
    }
  }
}

/// REST client for communicating with the desktop yaze / headless z3ed HTTP gateway.
final class DesktopAPIClient: ObservableObject {
  @Published var isConnected = false
  @Published private(set) var isConnecting = false
  @Published var lastError: String = ""
  @Published var connectedHost: DiscoveredHost?
  @Published private(set) var health: HealthResponse?
  @Published var authToken: String = ""
  @Published private(set) var cachedProposals: [ProposalSummary] = []
  @Published private(set) var queuedProposalActions: [QueuedProposalAction] = []
  @Published private(set) var lastProposalsSyncDate: Date?
  @Published private(set) var isReplayingOfflineQueue: Bool = false
  @Published private(set) var lastQueueReplayError: String = ""

  private var baseURL: URL?
  private let session: URLSession
  private let decoder: JSONDecoder
  private let encoder: JSONEncoder
  private let userDefaults: UserDefaults
  private var connectionGeneration = UUID()
  private var connectionTask: Task<Void, Never>?

  init(
    session: URLSession? = nil,
    authToken: String = "",
    loadKeychainToken: Bool = true,
    userDefaults: UserDefaults = .standard
  ) {
    let config = URLSessionConfiguration.default
    config.timeoutIntervalForRequest = 10
    config.timeoutIntervalForResource = 30
    self.session = session ?? URLSession(configuration: config)
    self.decoder = JSONDecoder()
    self.encoder = JSONEncoder()
    self.userDefaults = userDefaults
    if !authToken.isEmpty {
      self.authToken = authToken
    } else if loadKeychainToken,
              let stored = try? KeychainStore.load(key: YazeSettingsStore.remoteTokenKeychainKey) {
      self.authToken = stored
    }
    loadOfflineProposalState()
  }

  // MARK: - Auth Token Persistence

  func setAuthToken(_ token: String, persistToKeychain: Bool = true) {
    let trimmed = token.trimmingCharacters(in: .whitespacesAndNewlines)
    authToken = trimmed
    guard persistToKeychain else { return }
    if trimmed.isEmpty {
      try? KeychainStore.delete(key: YazeSettingsStore.remoteTokenKeychainKey)
    } else {
      try? KeychainStore.save(value: trimmed, forKey: YazeSettingsStore.remoteTokenKeychainKey)
    }
  }

  func reloadAuthTokenFromKeychain() {
    if let stored = try? KeychainStore.load(key: YazeSettingsStore.remoteTokenKeychainKey) {
      authToken = stored
    }
  }

  // MARK: - Connection

  func connect(to host: DiscoveredHost) {
    let urlString = host.baseURL
    guard let url = URL(string: urlString) else {
      lastError = "Invalid URL: \(urlString)"
      return
    }
    connectionTask?.cancel()
    connectionGeneration = UUID()
    let generation = connectionGeneration
    baseURL = url
    connectedHost = host
    health = nil
    isConnected = false
    isConnecting = true
    lastError = ""

    connectionTask = Task { @MainActor in
      guard !Task.isCancelled, generation == connectionGeneration else { return }
      do {
        let fetchedHealth: HealthResponse = try await get(path: "/api/v1/health")
        guard !Task.isCancelled, generation == connectionGeneration else { return }
        health = fetchedHealth
        isConnected = true
        isConnecting = false
        lastError = ""
        if !queuedProposalActions.isEmpty {
          _ = await replayOfflineProposalQueue()
        }
      } catch {
        guard !Task.isCancelled, generation == connectionGeneration else { return }
        isConnecting = false
        isConnected = false
        health = nil
        lastError = "Health check failed: \(error.localizedDescription)"
      }
    }
  }

  func connectManual(host: String, port: UInt16, useTLS: Bool = false, label: String? = nil) {
    let trimmed = host.trimmingCharacters(in: .whitespacesAndNewlines)
    let discovered = DiscoveredHost(
      id: "manual-\(trimmed):\(port)",
      name: (label?.isEmpty == false ? label! : "Manual (\(trimmed))"),
      host: trimmed,
      port: port,
      useTLS: useTLS
    )
    connect(to: discovered)
  }

  func disconnect() {
    connectionTask?.cancel()
    connectionTask = nil
    connectionGeneration = UUID()
    isConnecting = false
    isConnected = false
    connectedHost = nil
    health = nil
    baseURL = nil
    lastError = ""
  }

  /// Fast non-mutating health check used by parallel auto-connect probes.
  func probeHealth(for host: DiscoveredHost, timeout: TimeInterval = 2.5) async -> HealthResponse? {
    guard let base = URL(string: host.baseURL),
          let healthURL = URL(string: "/api/v1/health", relativeTo: base)?.absoluteURL else {
      return nil
    }
    let config = (session.configuration.copy() as? URLSessionConfiguration) ?? .ephemeral
    config.timeoutIntervalForRequest = timeout
    config.timeoutIntervalForResource = timeout
    config.waitsForConnectivity = false
    let probeSession = URLSession(configuration: config)
    defer { probeSession.finishTasksAndInvalidate() }

    var request = URLRequest(url: healthURL)
    request.httpMethod = "GET"
    request.timeoutInterval = timeout
    do {
      let (data, response) = try await probeSession.data(for: request)
      guard let http = response as? HTTPURLResponse,
            (200...299).contains(http.statusCode) else {
        return nil
      }
      return try decoder.decode(HealthResponse.self, from: data)
    } catch {
      return nil
    }
  }

  @MainActor
  func adoptConnectedHost(_ host: DiscoveredHost, health fetchedHealth: HealthResponse) {
    guard let url = URL(string: host.baseURL) else {
      lastError = "Invalid URL: \(host.baseURL)"
      return
    }
    connectionTask?.cancel()
    connectionTask = nil
    connectionGeneration = UUID()
    baseURL = url
    connectedHost = host
    health = fetchedHealth
    isConnected = true
    isConnecting = false
    lastError = ""
  }

  // MARK: - Render Endpoints

  func fetchRoomImage(roomId: Int, overlays: [String] = [], scale: Float = 1.0) async throws -> Data {
    var params = "room=\(roomId)"
    if !overlays.isEmpty {
      params += "&overlays=\(overlays.joined(separator: ","))"
    }
    if scale != 1.0 {
      params += "&scale=\(scale)"
    }
    return try await getRaw(path: "/api/v1/render/dungeon?\(params)")
  }

  func fetchOverworldImage(screenId: Int, overlays: [String] = [], scale: Float = 1.0) async throws -> Data {
    var params = String(format: "screen=0x%02X", screenId)
    if !overlays.isEmpty {
      params += "&overlays=\(overlays.joined(separator: ","))"
    }
    if scale != 1.0 {
      params += "&scale=\(scale)"
    }
    return try await getRaw(path: "/api/v1/render/overworld?\(params)")
  }

  func fetchSheetImage(sheetId: Int, palette: Int? = nil) async throws -> Data {
    var params = String(format: "id=0x%02X", sheetId)
    if let palette {
      params += "&palette=\(palette)"
    }
    return try await getRaw(path: "/api/v1/render/sheet?\(params)")
  }

  func fetchTargetPreviewImage(for target: CanvasTarget, overlays: [String] = []) async throws -> Data {
    switch target.kind {
    case .room:
      return try await fetchRoomImage(roomId: target.id, overlays: overlays, scale: 2.0)
    case .map:
      return try await fetchOverworldImage(screenId: target.id, overlays: overlays, scale: 1.0)
    case .sheet:
      return try await fetchSheetImage(sheetId: target.id)
    }
  }

  func fetchRoomMetadata(roomId: Int) async throws -> RoomMetadataResponse {
    try await get(path: "/api/v1/render/dungeon/metadata?room=\(roomId)")
  }

  // MARK: - Command Runner

  func fetchCommandList() async throws -> [CommandInfo] {
    let response: CommandListResponse = try await get(path: "/api/v1/command/list")
    return response.commands
  }

  func executeCommand(name: String, args: [String]) async throws -> CommandExecuteResponse {
    let body: [String: Any] = [
      "command": name,
      "args": args
    ]
    return try await post(path: "/api/v1/command/execute", jsonBody: body)
  }

  // MARK: - Proposals (Wire Contract v1)

  func fetchProposals() async throws -> ProposalListResponse {
    try await get(path: "/api/v1/proposals")
  }

  func fetchProposalDetail(kind: String, id: String) async throws -> ProposalDetail {
    try await get(path: "/api/v1/proposals/\(urlSegment(kind))/\(urlSegment(id))")
  }

  func fetchProposalPreviewImage(kind: String, id: String, index: Int) async throws -> Data {
    try await getRaw(path: "/api/v1/proposals/\(urlSegment(kind))/\(urlSegment(id))/previews/\(index)")
  }

  @discardableResult
  func updateProposalState(
    kind: String,
    id: String,
    state: ProposalQueueState,
    expectedRevisionSha256: String
  ) async throws -> ProposalSummary {
    let body = ProposalStateUpdateRequest(
      state: state,
      expectedRevisionSha256: expectedRevisionSha256
    )
    return try await sendEncodable(
      method: "PATCH",
      path: "/api/v1/proposals/\(urlSegment(kind))/\(urlSegment(id))/state",
      encodable: body
    )
  }

  @discardableResult
  func submitProposalFeedback(
    kind: String,
    id: String,
    request: ProposalFeedbackRequest
  ) async throws -> ProposalFeedbackEntry {
    try await sendEncodable(
      method: "POST",
      path: "/api/v1/proposals/\(urlSegment(kind))/\(urlSegment(id))/feedback",
      encodable: request
    )
  }

  // MARK: - Offline-First Proposal Triage Queue & Cache

  var pendingOfflineActionCount: Int {
    queuedProposalActions.count
  }

  func pendingOfflineActions(for compositeID: String) -> [QueuedProposalAction] {
    queuedProposalActions.filter { $0.compositeID == compositeID }
  }

  func hasPendingOfflineActions(for compositeID: String) -> Bool {
    queuedProposalActions.contains { $0.compositeID == compositeID }
  }

  @MainActor
  func cacheProposals(_ proposals: [ProposalSummary], syncedAt: Date = Date()) {
    cachedProposals = applyOptimisticOverlay(to: proposals)
    lastProposalsSyncDate = syncedAt
    persistOfflineProposalState()
  }

  func applyOptimisticOverlay(to proposals: [ProposalSummary]) -> [ProposalSummary] {
    guard !queuedProposalActions.isEmpty else { return proposals }
    var overlaid = proposals
    for action in queuedProposalActions {
      guard let idx = overlaid.firstIndex(where: { $0.compositeID == action.compositeID }) else {
        continue
      }
      switch action.payload {
      case .stateUpdate(let nextState):
        overlaid[idx].state = nextState
      case .feedback(let req):
        if req.decision == .approve {
          overlaid[idx].verdict = .approved
        } else if req.decision == .needsChanges {
          overlaid[idx].verdict = .needsChanges
        }
        overlaid[idx].commentCount += 1
      }
    }
    return overlaid
  }

  @MainActor
  func enqueueOrUpdateProposalState(
    proposal: ProposalSummary,
    state nextState: ProposalQueueState
  ) async throws -> (summary: ProposalSummary, queuedOffline: Bool) {
    if isConnected {
      do {
        let updated = try await updateProposalState(
          kind: proposal.kind,
          id: proposal.id,
          state: nextState,
          expectedRevisionSha256: proposal.revisionSha256
        )
        upsertCachedProposal(updated)
        return (updated, false)
      } catch where Self.isOfflineRetryableError(error) {
        // Fall through to offline queue on transient transport errors.
      }
    }

    let action = QueuedProposalAction(
      id: UUID().uuidString,
      kind: proposal.kind,
      proposalId: proposal.id,
      expectedRevisionSha256: proposal.revisionSha256,
      payload: .stateUpdate(nextState),
      createdAt: Date()
    )
    // Supersede any earlier queued state update for the same proposal so
    // eventual replay is idempotent and applies only the latest triage state.
    queuedProposalActions.removeAll { existing in
      if existing.compositeID != action.compositeID { return false }
      if case .stateUpdate = existing.payload { return true }
      return false
    }
    queuedProposalActions.append(action)

    var optimistic = proposal
    optimistic.state = nextState
    upsertCachedProposal(optimistic)
    persistOfflineProposalState()
    return (optimistic, true)
  }

  @MainActor
  func enqueueOrSubmitProposalFeedback(
    proposal: ProposalSummary,
    request: ProposalFeedbackRequest
  ) async throws -> (entry: ProposalFeedbackEntry, queuedOffline: Bool) {
    if isConnected {
      do {
        let entry = try await submitProposalFeedback(
          kind: proposal.kind,
          id: proposal.id,
          request: request
        )
        return (entry, false)
      } catch where Self.isOfflineRetryableError(error) {
        // Fall through to offline queue on transient transport errors.
      }
    }

    let actionId = UUID().uuidString
    let action = QueuedProposalAction(
      id: actionId,
      kind: proposal.kind,
      proposalId: proposal.id,
      expectedRevisionSha256: request.revisionSha256,
      payload: .feedback(request),
      createdAt: Date()
    )
    queuedProposalActions.append(action)

    var optimisticSummary = proposal
    if request.decision == .approve {
      optimisticSummary.verdict = .approved
    } else if request.decision == .needsChanges {
      optimisticSummary.verdict = .needsChanges
    }
    optimisticSummary.commentCount += 1
    upsertCachedProposal(optimisticSummary)
    persistOfflineProposalState()

    let formatter = ISO8601DateFormatter()
    let optimisticEntry = ProposalFeedbackEntry(
      id: "offline-\(actionId)",
      at: formatter.string(from: action.createdAt),
      author: request.author,
      decision: request.decision,
      comment: request.comment,
      revisionSha256: request.revisionSha256,
      shapes: request.shapes.isEmpty ? nil : request.shapes
    )
    return (optimisticEntry, true)
  }

  @MainActor
  @discardableResult
  func replayOfflineProposalQueue() async -> (replayed: Int, failed: Int) {
    guard isConnected, !isReplayingOfflineQueue, !queuedProposalActions.isEmpty else {
      return (0, 0)
    }
    isReplayingOfflineQueue = true
    lastQueueReplayError = ""
    defer { isReplayingOfflineQueue = false }

    var replayed = 0
    var failed = 0
    let snapshot = queuedProposalActions

    for action in snapshot {
      guard isConnected else { break }
      do {
        switch action.payload {
        case .stateUpdate(let nextState):
          let updated = try await updateProposalState(
            kind: action.kind,
            id: action.proposalId,
            state: nextState,
            expectedRevisionSha256: action.expectedRevisionSha256
          )
          upsertCachedProposal(updated)
        case .feedback(let req):
          _ = try await submitProposalFeedback(
            kind: action.kind,
            id: action.proposalId,
            request: req
          )
        }
        queuedProposalActions.removeAll { $0.id == action.id }
        replayed += 1
        persistOfflineProposalState()
      } catch where Self.isOfflineRetryableError(error) {
        failed += 1
        lastQueueReplayError = error.localizedDescription
        break
      } catch {
        // Drop non-retryable conflicts/4xx after surfacing so one stale revision
        // does not permanently wedge subsequent queued triage actions.
        failed += 1
        lastQueueReplayError = "\(action.summaryLabel) (\(action.proposalId)): \(error.localizedDescription)"
        queuedProposalActions.removeAll { $0.id == action.id }
        persistOfflineProposalState()
      }
    }

    if replayed > 0 && failed == 0 {
      lastProposalsSyncDate = Date()
      persistOfflineProposalState()
    }
    return (replayed, failed)
  }

  private static func isOfflineRetryableError(_ error: Error) -> Bool {
    if case APIError.notConnected = error {
      return true
    }
    return error is URLError
  }

  @MainActor
  private func upsertCachedProposal(_ summary: ProposalSummary) {
    if let idx = cachedProposals.firstIndex(where: { $0.compositeID == summary.compositeID }) {
      cachedProposals[idx] = summary
    } else {
      cachedProposals.insert(summary, at: 0)
    }
  }

  private func loadOfflineProposalState() {
    if let queueData = userDefaults.data(forKey: YazeSettingsStore.offlineProposalQueueDefaultsKey),
       let decodedQueue = try? decoder.decode([QueuedProposalAction].self, from: queueData) {
      queuedProposalActions = decodedQueue
    }
    if let cachedData = userDefaults.data(forKey: YazeSettingsStore.cachedProposalsDefaultsKey),
       let decodedProposals = try? decoder.decode([ProposalSummary].self, from: cachedData) {
      cachedProposals = applyOptimisticOverlay(to: decodedProposals)
    }
    let syncTimestamp = userDefaults.double(forKey: YazeSettingsStore.lastProposalSyncDefaultsKey)
    if syncTimestamp > 0 {
      lastProposalsSyncDate = Date(timeIntervalSince1970: syncTimestamp)
    }
  }

  private func persistOfflineProposalState() {
    if let queueData = try? encoder.encode(queuedProposalActions) {
      userDefaults.set(queueData, forKey: YazeSettingsStore.offlineProposalQueueDefaultsKey)
    }
    if let cachedData = try? encoder.encode(cachedProposals) {
      userDefaults.set(cachedData, forKey: YazeSettingsStore.cachedProposalsDefaultsKey)
    }
    if let syncDate = lastProposalsSyncDate {
      userDefaults.set(syncDate.timeIntervalSince1970, forKey: YazeSettingsStore.lastProposalSyncDefaultsKey)
    }
  }

  // MARK: - Canvas Annotations v1

  func fetchCanvasAnnotations(
    target: String? = nil,
    status: CanvasAnnotationStatus? = nil,
    link: String? = nil
  ) async throws -> [CanvasAnnotation] {
    var components = URLComponents()
    components.path = "/api/v1/annotations"
    var items: [URLQueryItem] = []
    if let target, !target.isEmpty {
      items.append(URLQueryItem(name: "target", value: target))
    }
    if let status {
      items.append(URLQueryItem(name: "status", value: status.rawValue))
    }
    if let link, !link.isEmpty {
      items.append(URLQueryItem(name: "link", value: link))
    }
    if !items.isEmpty {
      components.queryItems = items
    }
    let path = components.string ?? "/api/v1/annotations"
    let response: CanvasAnnotationListResponse = try await get(path: path)
    return response.annotations
  }

  func createCanvasAnnotation(_ request: CanvasAnnotationCreateRequest) async throws -> CanvasAnnotation {
    try await sendEncodable(method: "POST", path: "/api/v1/annotations", encodable: request)
  }

  func updateCanvasAnnotation(id: String, _ request: CanvasAnnotationUpdateRequest) async throws -> CanvasAnnotation {
    try await sendEncodable(method: "PUT", path: "/api/v1/annotations/\(urlSegment(id))", encodable: request)
  }

  func deleteCanvasAnnotation(id: String) async throws {
    try await deleteRequest(path: "/api/v1/annotations/\(urlSegment(id))")
  }

  func replyToCanvasAnnotation(id: String, _ request: CanvasAnnotationReplyRequest) async throws -> CanvasAnnotation {
    try await sendEncodable(method: "POST", path: "/api/v1/annotations/\(urlSegment(id))/replies", encodable: request)
  }

  // MARK: - Legacy AnnotationStore Bridge

  func fetchAnnotations(roomId: Int? = nil) async throws -> [RemoteAnnotation] {
    let target = roomId.map { String(format: "room:0x%02X", $0) }
    let v1 = try await fetchCanvasAnnotations(target: target)
    return v1.compactMap { item in
      guard let parsed = item.parsedTarget, parsed.kind == .room else { return nil }
      let priorityInt: Int
      switch item.priority {
      case .note: priorityInt = 0
      case .bug: priorityInt = 1
      case .blocker: priorityInt = 2
      }
      return RemoteAnnotation(
        id: item.id,
        roomID: parsed.id,
        text: item.note,
        priority: priorityInt,
        category: item.category ?? "",
        createdAt: item.createdAt,
        modifiedAt: item.replies.last?.createdAt ?? item.createdAt,
        createdBy: item.replies.first?.author
      )
    }
  }

  func pushAnnotation(_ annotation: RemoteAnnotation) async throws {
    let priority: CanvasAnnotationPriority
    switch annotation.priority {
    case 2: priority = .blocker
    case 1: priority = .bug
    default: priority = .note
    }
    let req = CanvasAnnotationCreateRequest(
      target: String(format: "room:0x%02X", annotation.roomID),
      priority: priority,
      note: annotation.text,
      shapes: [],
      link: nil,
      category: annotation.category.isEmpty ? nil : annotation.category
    )
    _ = try await createCanvasAnnotation(req)
  }

  func updateAnnotation(_ annotation: RemoteAnnotation) async throws {
    let priority: CanvasAnnotationPriority
    switch annotation.priority {
    case 2: priority = .blocker
    case 1: priority = .bug
    default: priority = .note
    }
    let req = CanvasAnnotationUpdateRequest(
      target: String(format: "room:0x%02X", annotation.roomID),
      priority: priority,
      note: annotation.text,
      category: annotation.category
    )
    _ = try await updateCanvasAnnotation(id: annotation.id, req)
  }

  func deleteAnnotation(id: String) async throws {
    try await deleteCanvasAnnotation(id: id)
  }

  // MARK: - Board Proxy Endpoints (/api/v1/board/api/*)

  static func boardProxyPath(for relativePath: String) -> String {
    var trimmed = relativePath.trimmingCharacters(in: .whitespacesAndNewlines)
    if trimmed.hasPrefix("/api/v1/board/") {
      return trimmed
    }
    if trimmed == "/api/v1/board" {
      return "/api/v1/board/"
    }
    while trimmed.hasPrefix("/") {
      trimmed.removeFirst()
    }
    return "/api/v1/board/\(trimmed)"
  }

  func fetchRaw(path: String) async throws -> Data {
    try await getRaw(path: path)
  }

  func fetchBoardMedia(relativePath: String) async throws -> Data {
    try await getRaw(path: Self.boardProxyPath(for: relativePath))
  }

  func fetchBoardProposals() async throws -> BoardProposalListResponse {
    try await get(path: "/api/v1/board/api/proposals")
  }

  @discardableResult
  func submitBoardProposalVerdict(
    id: String,
    request: BoardProposalVerdictRequest
  ) async throws -> BoardProposalVerdictResponse {
    try await sendEncodable(
      method: "POST",
      path: "/api/v1/board/api/proposals/\(urlSegment(id))/verdict",
      encodable: request
    )
  }

  @discardableResult
  func launchBoardProposalPlaytest(id: String, target: String = "mac") async throws -> BoardProposalPlaytestResponse {
    try await post(
      path: "/api/v1/board/api/proposals/\(urlSegment(id))/playtest",
      jsonBody: ["target": target]
    )
  }

  func fetchReviewBoards() async throws -> ReviewBoardListResponse {
    try await get(path: "/api/v1/board/api/reviews")
  }

  func fetchReviewBoard(id: String) async throws -> ReviewBoardRecord {
    try await get(path: "/api/v1/board/api/reviews/\(urlSegment(id))")
  }

  func fetchReviewItems() async throws -> ReviewItemListResponse {
    try await get(path: "/api/v1/board/api/review-items")
  }

  func fetchReviewItem(id: String) async throws -> ReviewItem {
    try await get(path: "/api/v1/board/api/review-items/\(urlSegment(id))")
  }

  @discardableResult
  func decideReviewItem(
    id: String,
    request: ReviewItemDecideRequest
  ) async throws -> ReviewItemDecideResponse {
    try await sendEncodable(
      method: "POST",
      path: "/api/v1/board/api/review-items/\(urlSegment(id))/decide",
      encodable: request
    )
  }

  @discardableResult
  func launchReviewItemPlaytest(id: String, target: String = "mac") async throws -> ReviewItemPlaytestResponse {
    try await post(
      path: "/api/v1/board/api/review-items/\(urlSegment(id))/playtest",
      jsonBody: ["target": target]
    )
  }

  @discardableResult
  func openReviewItemInYaze(id: String) async throws -> ReviewItemOpenYazeResponse {
    try await post(
      path: "/api/v1/board/api/review-items/\(urlSegment(id))/open-yaze",
      jsonBody: [:]
    )
  }

  func fetchAtlasIndex() async throws -> AtlasIndexResponse {
    try await get(path: "/api/v1/board/atlas/index.json")
  }

  static func showcasePath(
    query: String? = nil,
    agent: String? = nil,
    collection: String? = nil,
    view: String = "sessions",
    page: Int = 0
  ) -> String {
    var components = URLComponents()
    components.path = "/api/v1/board/api/showcase"
    var items: [URLQueryItem] = [
      URLQueryItem(name: "view", value: view),
      URLQueryItem(name: "page", value: String(max(0, page))),
    ]
    if let query, !query.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
      items.append(URLQueryItem(name: "q", value: query.trimmingCharacters(in: .whitespacesAndNewlines)))
    }
    if let agent, !agent.isEmpty {
      items.append(URLQueryItem(name: "agent", value: agent))
    }
    if let collection, !collection.isEmpty {
      items.append(URLQueryItem(name: "collection", value: collection))
    }
    components.queryItems = items
    return components.string ?? "/api/v1/board/api/showcase"
  }

  func fetchShowcase(
    query: String? = nil,
    agent: String? = nil,
    collection: String? = nil,
    view: String = "sessions",
    page: Int = 0
  ) async throws -> ShowcaseResponse {
    try await get(path: Self.showcasePath(
      query: query,
      agent: agent,
      collection: collection,
      view: view,
      page: page
    ))
  }

  @discardableResult
  func submitReviewBoardFeedback(
    id: String,
    request: ReviewBoardFeedbackRequest
  ) async throws -> ReviewBoardFeedbackResponse {
    try await sendEncodable(
      method: "POST",
      path: "/api/v1/board/api/reviews/\(urlSegment(id))/feedback",
      encodable: request
    )
  }

  func fetchBoardAtlas() async throws -> BoardAtlasResponse {
    try await get(path: "/api/v1/board/api/atlas")
  }

  func fetchBoardUpdates(since: String? = nil) async throws -> [BoardUpdate] {
    var path = "/api/v1/board/api/updates"
    if let since, !since.isEmpty,
       let encoded = since.addingPercentEncoding(withAllowedCharacters: .urlQueryAllowed) {
      path += "?since=\(encoded)"
    }
    return try await get(path: path)
  }

  @discardableResult
  func postBoardUpdate(_ request: BoardUpdatePostRequest) async throws -> BoardUpdate {
    try await sendEncodable(method: "POST", path: "/api/v1/board/api/updates", encodable: request)
  }

  func fetchBoardProgression(entryId: String) async throws -> BoardProgressionDetail {
    try await get(path: "/api/v1/board/api/progression/\(urlSegment(entryId))")
  }

  func fetchBoardAgents() async throws -> BoardAgentsResponse {
    try await get(path: "/api/v1/board/api/agents")
  }

  func fetchBoardPins() async throws -> [BoardPin] {
    try await get(path: "/api/v1/board/api/pins")
  }

  @discardableResult
  func createBoardPin(_ request: BoardPinCreateRequest) async throws -> BoardPin {
    try await sendEncodable(method: "POST", path: "/api/v1/board/api/pins", encodable: request)
  }

  // MARK: - HTTP Request Builder & Execution

  func makeRequest(
    path: String,
    method: String = "GET",
    body: Data? = nil,
    contentType: String? = nil
  ) throws -> URLRequest {
    guard let base = baseURL else { throw APIError.notConnected }
    guard let url = URL(string: path, relativeTo: base)?.absoluteURL else {
      throw APIError.invalidURL(path)
    }
    var request = URLRequest(url: url)
    request.httpMethod = method
    if let contentType {
      request.setValue(contentType, forHTTPHeaderField: "Content-Type")
    }
    request.httpBody = body

    // Never leak Bearer token on /api/v1/health; require it on all other routes when set.
    let trimmedToken = authToken.trimmingCharacters(in: .whitespacesAndNewlines)
    if !trimmedToken.isEmpty && url.path != "/api/v1/health" {
      request.setValue("Bearer \(trimmedToken)", forHTTPHeaderField: "Authorization")
    }
    return request
  }

  private func get<T: Decodable>(path: String) async throws -> T {
    let request = try makeRequest(path: path, method: "GET")
    let (data, response) = try await session.data(for: request)
    try checkHTTPResponse(response, data: data)
    return try decoder.decode(T.self, from: data)
  }

  private func getRaw(path: String) async throws -> Data {
    let request = try makeRequest(path: path, method: "GET")
    let (data, response) = try await session.data(for: request)
    try checkHTTPResponse(response, data: data)
    return data
  }

  private func post<T: Decodable>(path: String, jsonBody: [String: Any]) async throws -> T {
    let body = try JSONSerialization.data(withJSONObject: jsonBody)
    let request = try makeRequest(path: path, method: "POST", body: body, contentType: "application/json")
    let (data, response) = try await session.data(for: request)
    try checkHTTPResponse(response, data: data)
    return try decoder.decode(T.self, from: data)
  }

  private func sendEncodable<T: Decodable, E: Encodable>(
    method: String,
    path: String,
    encodable: E
  ) async throws -> T {
    let body = try encoder.encode(encodable)
    let request = try makeRequest(path: path, method: method, body: body, contentType: "application/json")
    let (data, response) = try await session.data(for: request)
    try checkHTTPResponse(response, data: data)
    return try decoder.decode(T.self, from: data)
  }

  private func deleteRequest(path: String) async throws {
    let request = try makeRequest(path: path, method: "DELETE")
    let (data, response) = try await session.data(for: request)
    try checkHTTPResponse(response, data: data)
  }

  private func checkHTTPResponse(_ response: URLResponse, data: Data) throws {
    guard let http = response as? HTTPURLResponse else {
      throw APIError.invalidResponse
    }
    guard (200...299).contains(http.statusCode) else {
      let detail = Self.extractErrorMessage(from: data)
      switch http.statusCode {
      case 401:
        throw APIError.unauthorized(detail)
      case 409:
        throw APIError.conflict(detail)
      default:
        throw APIError.httpError(http.statusCode, detail)
      }
    }
  }

  private static func extractErrorMessage(from data: Data) -> String? {
    guard !data.isEmpty,
          let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
      return nil
    }
    return (obj["error"] as? String) ?? (obj["message"] as? String)
  }

  private func urlSegment(_ value: String) -> String {
    value.addingPercentEncoding(withAllowedCharacters: .urlPathAllowed) ?? value
  }

  enum APIError: LocalizedError, Equatable {
    case notConnected
    case invalidURL(String)
    case invalidResponse
    case unauthorized(String?)
    case conflict(String?)
    case httpError(Int, String?)

    var errorDescription: String? {
      switch self {
      case .notConnected:
        return "Not connected to desktop"
      case .invalidURL(let path):
        return "Invalid URL: \(path)"
      case .invalidResponse:
        return "Invalid response"
      case .unauthorized(let detail):
        return detail.map { "Unauthorized: \($0)" } ?? "Unauthorized — check Bearer token in Connect"
      case .conflict(let detail):
        return detail.map { "Revision conflict: \($0)" } ?? "Revision changed on desktop — refresh and retry"
      case .httpError(let code, let detail):
        if let detail, !detail.isEmpty {
          return "HTTP \(code): \(detail)"
        }
        return "HTTP error \(code)"
      }
    }
  }
}
