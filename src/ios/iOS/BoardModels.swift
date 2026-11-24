import Foundation

struct BoardBeat: Identifiable, Codable, Hashable {
  let id: String
  let act: Int
  let label: String
  let subtitle: String

  init(id: String, act: Int, label: String, subtitle: String = "") {
    self.id = id
    self.act = act
    self.label = label
    self.subtitle = subtitle
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    id = try container.decode(String.self, forKey: .id)
    act = try container.decodeIfPresent(Int.self, forKey: .act) ?? 1
    label = try container.decodeIfPresent(String.self, forKey: .label) ?? id
    subtitle = try container.decodeIfPresent(String.self, forKey: .subtitle) ?? ""
  }
}

struct BoardEntry: Identifiable, Codable, Hashable {
  let id: String
  let name: String
  let icon: String
  let act: Int
  let beat: String
  let earliest: String
  let kind: String
  let location: String
  let receipt: String
  let sram: String
  let note: String

  init(
    id: String,
    name: String,
    icon: String = "",
    act: Int = 1,
    beat: String = "",
    earliest: String = "",
    kind: String = "",
    location: String = "",
    receipt: String = "",
    sram: String = "",
    note: String = ""
  ) {
    self.id = id
    self.name = name
    self.icon = icon
    self.act = act
    self.beat = beat
    self.earliest = earliest
    self.kind = kind
    self.location = location
    self.receipt = receipt
    self.sram = sram
    self.note = note
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    id = try container.decode(String.self, forKey: .id)
    name = try container.decodeIfPresent(String.self, forKey: .name) ?? id
    icon = try container.decodeIfPresent(String.self, forKey: .icon) ?? ""
    act = try container.decodeIfPresent(Int.self, forKey: .act) ?? 1
    beat = try container.decodeIfPresent(String.self, forKey: .beat) ?? ""
    earliest = try container.decodeIfPresent(String.self, forKey: .earliest) ?? ""
    kind = try container.decodeIfPresent(String.self, forKey: .kind) ?? ""
    location = try container.decodeIfPresent(String.self, forKey: .location) ?? ""
    receipt = try container.decodeIfPresent(String.self, forKey: .receipt) ?? ""
    sram = try container.decodeIfPresent(String.self, forKey: .sram) ?? ""
    note = try container.decodeIfPresent(String.self, forKey: .note) ?? ""
  }
}

struct BoardTracker: Codable, Equatable {
  let schemaVersion: Int
  let updated: String
  let description: String
  let beats: [BoardBeat]
  let entries: [BoardEntry]

  enum CodingKeys: String, CodingKey {
    case schemaVersion = "schema_version"
    case updated, description, beats, entries
  }

  init(schemaVersion: Int = 1, updated: String = "", description: String = "", beats: [BoardBeat] = [], entries: [BoardEntry] = []) {
    self.schemaVersion = schemaVersion
    self.updated = updated
    self.description = description
    self.beats = beats
    self.entries = entries
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    schemaVersion = try container.decodeIfPresent(Int.self, forKey: .schemaVersion) ?? 1
    updated = try container.decodeIfPresent(String.self, forKey: .updated) ?? ""
    description = try container.decodeIfPresent(String.self, forKey: .description) ?? ""
    beats = try container.decodeIfPresent([BoardBeat].self, forKey: .beats) ?? []
    entries = try container.decodeIfPresent([BoardEntry].self, forKey: .entries) ?? []
  }
}

struct BoardAtlasResponse: Codable, Equatable {
  let tracker: BoardTracker
  let icons: [String: String]?

  init(tracker: BoardTracker, icons: [String: String]? = nil) {
    self.tracker = tracker
    self.icons = icons
  }
}

struct BoardUpdate: Identifiable, Codable, Hashable {
  let id: String
  let ts: String
  let agent: String
  let status: String
  let text: String
  let ids: [String]
  let ref: String
  let board: String
  let media: [BoardMediaItem]
  let mediaTotal: Int
  let reviewBoard: BoardUpdateReviewRef?

  var isOpenCall: Bool {
    status == "needs-you" || status == "blocked"
  }

