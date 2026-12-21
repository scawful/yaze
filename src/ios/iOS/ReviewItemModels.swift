import Foundation

// MARK: - Unified Review Item Models (yaze.review_item.v2)

struct ReviewItemPreview: Identifiable, Codable, Hashable {
  let url: String
  let path: String
  let kind: String
  let caption: String
  let pixel: Bool

  var id: String { url.isEmpty ? path : url }

  enum CodingKeys: String, CodingKey {
    case url, path, kind, caption, pixel
  }

  init(url: String, path: String = "", kind: String = "", caption: String = "", pixel: Bool = true) {
    self.url = url
    self.path = path
    self.kind = kind
    self.caption = caption
    self.pixel = pixel
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    url = (try? c.decodeIfPresent(String.self, forKey: .url)) ?? ""
    path = (try? c.decodeIfPresent(String.self, forKey: .path)) ?? ""
    kind = (try? c.decodeIfPresent(String.self, forKey: .kind)) ?? ""
    caption = (try? c.decodeIfPresent(String.self, forKey: .caption)) ?? ""
    pixel = (try? c.decodeIfPresent(Bool.self, forKey: .pixel)) ?? true
  }
}

struct ReviewItemBeforeAfter: Codable, Hashable {
  let before: String
  let after: String

  init(before: String, after: String) {
    self.before = before
    self.after = after
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    before = (try? c.decodeIfPresent(String.self, forKey: .before)) ?? ""
    after = (try? c.decodeIfPresent(String.self, forKey: .after)) ?? ""
  }

  enum CodingKeys: String, CodingKey {
    case before, after
  }
}

struct ReviewItemRomDiff: Codable, Hashable {
  let applicable: Bool
  let baselineSha256: String
  let candidateSha256: String
  let sameHash: Bool
  let staleVsLive: Bool
  let changedBytes: Int?

  enum CodingKeys: String, CodingKey {
    case applicable
    case baselineSha256 = "baseline_sha256"
    case candidateSha256 = "candidate_sha256"
    case sameHash = "same_hash"
    case staleVsLive = "stale_vs_live"
    case changedBytes = "changed_bytes"
  }

  init(
    applicable: Bool = false,
    baselineSha256: String = "",
    candidateSha256: String = "",
    sameHash: Bool = false,
    staleVsLive: Bool = false,
    changedBytes: Int? = nil
  ) {
    self.applicable = applicable
    self.baselineSha256 = baselineSha256
    self.candidateSha256 = candidateSha256
    self.sameHash = sameHash
    self.staleVsLive = staleVsLive
    self.changedBytes = changedBytes
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    applicable = (try? c.decodeIfPresent(Bool.self, forKey: .applicable)) ?? false
    baselineSha256 = (try? c.decodeIfPresent(String.self, forKey: .baselineSha256)) ?? ""
    candidateSha256 = (try? c.decodeIfPresent(String.self, forKey: .candidateSha256)) ?? ""
    sameHash = (try? c.decodeIfPresent(Bool.self, forKey: .sameHash)) ?? false
    staleVsLive = (try? c.decodeIfPresent(Bool.self, forKey: .staleVsLive)) ?? false
    changedBytes = try? c.decodeIfPresent(Int.self, forKey: .changedBytes)
  }
}

struct ReviewItemPlaytest: Codable, Hashable {
  let available: Bool
  let rom: String
  let state: String
  let srm: String
  let instance: String
  let label: String
  let macSupported: Bool
  let retroidSupported: Bool
  let reason: String

  enum CodingKeys: String, CodingKey {
    case available, rom, state, srm, instance, label, reason
    case macSupported = "mac_supported"
    case retroidSupported = "retroid_supported"
  }

