import Foundation
import CoreGraphics

private final class MockWireProtocol: URLProtocol {
  static var lastBody: [String: Data] = [:]

  override class func canInit(with request: URLRequest) -> Bool { true }
  override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }

  override func startLoading() {
    let url = request.url!
    let method = request.httpMethod ?? "GET"
    if let stream = request.httpBodyStream {
      stream.open()
      var data = Data()
      var buffer = [UInt8](repeating: 0, count: 4096)
      while stream.hasBytesAvailable {
        let count = stream.read(&buffer, maxLength: buffer.count)
        if count > 0 { data.append(buffer, count: count) } else { break }
      }
      stream.close()
      MockWireProtocol.lastBody["\(method) \(url.path)"] = data
    } else if let body = request.httpBody {
      MockWireProtocol.lastBody["\(method) \(url.path)"] = body
    }

    let payload: String
    var status = 200
    switch (method, url.path) {
    case ("GET", "/api/v1/health"):
      payload = """
      {"status":"ok","version":"0.8.0","service":"yaze-desktop","rom_sha1":"9e1a707b","auth_required":true,"board_proxy":true,"capabilities":["proposals","annotations","board"],"discovery":"bonjour"}
      """
    case ("GET", "/api/v1/proposals"):
      payload = """
      {
        "proposals_dir": "/tmp/proposals",
        "total_count": 1,
        "waiting_count": 1,
        "proposals": [
          {
            "id": "d4-water-1",
            "kind": "dungeon",
            "title": "D4 Zora Temple Living Water",
            "summary": "Center pool + drain plug",
            "author": "Antigravity-ZoraSwarm",
            "branch": "proto/d4-living-water-v1",
            "target": "room:0x036",
            "schema": "yaze-dungeon-proposal-overlay",
            "state": "queued",
            "revision": 2,
            "revision_sha256": "abc123",
            "offered_at": "2026-11-24T02:45:00Z",
            "updated_at": "2026-11-24T02:45:00Z",
            "preview_count": 2,
            "verdict": "none",
            "comment_count": 1
          }
        ]
      }
      """
    case ("PATCH", "/api/v1/proposals/dungeon/d4-water-1/state"):
      payload = """
      {
        "id": "d4-water-1",
        "kind": "dungeon",
        "title": "D4 Zora Temple Living Water",
        "state": "later",
        "revision": 2,
        "revision_sha256": "abc123",
        "verdict": "none",
        "comment_count": 1
      }
      """
    case ("POST", "/api/v1/proposals/dungeon/d4-water-1/feedback"):
      status = 201
      payload = """
      {
        "id": "fb-1",
        "at": "2026-11-24T03:10:00Z",
        "author": "scawful",
        "decision": "approve",
        "comment": "Looks clean",
        "revision_sha256": "abc123"
      }
      """
    case ("GET", "/api/v1/annotations"):
      payload = """
      {
        "format": "yaze-canvas-annotations",
        "version": 1,
        "annotations": [
          {
            "id": "ann-1",
            "target": "room:0x1FF",
            "status": "open",
            "priority": "bug",
            "note": "Check expanded room ceiling",
            "created_at": "2026-11-24T03:00:00Z",
            "rom_sha1": "9e1a707b",
            "shapes": [
              {"type": "rect", "points": [[4, 8], [16.5, 24]]},
              {"type": "path", "points": [[1, 2], [3, 4], [5, 6]]}
            ],
            "replies": [
              {"author": "Codex", "created_at": "2026-11-24T03:05:00Z", "text": "Fixed", "link": "commit:abc"}
            ]
          }
        ]
      }
      """
    case ("POST", "/api/v1/annotations"):
      status = 201
      payload = """
      {
        "id": "ann-2",
        "target": "map:0x1E",
        "status": "open",
        "priority": "note",
        "note": "Coast edge",
        "created_at": "2026-11-24T03:11:00Z",
        "shapes": [{"type": "marker", "points": [[256, 128]]}],
        "replies": []
      }
      """
    case ("POST", "/api/v1/annotations/ann-1/replies"):
      payload = """
      {
        "id": "ann-1",
        "target": "room:0x1FF",
        "status": "addressed",
        "priority": "bug",
        "note": "Check expanded room ceiling",
        "created_at": "2026-11-24T03:00:00Z",
        "shapes": [{"type": "rect", "points": [[4, 8], [16.5, 24]]}],
        "replies": [
          {"author": "Codex", "created_at": "2026-11-24T03:05:00Z", "text": "Fixed", "link": "commit:abc"},
          {"author": "scawful", "created_at": "2026-11-24T03:12:00Z", "text": "Verified"}
        ]
      }
      """
    case ("GET", "/api/v1/board/api/atlas"):
      payload = """
      {
        "tracker": {
          "schema_version": 1,
          "updated": "2026-11-23",
          "description": "OOS progression",
          "beats": [{"id": "B02_D1", "act": 1, "label": "D1 Mushroom Grotto", "subtitle": "Lamp"}],
          "entries": [{"id": "lamp", "name": "Lamp", "icon": "lamp", "act": 1, "beat": "B02_D1", "earliest": "B02_D1", "kind": "required", "location": "D1 0x04B", "receipt": "$12", "sram": "$7EF34A", "note": ""}]
        }
      }
      """
    case ("GET", "/api/v1/board/api/agents"):
      payload = """
      {
        "ts": "2026-11-24T03:00:00Z",
        "goal": "Ship companion",
        "board": [{"name": "ios-companion", "base": "ios-companion", "date": "2026-11-23", "title": "Step 1", "lines": ["Working"], "closed": false}],
        "inbox": [{"n": 2, "status": "FYI", "date": "2026-11-23", "time": "22:00", "sender": "coord", "recipient": "ios", "text": "Start"}],
        "locks": {"heavy": "codex: build", "project_rom": "unlocked"}
      }
      """
    default:
      status = 404
      payload = "{\"error\":\"not found\"}"
    }

    let response = HTTPURLResponse(url: url, statusCode: status, httpVersion: nil, headerFields: nil)!
    client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
    client?.urlProtocol(self, didLoad: Data(payload.utf8))
    client?.urlProtocolDidFinishLoading(self)
  }

  override func stopLoading() {}
}