  enum CodingKeys: String, CodingKey {
    case id, ts, agent, status, text, ids, ref, board, media
    case mediaTotal = "media_total"
    case reviewBoard = "review_board"
  }

  init(
    id: String,
    ts: String,
    agent: String,
    status: String,
    text: String,
    ids: [String] = [],
    ref: String = "",
    board: String = "",
    media: [BoardMediaItem] = [],
    mediaTotal: Int = 0,
    reviewBoard: BoardUpdateReviewRef? = nil
  ) {
    self.id = id
    self.ts = ts
    self.agent = agent
    self.status = status
    self.text = text
    self.ids = ids
    self.ref = ref
    self.board = board
    self.media = media
    self.mediaTotal = mediaTotal
    self.reviewBoard = reviewBoard
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    id = try container.decodeIfPresent(String.self, forKey: .id) ?? UUID().uuidString
    ts = try container.decodeIfPresent(String.self, forKey: .ts) ?? ""
    agent = try container.decodeIfPresent(String.self, forKey: .agent) ?? ""
    status = try container.decodeIfPresent(String.self, forKey: .status) ?? "note"
    text = try container.decodeIfPresent(String.self, forKey: .text) ?? ""
    ids = try container.decodeIfPresent([String].self, forKey: .ids) ?? []
    ref = try container.decodeIfPresent(String.self, forKey: .ref) ?? ""
    board = (try? container.decodeIfPresent(String.self, forKey: .board)) ?? ""
    media = (try? container.decodeIfPresent([BoardMediaItem].self, forKey: .media)) ?? []
    mediaTotal = (try? container.decodeIfPresent(Int.self, forKey: .mediaTotal)) ?? media.count
    reviewBoard = try? container.decodeIfPresent(BoardUpdateReviewRef.self, forKey: .reviewBoard)
  }
}

struct BoardUpdatePostRequest: Codable, Equatable {
  let agent: String
  let status: String
  let text: String
  let ids: [String]
  let ref: String

  init(agent: String = "scawful", status: String = "note", text: String, ids: [String] = [], ref: String = "") {
    self.agent = agent
    self.status = status
    self.text = text
    self.ids = ids
    self.ref = ref
  }
}

struct BoardProgressionRoom: Identifiable, Codable, Hashable {
  let id: String
  let label: String
  let count: Int
}

struct BoardPlanNeed: Codable, Hashable {
  let step: String
  let what: String
}

struct BoardPlanMatch: Codable, Hashable {
  let id: String
  let step: String
  let whereLocation: String
  let needs: [BoardPlanNeed]
  let sha256: String

  enum CodingKeys: String, CodingKey {
    case id, step, needs, sha256
    case whereLocation = "where"
  }

  init(id: String, step: String, whereLocation: String = "", needs: [BoardPlanNeed] = [], sha256: String = "") {
    self.id = id
    self.step = step
    self.whereLocation = whereLocation
    self.needs = needs
    self.sha256 = sha256
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    id = try container.decode(String.self, forKey: .id)
    step = try container.decodeIfPresent(String.self, forKey: .step) ?? ""
    whereLocation = try container.decodeIfPresent(String.self, forKey: .whereLocation) ?? ""
    needs = try container.decodeIfPresent([BoardPlanNeed].self, forKey: .needs) ?? []
    sha256 = try container.decodeIfPresent(String.self, forKey: .sha256) ?? ""
  }
}

struct BoardProgressionDetail: Identifiable, Codable, Hashable {
  let id: String
  let receipt: String
  let siblings: [String]
  let rooms: [BoardProgressionRoom]
  let romSha256: String
  let indexedAt: String
  let evidence: String
  let plan: BoardPlanMatch?
  let planMessage: String
  let brief: String

  var discrepancyReasons: [String] {
    var reasons: [String] = []
    if siblings.count > 1 {
      reasons.append("Shared receipt with \(siblings.filter { $0 != id }.joined(separator: ", "))")
    }
    let trimmedReceipt = receipt.trimmingCharacters(in: .whitespacesAndNewlines)
    if !trimmedReceipt.isEmpty && trimmedReceipt != "-" && rooms.isEmpty {
      reasons.append("No indexed chest room matches receipt \(trimmedReceipt)")
    }
    if plan == nil {
      reasons.append(planMessage.isEmpty ? "No linked Yaze plan item" : planMessage)
    }
    return reasons
  }