  init(
    available: Bool = false,
    rom: String = "",
    state: String = "",
    srm: String = "",
    instance: String = "oos-review-play",
    label: String = "",
    macSupported: Bool = false,
    retroidSupported: Bool = false,
    reason: String = ""
  ) {
    self.available = available
    self.rom = rom
    self.state = state
    self.srm = srm
    self.instance = instance
    self.label = label
    self.macSupported = macSupported
    self.retroidSupported = retroidSupported
    self.reason = reason
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    available = (try? c.decodeIfPresent(Bool.self, forKey: .available)) ?? false
    rom = (try? c.decodeIfPresent(String.self, forKey: .rom)) ?? ""
    state = (try? c.decodeIfPresent(String.self, forKey: .state)) ?? ""
    srm = (try? c.decodeIfPresent(String.self, forKey: .srm)) ?? ""
    instance = (try? c.decodeIfPresent(String.self, forKey: .instance)) ?? "oos-review-play"
    label = (try? c.decodeIfPresent(String.self, forKey: .label)) ?? ""
    macSupported = (try? c.decodeIfPresent(Bool.self, forKey: .macSupported)) ?? false
    retroidSupported = (try? c.decodeIfPresent(Bool.self, forKey: .retroidSupported)) ?? false
    reason = (try? c.decodeIfPresent(String.self, forKey: .reason)) ?? ""
  }
}

struct ReviewItemOpenInYaze: Codable, Hashable {
  let available: Bool
  let roomId: Int?
  let overworldMap: Int?
  let label: String

  enum CodingKeys: String, CodingKey {
    case available, label
    case roomId = "room_id"
    case overworldMap = "overworld_map"
  }

  init(available: Bool = false, roomId: Int? = nil, overworldMap: Int? = nil, label: String = "Open in Yaze") {
    self.available = available
    self.roomId = roomId
    self.overworldMap = overworldMap
    self.label = label
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    available = (try? c.decodeIfPresent(Bool.self, forKey: .available)) ?? false
    roomId = try? c.decodeIfPresent(Int.self, forKey: .roomId)
    overworldMap = try? c.decodeIfPresent(Int.self, forKey: .overworldMap)
    label = (try? c.decodeIfPresent(String.self, forKey: .label)) ?? "Open in Yaze"
  }
}

struct ReviewItemStoryBeat: Identifiable, Codable, Hashable {
  let proposalId: String
  let beatId: String
  let title: String
  let npc: String
  let screen: Int?
  let room: String
  let messageId: String
  let lines: [String]
  let state: String

  var id: String { proposalId.isEmpty ? beatId : proposalId }

  enum CodingKeys: String, CodingKey {
    case title, npc, speaker, screen, room, lines, state
    case proposalId = "proposal_id"
    case beatId = "beat_id"
    case messageId = "message_id"
  }

  init(
    proposalId: String = "",
    beatId: String = "",
    title: String = "",
    npc: String = "",
    screen: Int? = nil,
    room: String = "",
    messageId: String = "",
    lines: [String] = [],
    state: String = ""
  ) {
    self.proposalId = proposalId
    self.beatId = beatId
    self.title = title
    self.npc = npc
    self.screen = screen
    self.room = room
    self.messageId = messageId
    self.lines = lines
    self.state = state
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    proposalId = (try? c.decodeIfPresent(String.self, forKey: .proposalId)) ?? ""
    beatId = (try? c.decodeIfPresent(String.self, forKey: .beatId)) ?? proposalId
    title = (try? c.decodeIfPresent(String.self, forKey: .title)) ?? beatId
    let decodedNpc = (try? c.decodeIfPresent(String.self, forKey: .npc)) ?? ""
    let decodedSpeaker = (try? c.decodeIfPresent(String.self, forKey: .speaker)) ?? ""
    npc = decodedNpc.isEmpty ? decodedSpeaker : decodedNpc
    screen = try? c.decodeIfPresent(Int.self, forKey: .screen)
    room = (try? c.decodeIfPresent(String.self, forKey: .room)) ?? ""
    messageId = (try? c.decodeIfPresent(String.self, forKey: .messageId)) ?? ""
    lines = (try? c.decodeIfPresent([String].self, forKey: .lines)) ?? []
    state = (try? c.decodeIfPresent(String.self, forKey: .state)) ?? ""
  }

