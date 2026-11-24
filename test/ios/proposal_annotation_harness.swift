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
    case ("GET", "/api/v1/board/api/reviews"):
      payload = """
      {
        "boards": [
          {
            "id": "lens-wave2",
            "title": "Lens Wave 2",
            "ask": "Approve crypt peel wall?",
            "why": "Dungeon progression",
            "priority": "high",
            "author": "Antigravity-ItemForge",
            "group": "Items",
            "status": "current",
            "waiting": true,
            "details": ["Room 0x113", {"label": "Mode", "value": "PEEL_BG1"}],
            "media": [{"path": "shot.png", "caption": "Crypt peel", "url": "/reviews/media/lens-wave2/shot.png", "width": 256, "height": 224}],
            "questions": [
              {"id": "q_single", "prompt": "Accept?", "kind": "single", "required": true, "options": [{"id": "accept", "label": "Accept", "detail": "Safe", "media": 0, "recommended": true}]},
              {"id": "q_multi", "prompt": "Tags", "kind": "multi", "options": [{"id": "a", "label": "A"}], "allow_other": true},
              {"id": "q_bool", "prompt": "Playtested?", "kind": "yes_no"},
              {"id": "q_num", "prompt": "Offset", "kind": "number", "min": 0, "max": 255},
              {"id": "q_txt", "prompt": "Note", "kind": "text", "placeholder": "Optional"}
            ],
            "feedback": {"decision": "", "status": "", "comment": "", "answers": {}, "at": ""}
          }
        ],
        "total": 1,
        "waiting": 1,
        "answered": 0
      }
      """
    case ("POST", "/api/v1/board/api/reviews/lens-wave2/feedback"):
      payload = """
      {
        "board": {
          "id": "lens-wave2",
          "title": "Lens Wave 2",
          "priority": "high",
          "status": "current",
          "waiting": false,
          "feedback": {"decision": "looks_good", "status": "looks_good", "comment": "Ship it", "answers": {"q_single": {"value": "accept"}, "q_multi": {"value": ["a"], "other": "extra"}, "q_bool": {"value": true}, "q_num": {"value": 16}}, "at": "2026-11-24T07:00:00Z"}
        },
        "summary": "Lens Wave 2 -> looks good"
      }
      """
    case ("GET", "/api/v1/board/api/proposals"):
      payload = """
      {
        "entries": [
          {
            "id": "d4-water-1",
            "kind": "dungeon",
            "title": "D4 Water",
            "state": "queued",
            "revision": 2,
            "same_base_cand": false,
            "stale_vs_live": true,
            "viewer_kind": "lookdev_ab",
            "review_board_id": "lens-wave2",
            "variants": [{"id": "v1", "label": "Clean Pool", "caption": "Recommended"}],
            "verification": {"passed": true, "status": "pass"},
            "build": {"status": "ok", "commit": "abc123"},
            "playtest": {"rom": "/tmp/test.sfc", "instance": "oos-review-play"},
            "story_beat": {"speaker": "Farore", "message_id": "0x138", "room": "0x0B4", "lines": ["The waters", "wait below.", "Step lightly."]},
            "previews": [{"key": "k1", "thumb": "/api/workspace/image?root=x&p=y", "full": "/api/workspace/image?root=x&p=y", "caption": "After"}],
            "verdict": {"decision": "approve", "comment": "Nice", "tags": ["clean-seam"], "selected_variant": "v1"}
          }
        ],
        "total": 1,
        "waiting": 1,
        "live_rom_sha256": "deadbeef",
        "live_rom_sha1": "2b14c1a2"
      }
      """
    case ("POST", "/api/v1/board/api/proposals/d4-water-1/verdict"):
      payload = """
      {
        "ok": true,
        "state": "in_review",
        "summary": "D4 Water -> approve [clean-seam]",
        "verdict": {"decision": "approve", "comment": "Great", "tags": ["clean-seam"], "story_lines": ["Line 1", "Line 2", "Line 3"]}
      }
      """
    case ("GET", "/api/v1/board/api/review-items"):
      payload = """
      {
        "schema": "yaze.review_item_list.v2",
        "items": [
          {
            "id": "d7-ship",
            "kind": "combined",
            "title": "D7 Ship Polish",
            "author": "Antigravity-D7",
            "priority": "high",
            "state": "waiting",
            "waiting": true,
            "tldr": "Polishes ship rooms and combines 6 Kydrog beats.",
            "ask": "Approve ship rescue flow?",
            "changes": ["Lit Nexus", "Clean Cargo Hold"],
            "previews": [{"url": "/reviews/media/d7-ship/hero.png", "kind": "hero", "caption": "Lit Nexus", "pixel": true}],
            "questions": [
              {
                "id": "q1",
                "prompt": "Gate timing",
                "kind": "single",
                "default": "fast",
                "options": [{"id": "fast", "label": "Fast", "recommended": true}]
              }
            ],
            "story_beats": [
              {"proposal_id": "d7-story-01", "beat_id": "d7-story-01", "npc": "Kydrog", "room": "$0A4", "lines": ["Hold fast!"], "state": "queued"}
            ],
            "rom_diff": {"applicable": true, "baseline_sha256": "aaa", "candidate_sha256": "bbb", "same_hash": false, "stale_vs_live": false},
            "playtest": {"available": true, "rom": "/tmp/d7.sfc", "mac_supported": true, "retroid_supported": true},
            "open_in_yaze": {"available": true, "room_id": 164, "label": "Open Room 0xA4 in Yaze"},
            "board_id": "d7-ship",
            "proposal_ids": ["d7-ship", "d7-story-01"]
          }
        ],
        "total": 1,
        "waiting": 1,
        "deferred": 0,
        "raw_boards_waiting": 1,
        "raw_proposals_waiting": 2
      }
      """
    case ("POST", "/api/v1/board/api/review-items/d7-ship/decide"):
      payload = """
      {
        "ok": true,
        "id": "d7-ship",
        "decision": "approve",
        "board_synced": true,
        "proposals_synced": ["d7-ship", "d7-story-01"],
        "merge_decisions_synced": ["d7-ship"],
        "summary": "D7 Ship Polish -> approve"
      }
      """
    case ("POST", "/api/v1/board/api/proposals/d4-water-1/playtest"):
      payload = """
      {"ok": true, "launched": true, "pid": 4242, "instance": "oos-review-play", "rom": "/tmp/test.sfc"}
      """
    case ("GET", "/api/v1/board/api/updates"):
      payload = """
      [
        {
          "id": "u-1",
          "ts": "2026-11-24T07:06:52Z",
          "agent": "Antigravity-ItemForge",
          "status": "done",
          "text": "Lens Reveal v2.5 landed",
          "ids": [],
          "ref": "05d82d1c",
          "board": "lens-wave2",
          "media": [{"key": "sc:1", "showcase_id": "1", "thumb": "/showcase/thumb/1", "full": "/showcase/image/1", "caption": "Xray"}],
          "media_total": 3,
          "review_board": {"id": "lens-wave2", "title": "Lens Wave 2", "status": "current", "waiting": true, "url": "/reviews#board=lens-wave2", "media_count": 2, "question_count": 5}
        }
      ]
      """
    case ("GET", "/api/v1/board/atlas/index.json"):
      payload = """
      {
        "built": "2026-11-24T05:00:00Z",
        "rom_sha1": "2b14c1a25c876f21bd242642f84bd03455bd621e",
        "worlds": [{"id": "kalyxo", "label": "Kalyxo", "first": "00"}],
        "areas": [{"id": "00", "world": "kalyxo", "size": "large", "col": 0, "row": 0, "w": 2, "h": 2, "img": "ow/00.png", "sprites": 20, "entrances": 4, "holes": 1}],
        "rooms": [{"id": "00C", "label": "Grotto Entry", "dungeon": "D1", "img": "rooms/00C.png", "img_rom": "rooms/00C.rom.png", "gfx": "sheet 1", "err": ""}]
      }
      """
    case ("GET", "/api/v1/board/api/showcase"):
      payload = """
      {
        "entries": [
          {"id": "img1", "caption": "Boss test", "context": "d4", "collection": "Zora", "agent": "Antigravity", "credit": "Antigravity", "source": "handoffs", "image_count": 4, "stamp": 123456}
        ],
        "total": 1,
        "image_total": 4,
        "agents": ["Antigravity"],
        "page": 0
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

    // 8. Review Boards v2 + Enriched Board Proposals + Visual Updates + Board Proxy Normalization
    precondition(DesktopAPIClient.boardProxyPath(for: "/reviews/media/b/p.png") == "/api/v1/board/reviews/media/b/p.png")
    precondition(DesktopAPIClient.boardProxyPath(for: "/api/v1/board/api/updates") == "/api/v1/board/api/updates")

    let reviews = try await api.fetchReviewBoards()
    precondition(reviews.waiting == 1 && reviews.boards.first?.details.count == 2)
    precondition(reviews.boards.first?.details[0].value == "Room 0x113")
    precondition(reviews.boards.first?.details[1].label == "Mode")
    precondition(reviews.boards.first?.questions.count == 5)

    let fbResp = try await api.submitReviewBoardFeedback(
      id: "lens-wave2",
      request: ReviewBoardFeedbackRequest(
        decision: "looks_good",
        comment: "Ship it",
        answers: [
          "q_single": ReviewBoardAnswer(stringValue: "accept"),
          "q_multi": ReviewBoardAnswer(multiValue: ["a"], other: "extra"),
          "q_bool": ReviewBoardAnswer(boolValue: true),
          "q_num": ReviewBoardAnswer(numberValue: 16)
        ]
      )
    )
    precondition(fbResp.board.waiting == false && fbResp.board.feedback.decision == "looks_good")
    let sentFbData = MockWireProtocol.lastBody["POST /api/v1/board/api/reviews/lens-wave2/feedback"]!
    let sentFbJson = try JSONSerialization.jsonObject(with: sentFbData) as! [String: Any]
    let sentAnswers = sentFbJson["answers"] as! [String: [String: Any]]
    precondition((sentAnswers["q_bool"]?["value"] as? Bool) == true)
    precondition((sentAnswers["q_multi"]?["value"] as? [String]) == ["a"])

    let boardProps = try await api.fetchBoardProposals()
    precondition(boardProps.entries.count == 1)
    let bp = boardProps.entries[0]
    precondition(bp.staleVsLive && !bp.sameBaseCand && bp.verification?.isPassed == true)
    precondition(bp.storyBeat?.threeLines == ["The waters", "wait below.", "Step lightly."])
    precondition(bp.variants.first?.id == "v1" && bp.verdict?.tags == ["clean-seam"])

    let verdictResp = try await api.submitBoardProposalVerdict(
      id: "d4-water-1",
      request: BoardProposalVerdictRequest(
        decision: "approve",
        comment: "Great",
        tags: ["clean-seam"],
        storyLines: ["Line 1", "Line 2", "Line 3"]
      )
    )
    precondition(verdictResp.ok && verdictResp.state == "in_review")

    let playtestResp = try await api.launchBoardProposalPlaytest(id: "d4-water-1")
    precondition(playtestResp.launched && playtestResp.pid == 4242)

    let boardUpdates = try await api.fetchBoardUpdates()
    precondition(boardUpdates.count == 1 && boardUpdates[0].media.count == 1)
    precondition(boardUpdates[0].mediaTotal == 3 && boardUpdates[0].reviewBoard?.id == "lens-wave2")

    // 9. World Atlas + Showcase Gallery models & URL building
    precondition(DesktopAPIClient.showcasePath(query: "zora", agent: "Antigravity", view: "images", page: 2)
      .contains("view=images"))
    let atlasIndex = try await api.fetchAtlasIndex()
    precondition(atlasIndex.worlds.first?.id == "kalyxo")
    precondition(atlasIndex.areas.first?.mapId == 0 && atlasIndex.areas.first?.imageRelativePath == "/atlas/ow/00.png")
    precondition(atlasIndex.rooms.first?.roomId == 0x00C && atlasIndex.rooms.first?.romImageRelativePath == "/atlas/rooms/00C.rom.png")

    let showcase = try await api.fetchShowcase(view: "sessions")
    precondition(showcase.total == 1 && showcase.entries.first?.thumbPath == "/showcase/thumb/img1")
    precondition(showcase.entries.first?.fullPath == "/showcase/image/img1")

    // 10. Unified Review Items v2 (/api/v1/board/api/review-items)
    let unified = try await api.fetchReviewItems()
    precondition(unified.schema == "yaze.review_item_list.v2" && unified.waiting == 1)
    precondition(unified.items.count == 1)
    precondition(unified.items[0].storyBeats.count == 1)
    precondition(unified.items[0].questions.first?.defaultValue == "fast")
    precondition(unified.items[0].openInYaze.roomId == 164)

    let decideResp = try await api.decideReviewItem(
      id: "d7-ship",
      request: ReviewItemDecideRequest(
        decision: "approve",
        comment: "Ship",
        tags: ["good-direction"]
      )
    )
    precondition(decideResp.ok && decideResp.boardSynced)
    precondition(decideResp.proposalsSynced == ["d7-ship", "d7-story-01"])

    print("PASS: Wire Contract v1 JSON round-trips, RDP simplification, game-unit clamping, Board models")
  }
}