  var hasDiscrepancy: Bool {
    !discrepancyReasons.isEmpty
  }

  enum CodingKeys: String, CodingKey {
    case id, receipt, siblings, rooms, evidence, plan, brief
    case romSha256 = "rom_sha256"
    case indexedAt = "indexed_at"
    case planMessage = "plan_message"
  }

  init(
    id: String,
    receipt: String = "",
    siblings: [String] = [],
    rooms: [BoardProgressionRoom] = [],
    romSha256: String = "",
    indexedAt: String = "",
    evidence: String = "",
    plan: BoardPlanMatch? = nil,
    planMessage: String = "",
    brief: String = ""
  ) {
    self.id = id
    self.receipt = receipt
    self.siblings = siblings
    self.rooms = rooms
    self.romSha256 = romSha256
    self.indexedAt = indexedAt
    self.evidence = evidence
    self.plan = plan
    self.planMessage = planMessage
    self.brief = brief
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    id = try container.decode(String.self, forKey: .id)
    receipt = try container.decodeIfPresent(String.self, forKey: .receipt) ?? ""
    siblings = try container.decodeIfPresent([String].self, forKey: .siblings) ?? []
    rooms = try container.decodeIfPresent([BoardProgressionRoom].self, forKey: .rooms) ?? []
    romSha256 = try container.decodeIfPresent(String.self, forKey: .romSha256) ?? ""
    indexedAt = try container.decodeIfPresent(String.self, forKey: .indexedAt) ?? ""
    evidence = try container.decodeIfPresent(String.self, forKey: .evidence) ?? ""
    plan = try container.decodeIfPresent(BoardPlanMatch.self, forKey: .plan)
    planMessage = try container.decodeIfPresent(String.self, forKey: .planMessage) ?? ""
    brief = try container.decodeIfPresent(String.self, forKey: .brief) ?? ""
  }
}

struct BoardAgentSection: Identifiable, Codable, Hashable {
  var id: String { "\(name)|\(date)" }
  let name: String
  let base: String
  let date: String
  let title: String
  let lines: [String]
  let closed: Bool

  init(name: String, base: String = "", date: String = "", title: String = "", lines: [String] = [], closed: Bool = false) {
    self.name = name
    self.base = base
    self.date = date
    self.title = title
    self.lines = lines
    self.closed = closed
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    name = try container.decode(String.self, forKey: .name)
    base = try container.decodeIfPresent(String.self, forKey: .base) ?? name
    date = try container.decodeIfPresent(String.self, forKey: .date) ?? ""
    title = try container.decodeIfPresent(String.self, forKey: .title) ?? ""
    lines = try container.decodeIfPresent([String].self, forKey: .lines) ?? []
    closed = try container.decodeIfPresent(Bool.self, forKey: .closed) ?? false
  }
}

struct BoardInboxMessage: Identifiable, Codable, Hashable {
  var id: String { "\(n)|\(date)|\(time)|\(sender)" }
  let n: Int
  let status: String
  let date: String
  let time: String
  let sender: String
  let recipient: String
  let text: String

  init(n: Int, status: String = "", date: String = "", time: String = "", sender: String = "", recipient: String = "", text: String = "") {
    self.n = n
    self.status = status
    self.date = date
    self.time = time
    self.sender = sender
    self.recipient = recipient
    self.text = text
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    n = try container.decodeIfPresent(Int.self, forKey: .n) ?? 0
    status = try container.decodeIfPresent(String.self, forKey: .status) ?? ""
    date = try container.decodeIfPresent(String.self, forKey: .date) ?? ""
    time = try container.decodeIfPresent(String.self, forKey: .time) ?? ""
    sender = try container.decodeIfPresent(String.self, forKey: .sender) ?? ""
    recipient = try container.decodeIfPresent(String.self, forKey: .recipient) ?? ""
    text = try container.decodeIfPresent(String.self, forKey: .text) ?? ""
  }
}