  func encode(to encoder: Encoder) throws {
    var c = encoder.container(keyedBy: CodingKeys.self)
    try c.encode(proposalId, forKey: .proposalId)
    try c.encode(beatId, forKey: .beatId)
    try c.encode(title, forKey: .title)
    try c.encode(npc, forKey: .npc)
    try c.encodeIfPresent(screen, forKey: .screen)
    try c.encode(room, forKey: .room)
    try c.encode(messageId, forKey: .messageId)
    try c.encode(lines, forKey: .lines)
    try c.encode(state, forKey: .state)
  }
}

struct ReviewItemTechNotes: Codable, Hashable {
  let boardId: String
  let proposalIds: [String]
  let primaryProposalId: String
  let boardRevision: Int?
  let proposalRevision: Int?
  let boardSha256: String
  let baselineSha256: String
  let candidateSha256: String
  let target: String
  let branch: String
  let rawSummary: String
  let notes: [String]

  enum CodingKeys: String, CodingKey {
    case target, branch, notes
    case boardId = "board_id"
    case proposalIds = "proposal_ids"
    case primaryProposalId = "primary_proposal_id"
    case boardRevision = "board_revision"
    case proposalRevision = "proposal_revision"
    case boardSha256 = "board_sha256"
    case baselineSha256 = "baseline_sha256"
    case candidateSha256 = "candidate_sha256"
    case rawSummary = "raw_summary"
  }

  init(
    boardId: String = "",
    proposalIds: [String] = [],
    primaryProposalId: String = "",
    boardRevision: Int? = nil,
    proposalRevision: Int? = nil,
    boardSha256: String = "",
    baselineSha256: String = "",
    candidateSha256: String = "",
    target: String = "",
    branch: String = "",
    rawSummary: String = "",
    notes: [String] = []
  ) {
    self.boardId = boardId
    self.proposalIds = proposalIds
    self.primaryProposalId = primaryProposalId
    self.boardRevision = boardRevision
    self.proposalRevision = proposalRevision
    self.boardSha256 = boardSha256
    self.baselineSha256 = baselineSha256
    self.candidateSha256 = candidateSha256
    self.target = target
    self.branch = branch
    self.rawSummary = rawSummary
    self.notes = notes
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    boardId = (try? c.decodeIfPresent(String.self, forKey: .boardId)) ?? ""
    proposalIds = (try? c.decodeIfPresent([String].self, forKey: .proposalIds)) ?? []
    primaryProposalId = (try? c.decodeIfPresent(String.self, forKey: .primaryProposalId)) ?? ""
    boardRevision = try? c.decodeIfPresent(Int.self, forKey: .boardRevision)
    proposalRevision = try? c.decodeIfPresent(Int.self, forKey: .proposalRevision)
    boardSha256 = (try? c.decodeIfPresent(String.self, forKey: .boardSha256)) ?? ""
    baselineSha256 = (try? c.decodeIfPresent(String.self, forKey: .baselineSha256)) ?? ""
    candidateSha256 = (try? c.decodeIfPresent(String.self, forKey: .candidateSha256)) ?? ""
    target = (try? c.decodeIfPresent(String.self, forKey: .target)) ?? ""
    branch = (try? c.decodeIfPresent(String.self, forKey: .branch)) ?? ""
    rawSummary = (try? c.decodeIfPresent(String.self, forKey: .rawSummary)) ?? ""
    notes = (try? c.decodeIfPresent([String].self, forKey: .notes)) ?? []
  }
}

struct ReviewItem: Identifiable, Codable, Hashable {
  let id: String
  let kind: String
  let title: String
  let author: String
  let group: String
  let priority: String
  let state: String
  let waiting: Bool
  let verdictStatus: String
  let verdictAt: String
  let createdAt: String
  let updatedAt: String
  let tldr: String
  let ask: String
  let changes: [String]
  let previews: [ReviewItemPreview]
  let beforeAfter: ReviewItemBeforeAfter?
  let questions: [ReviewBoardQuestion]
  let storyBeats: [ReviewItemStoryBeat]
  let romDiff: ReviewItemRomDiff
  let playtest: ReviewItemPlaytest
  let openInYaze: ReviewItemOpenInYaze
  let hasBoard: Bool
  let hasProposal: Bool
  let boardId: String
  let proposalIds: [String]
  let primaryProposalId: String
  let boardFeedback: ReviewBoardFeedbackSnapshot?
  let needsReReview: Bool
  let techNotes: ReviewItemTechNotes