@main
struct ProposalAnnotationHarness {
  @MainActor static func main() async throws {
    // 1. CanvasTarget parsing & formatting (including expanded room 0x1FF)
    let roomExpanded = CanvasTarget(parsing: "room:0x1FF")
    precondition(roomExpanded?.kind == .room && roomExpanded?.id == 0x1FF)
    precondition(roomExpanded?.formatted == "room:0x1FF")
    precondition(CanvasTarget(parsing: "room:37")?.formatted == "room:0x25")
    precondition(CanvasTarget(parsing: "map:0x1E")?.id == 0x1E)
    precondition(CanvasTarget(parsing: "sheet:0x73")?.id == 0x73)
    precondition(CanvasTarget(parsing: "room:0x200") == nil)

    // 2. CanvasPoint wire encoding as 2-element [x, y] JSON array (not {x, y} object)
    let shape = CanvasShape(type: .rect, points: [CanvasPoint(x: 4, y: 8), CanvasPoint(x: 16.5, y: 24)])
    let encodedShape = try JSONEncoder().encode(shape)
    let jsonObj = try JSONSerialization.jsonObject(with: encodedShape) as! [String: Any]
    let rawPoints = jsonObj["points"] as! [[Double]]
    precondition(rawPoints.count == 2 && rawPoints[0] == [4.0, 8.0] && rawPoints[1] == [16.5, 24.0])
    let decodedShape = try JSONDecoder().decode(CanvasShape.self, from: encodedShape)
    precondition(decodedShape == shape)

    // 3. Ramer-Douglas-Peucker stroke simplification
    let collinear = [
      CanvasPoint(x: 0, y: 0),
      CanvasPoint(x: 5, y: 0.05),
      CanvasPoint(x: 10, y: 0.02),
      CanvasPoint(x: 15, y: 0)
    ]
    let simplifiedCollinear = CanvasStrokeSimplifier.simplify(points: collinear, epsilon: 0.25)
    precondition(simplifiedCollinear.count == 2)
    precondition(simplifiedCollinear.first == CanvasPoint(x: 0, y: 0))
    precondition(simplifiedCollinear.last == CanvasPoint(x: 15, y: 0))

    let cornerStroke = [
      CanvasPoint(x: 0, y: 0),
      CanvasPoint(x: 10, y: 0),
      CanvasPoint(x: 10, y: 10)
    ]
    let simplifiedCorner = CanvasStrokeSimplifier.simplify(points: cornerStroke, epsilon: 0.5)
    precondition(simplifiedCorner.count == 3)

    // 4. Coordinate space conversion & clamping
    let roomFrame = CGRect(x: 0, y: 0, width: 512, height: 512)
    let centerRoom = CanvasCoordinateSpace.room.viewPointToGamePoint(
      CGPoint(x: 256, y: 256),
      imageFrame: roomFrame,
      clamp: true
    )
    precondition(abs(centerRoom.x - 32.0) < 0.001 && abs(centerRoom.y - 32.0) < 0.001)
    let clampedRoom = CanvasCoordinateSpace.room.viewPointToGamePoint(
      CGPoint(x: -40, y: 900),
      imageFrame: roomFrame,
      clamp: true
    )
    precondition(clampedRoom.x == 0 && clampedRoom.y == 64)

    let clampedMap = CanvasCoordinateSpace.map.viewPointToGamePoint(
      CGPoint(x: 700, y: -10),
      imageFrame: roomFrame,
      clamp: true
    )
    precondition(clampedMap.x == 512 && clampedMap.y == 0)

    let sheetSpace = CanvasCoordinateSpace.sheet(width: 128, height: 32)
    let sheetCenter = sheetSpace.viewPointToGamePoint(
      CGPoint(x: 64, y: 16),
      imageFrame: CGRect(x: 0, y: 0, width: 128, height: 32),
      clamp: true
    )
    precondition(abs(sheetCenter.x - 64.0) < 0.001 && abs(sheetCenter.y - 16.0) < 0.001)

    // 5. Before/after preview pair detection
    let pair = ProposalPreviewPairDetector.defaultComparisonIndices(in: [
      ProposalPreviewRef(index: 0, label: "Reference"),
      ProposalPreviewRef(index: 1, label: "Before (Baseline)"),
      ProposalPreviewRef(index: 2, label: "After (Proposed)")
    ])
    precondition(pair?.before == 1 && pair?.after == 2)

    // 6. Wire Contract v1 Client Round-Trips via URLProtocol
    let config = URLSessionConfiguration.ephemeral
    config.protocolClasses = [MockWireProtocol.self]
    let api = DesktopAPIClient(
      session: URLSession(configuration: config),
      authToken: "wire-token",
      loadKeychainToken: false
    )
    api.connectManual(host: "wire.test", port: 8080)
    try await Task.sleep(nanoseconds: 100_000_000)
    precondition(api.isConnected)

    let list = try await api.fetchProposals()
    precondition(list.waitingCount == 1 && list.proposals.first?.id == "d4-water-1")

    let updatedSummary = try await api.updateProposalState(
      kind: "dungeon",
      id: "d4-water-1",
      state: .later,
      expectedRevisionSha256: "abc123"
    )
    precondition(updatedSummary.state == .later)

    let feedback = try await api.submitProposalFeedback(
      kind: "dungeon",
      id: "d4-water-1",
      request: ProposalFeedbackRequest(
        decision: .approve,
        author: "scawful",
        comment: "Looks clean",
        revisionSha256: "abc123",
        shapes: [shape]
      )
    )
    precondition(feedback.decision == .approve)

    let annotations = try await api.fetchCanvasAnnotations()
    precondition(annotations.count == 1 && annotations[0].target == "room:0x1FF")
    precondition(annotations[0].shapes.count == 2)

    let created = try await api.createCanvasAnnotation(
      CanvasAnnotationCreateRequest(
        target: "map:0x1E",
        priority: .note,
        note: "Coast edge",
        shapes: [CanvasShape(type: .marker, points: [CanvasPoint(x: 256, y: 128)])]
      )
    )
    precondition(created.id == "ann-2" && created.shapes.first?.type == .marker)

    let replied = try await api.replyToCanvasAnnotation(
      id: "ann-1",
      CanvasAnnotationReplyRequest(author: "scawful", text: "Verified", status: .addressed)
    )
    precondition(replied.status == .addressed && replied.replies.count == 2)

    let atlas = try await api.fetchBoardAtlas()
    precondition(atlas.tracker.beats.first?.id == "B02_D1")
    let agents = try await api.fetchBoardAgents()
    precondition(agents.locks.isHeavyLocked && !agents.locks.isRomLocked)

    // Board progression discrepancy logic
    let prog = BoardProgressionDetail(
      id: "lamp",
      receipt: "$12",
      siblings: ["lamp", "other_lamp"],
      rooms: [],
      plan: nil,
      planMessage: "Missing plan link"
    )
    precondition(prog.hasDiscrepancy && prog.discrepancyReasons.count == 3)

    // 7. Forward-compatible Proposal v2 fields & states ("landed", unknown future state)
    let v2LandedJson = """
    {
      "id": "d6-mines-1",
      "kind": "dungeon",
      "title": "Goron Stop 1",
      "state": "landed",
      "viewer_kind": "lookdev_ab",
      "review_board_id": "rb-215",
      "live_base_sha256": "deadbeef",
      "depends_on": ["dep-1", "dep-2"]
    }
    """
    let decodedV2 = try JSONDecoder().decode(ProposalSummary.self, from: Data(v2LandedJson.utf8))
    precondition(decodedV2.state == .landed)
    precondition(decodedV2.viewerKind == "lookdev_ab")
    precondition(decodedV2.reviewBoardId == "rb-215")
    precondition(decodedV2.liveBaseSha256 == "deadbeef")
    precondition(decodedV2.dependsOn == ["dep-1", "dep-2"])

    let futureStateJson = """
    {"id": "future-1", "kind": "overworld", "title": "Future", "state": "staged_next"}
    """
    let decodedFuture = try JSONDecoder().decode(ProposalSummary.self, from: Data(futureStateJson.utf8))
    precondition(decodedFuture.state == .queued)

    let detailV2 = try JSONDecoder().decode(ProposalDetail.self, from: Data(v2LandedJson.utf8))
    precondition(detailV2.state == .landed && detailV2.reviewBoardId == "rb-215")

    print("PASS: Wire Contract v1 JSON round-trips, RDP simplification, game-unit clamping, Board models")
  }
}