struct BoardLocks: Codable, Equatable {
  let heavy: String?
  let projectRom: String

  var isHeavyLocked: Bool {
    guard let heavy else { return false }
    return !heavy.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
  }

  var isRomLocked: Bool {
    let normalized = projectRom.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
    if normalized.isEmpty || normalized == "unknown" {
      return false
    }
    return !normalized.contains("unlocked") && !normalized.contains("free") && !normalized.contains("none")
  }

  enum CodingKeys: String, CodingKey {
    case heavy
    case projectRom = "project_rom"
  }

  init(heavy: String? = nil, projectRom: String = "unknown") {
    self.heavy = heavy
    self.projectRom = projectRom
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    heavy = try container.decodeIfPresent(String.self, forKey: .heavy)
    projectRom = try container.decodeIfPresent(String.self, forKey: .projectRom) ?? "unknown"
  }
}

struct BoardAgentsResponse: Codable, Equatable {
  let ts: String
  let goal: String
  let board: [BoardAgentSection]
  let inbox: [BoardInboxMessage]
  let locks: BoardLocks

  init(ts: String = "", goal: String = "", board: [BoardAgentSection] = [], inbox: [BoardInboxMessage] = [], locks: BoardLocks = BoardLocks()) {
    self.ts = ts
    self.goal = goal
    self.board = board
    self.inbox = inbox
    self.locks = locks
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    ts = try container.decodeIfPresent(String.self, forKey: .ts) ?? ""
    goal = try container.decodeIfPresent(String.self, forKey: .goal) ?? ""
    board = try container.decodeIfPresent([BoardAgentSection].self, forKey: .board) ?? []
    inbox = try container.decodeIfPresent([BoardInboxMessage].self, forKey: .inbox) ?? []
    locks = try container.decodeIfPresent(BoardLocks.self, forKey: .locks) ?? BoardLocks()
  }
}

struct BoardPin: Identifiable, Codable, Hashable {
  let id: String
  let world: String
  let x: Int
  let y: Int
  let text: String
  let kind: String
  let ref: String
  let author: String
  let ts: String
  let done: Bool
  let edited: String?

  init(
    id: String,
    world: String,
    x: Int,
    y: Int,
    text: String,
    kind: String = "note",
    ref: String = "",
    author: String = "",
    ts: String = "",
    done: Bool = false,
    edited: String? = nil
  ) {
    self.id = id
    self.world = world
    self.x = x
    self.y = y
    self.text = text
    self.kind = kind
    self.ref = ref
    self.author = author
    self.ts = ts
    self.done = done
    self.edited = edited
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    id = try container.decode(String.self, forKey: .id)
    world = try container.decodeIfPresent(String.self, forKey: .world) ?? "kalyxo"
    x = try container.decodeIfPresent(Int.self, forKey: .x) ?? 0
    y = try container.decodeIfPresent(Int.self, forKey: .y) ?? 0
    text = try container.decodeIfPresent(String.self, forKey: .text) ?? ""
    kind = try container.decodeIfPresent(String.self, forKey: .kind) ?? "note"
    ref = try container.decodeIfPresent(String.self, forKey: .ref) ?? ""
    author = try container.decodeIfPresent(String.self, forKey: .author) ?? ""
    ts = try container.decodeIfPresent(String.self, forKey: .ts) ?? ""
    done = try container.decodeIfPresent(Bool.self, forKey: .done) ?? false
    edited = try container.decodeIfPresent(String.self, forKey: .edited)
  }
}

struct BoardPinCreateRequest: Codable, Equatable {
  let world: String
  let x: Int
  let y: Int
  let text: String
  let kind: String
  let author: String
  let ref: String

  init(world: String, x: Int, y: Int, text: String, kind: String = "note", author: String = "scawful", ref: String = "") {
    self.world = world
    self.x = x
    self.y = y
    self.text = text
    self.kind = kind
    self.author = author
    self.ref = ref
  }
}