  enum CodingKeys: String, CodingKey {
    case id, kind, title, author, group, priority, state, waiting
    case tldr, ask, changes, previews, questions
    case verdictStatus = "verdict_status"
    case verdictAt = "verdict_at"
    case createdAt = "created_at"
    case updatedAt = "updated_at"
    case beforeAfter = "before_after"
    case storyBeats = "story_beats"
    case romDiff = "rom_diff"
    case playtest
    case openInYaze = "open_in_yaze"
    case hasBoard = "has_board"
    case hasProposal = "has_proposal"
    case boardId = "board_id"
    case proposalIds = "proposal_ids"
    case primaryProposalId = "primary_proposal_id"
    case boardFeedback = "board_feedback"
    case needsReReview = "needs_re_review"
    case techNotes = "tech_notes"
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    id = try c.decode(String.self, forKey: .id)
    kind = (try? c.decodeIfPresent(String.self, forKey: .kind)) ?? "combined"
    title = (try? c.decodeIfPresent(String.self, forKey: .title)) ?? id
    author = (try? c.decodeIfPresent(String.self, forKey: .author)) ?? "Agent"
    group = (try? c.decodeIfPresent(String.self, forKey: .group)) ?? ""
    priority = (try? c.decodeIfPresent(String.self, forKey: .priority)) ?? "medium"
    state = (try? c.decodeIfPresent(String.self, forKey: .state)) ?? "waiting"
    waiting = (try? c.decodeIfPresent(Bool.self, forKey: .waiting)) ?? (state == "waiting")
    verdictStatus = (try? c.decodeIfPresent(String.self, forKey: .verdictStatus)) ?? ""
    verdictAt = (try? c.decodeIfPresent(String.self, forKey: .verdictAt)) ?? ""
    createdAt = (try? c.decodeIfPresent(String.self, forKey: .createdAt)) ?? ""
    updatedAt = (try? c.decodeIfPresent(String.self, forKey: .updatedAt)) ?? ""
    tldr = (try? c.decodeIfPresent(String.self, forKey: .tldr)) ?? ""
    ask = (try? c.decodeIfPresent(String.self, forKey: .ask)) ?? "Approve for next step?"
    changes = (try? c.decodeIfPresent([String].self, forKey: .changes)) ?? []
    previews = (try? c.decodeIfPresent([ReviewItemPreview].self, forKey: .previews)) ?? []
    beforeAfter = try? c.decodeIfPresent(ReviewItemBeforeAfter.self, forKey: .beforeAfter)
    questions = (try? c.decodeIfPresent([ReviewBoardQuestion].self, forKey: .questions)) ?? []
    storyBeats = (try? c.decodeIfPresent([ReviewItemStoryBeat].self, forKey: .storyBeats)) ?? []
    romDiff = (try? c.decodeIfPresent(ReviewItemRomDiff.self, forKey: .romDiff)) ?? ReviewItemRomDiff()
    playtest = (try? c.decodeIfPresent(ReviewItemPlaytest.self, forKey: .playtest)) ?? ReviewItemPlaytest()
    openInYaze = (try? c.decodeIfPresent(ReviewItemOpenInYaze.self, forKey: .openInYaze)) ?? ReviewItemOpenInYaze()
    hasBoard = (try? c.decodeIfPresent(Bool.self, forKey: .hasBoard)) ?? false
    hasProposal = (try? c.decodeIfPresent(Bool.self, forKey: .hasProposal)) ?? false
    boardId = (try? c.decodeIfPresent(String.self, forKey: .boardId)) ?? ""
    proposalIds = (try? c.decodeIfPresent([String].self, forKey: .proposalIds)) ?? []
    primaryProposalId = (try? c.decodeIfPresent(String.self, forKey: .primaryProposalId)) ?? ""
    boardFeedback = try? c.decodeIfPresent(ReviewBoardFeedbackSnapshot.self, forKey: .boardFeedback)
    needsReReview = (try? c.decodeIfPresent(Bool.self, forKey: .needsReReview)) ?? false
    techNotes = (try? c.decodeIfPresent(ReviewItemTechNotes.self, forKey: .techNotes)) ?? ReviewItemTechNotes()
  }
}

struct ReviewItemListResponse: Codable {
  let schema: String
  let items: [ReviewItem]
  let total: Int
  let waiting: Int
  let deferred: Int
  let rawBoardsWaiting: Int
  let rawProposalsWaiting: Int

  enum CodingKeys: String, CodingKey {
    case schema, items, total, waiting, deferred
    case rawBoardsWaiting = "raw_boards_waiting"
    case rawProposalsWaiting = "raw_proposals_waiting"
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    schema = (try? c.decodeIfPresent(String.self, forKey: .schema)) ?? "yaze.review_item_list.v2"
    items = (try? c.decodeIfPresent([ReviewItem].self, forKey: .items)) ?? []
    total = (try? c.decodeIfPresent(Int.self, forKey: .total)) ?? items.count
    waiting = (try? c.decodeIfPresent(Int.self, forKey: .waiting)) ?? 0
    deferred = (try? c.decodeIfPresent(Int.self, forKey: .deferred)) ?? 0
    rawBoardsWaiting = (try? c.decodeIfPresent(Int.self, forKey: .rawBoardsWaiting)) ?? 0
    rawProposalsWaiting = (try? c.decodeIfPresent(Int.self, forKey: .rawProposalsWaiting)) ?? 0
  }
}

struct ReviewItemBeatEditPayload: Codable, Hashable {
  let lines: [String]
  let decision: String
}

struct ReviewItemDecideRequest: Codable {
  let decision: String
  let comment: String
  let tags: [String]
  let answers: [String: ReviewBoardAnswer]?
  let storyBeats: [String: ReviewItemBeatEditPayload]?

  enum CodingKeys: String, CodingKey {
    case decision, comment, tags, answers
    case storyBeats = "story_beats"
  }

  init(
    decision: String,
    comment: String = "",
    tags: [String] = [],
    answers: [String: ReviewBoardAnswer]? = nil,
    storyBeats: [String: ReviewItemBeatEditPayload]? = nil
  ) {
    self.decision = decision
    self.comment = comment
    self.tags = tags
    self.answers = answers
    self.storyBeats = storyBeats
  }
}

struct ReviewItemDecideResponse: Codable {
  let ok: Bool
  let id: String
  let decision: String
  let boardSynced: Bool
  let proposalsSynced: [String]
  let mergeDecisionsSynced: [String]
  let summary: String
  let item: ReviewItem?

  enum CodingKeys: String, CodingKey {
    case ok, id, decision, summary, item
    case boardSynced = "board_synced"
    case proposalsSynced = "proposals_synced"
    case mergeDecisionsSynced = "merge_decisions_synced"
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    ok = (try? c.decodeIfPresent(Bool.self, forKey: .ok)) ?? false
    id = (try? c.decodeIfPresent(String.self, forKey: .id)) ?? ""
    decision = (try? c.decodeIfPresent(String.self, forKey: .decision)) ?? ""
    boardSynced = (try? c.decodeIfPresent(Bool.self, forKey: .boardSynced)) ?? false
    proposalsSynced = (try? c.decodeIfPresent([String].self, forKey: .proposalsSynced)) ?? []
    mergeDecisionsSynced = (try? c.decodeIfPresent([String].self, forKey: .mergeDecisionsSynced)) ?? []
    summary = (try? c.decodeIfPresent(String.self, forKey: .summary)) ?? ""
    item = try? c.decodeIfPresent(ReviewItem.self, forKey: .item)
  }
}

struct ReviewItemPlaytestResponse: Codable {
  let ok: Bool
  let launched: Bool
  let target: String
  let serial: String?
  let channel: String?
  let instance: String?
  let pid: Int?
  let rom: String?
  let error: String?
}

struct ReviewItemOpenYazeResponse: Codable {
  let ok: Bool
  let launched: Bool
  let pid: Int?
  let id: String
  let roomId: Int?
  let overworldMap: Int?

  enum CodingKeys: String, CodingKey {
    case ok, launched, pid, id
    case roomId = "room_id"
    case overworldMap = "overworld_map"
  }
}
