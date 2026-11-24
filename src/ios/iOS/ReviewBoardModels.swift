import Foundation

// MARK: - Board Media & Review References (Updates Feed + Shared)

struct BoardMediaItem: Identifiable, Codable, Hashable {
  let key: String
  let showcaseId: String?
  let thumb: String
  let full: String
  let caption: String
  let width: Int?
  let height: Int?

  var id: String {
    if !key.isEmpty { return key }
    if !full.isEmpty { return full }
    return thumb
  }

  var displayThumbPath: String { thumb.isEmpty ? full : thumb }
  var displayFullPath: String { full.isEmpty ? thumb : full }

  enum CodingKeys: String, CodingKey {
    case key, thumb, full, caption, width, height, url, path
    case showcaseId = "showcase_id"
  }

  init(
    key: String = "",
    showcaseId: String? = nil,
    thumb: String = "",
    full: String = "",
    caption: String = "",
    width: Int? = nil,
    height: Int? = nil
  ) {
    self.key = key
    self.showcaseId = showcaseId
    self.thumb = thumb
    self.full = full
    self.caption = caption
    self.width = width
    self.height = height
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    let fallbackUrl = (try? c.decodeIfPresent(String.self, forKey: .url)) ?? ""
    let fallbackPath = (try? c.decodeIfPresent(String.self, forKey: .path)) ?? ""
    let decodedThumb = (try? c.decodeIfPresent(String.self, forKey: .thumb)) ?? fallbackUrl
    let decodedFull = (try? c.decodeIfPresent(String.self, forKey: .full)) ?? fallbackUrl
    key = (try? c.decodeIfPresent(String.self, forKey: .key)) ?? (fallbackPath.isEmpty ? decodedFull : fallbackPath)
    showcaseId = try? c.decodeIfPresent(String.self, forKey: .showcaseId)
    thumb = decodedThumb.isEmpty ? decodedFull : decodedThumb
    full = decodedFull.isEmpty ? decodedThumb : decodedFull
    caption = (try? c.decodeIfPresent(String.self, forKey: .caption)) ?? ""
    width = (try? c.decodeIfPresent(Int.self, forKey: .width)) ?? nil
    height = (try? c.decodeIfPresent(Int.self, forKey: .height)) ?? nil
  }

  func encode(to encoder: Encoder) throws {
    var c = encoder.container(keyedBy: CodingKeys.self)
    try c.encode(key, forKey: .key)
    try c.encodeIfPresent(showcaseId, forKey: .showcaseId)
    try c.encode(thumb, forKey: .thumb)
    try c.encode(full, forKey: .full)
    try c.encode(caption, forKey: .caption)
    try c.encodeIfPresent(width, forKey: .width)
    try c.encodeIfPresent(height, forKey: .height)
  }
}

struct BoardUpdateReviewRef: Codable, Hashable {
  let id: String
  let title: String
  let status: String
  let waiting: Bool
  let url: String
  let mediaCount: Int
  let questionCount: Int

  enum CodingKeys: String, CodingKey {
    case id, title, status, waiting, url
    case mediaCount = "media_count"
    case questionCount = "question_count"
  }

  init(
    id: String,
    title: String = "",
    status: String = "current",
    waiting: Bool = true,
    url: String = "",
    mediaCount: Int = 0,
    questionCount: Int = 0
  ) {
    self.id = id
    self.title = title
    self.status = status
    self.waiting = waiting
    self.url = url
    self.mediaCount = mediaCount
    self.questionCount = questionCount
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    id = try c.decode(String.self, forKey: .id)
    title = (try? c.decodeIfPresent(String.self, forKey: .title)) ?? id
    status = (try? c.decodeIfPresent(String.self, forKey: .status)) ?? "current"
    waiting = (try? c.decodeIfPresent(Bool.self, forKey: .waiting)) ?? false
    url = (try? c.decodeIfPresent(String.self, forKey: .url)) ?? ""
    mediaCount = (try? c.decodeIfPresent(Int.self, forKey: .mediaCount)) ?? 0
    questionCount = (try? c.decodeIfPresent(Int.self, forKey: .questionCount)) ?? 0
  }
}

// MARK: - Review Boards v2 (/api/reviews)

struct ReviewBoardMedia: Identifiable, Codable, Hashable {
  let path: String
  let caption: String
  let url: String
  let width: Int?
  let height: Int?

  var id: String { path.isEmpty ? url : path }

  enum CodingKeys: String, CodingKey {
    case path, caption, url, width, height
  }

  init(path: String, caption: String = "", url: String, width: Int? = nil, height: Int? = nil) {
    self.path = path
    self.caption = caption
    self.url = url
    self.width = width
    self.height = height
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    path = (try? c.decodeIfPresent(String.self, forKey: .path)) ?? ""
    caption = (try? c.decodeIfPresent(String.self, forKey: .caption)) ?? ""
    url = (try? c.decodeIfPresent(String.self, forKey: .url)) ?? ""
    width = try? c.decodeIfPresent(Int.self, forKey: .width)
    height = try? c.decodeIfPresent(Int.self, forKey: .height)
  }
}

private extension KeyedDecodingContainer {
  func firstNonEmptyString(for keys: [Key]) -> String {
    for key in keys {
      if let value = try? decodeIfPresent(String.self, forKey: key), !value.isEmpty {
        return value
      }
    }
    return ""
  }
}

struct ReviewBoardDetailItem: Identifiable, Codable, Hashable {
  let label: String
  let value: String

  var id: String { "\(label)|\(value)" }

  private enum FlexibleKeys: String, CodingKey {
    case label, key, title, name, value, text, detail, summary, note, description
  }

  init(label: String = "", value: String) {
    self.label = label
    self.value = value
  }

  init(from decoder: Decoder) throws {
    if let single = try? decoder.singleValueContainer(),
       let str = try? single.decode(String.self) {
      label = ""
      value = str
      return
    }
    if let c = try? decoder.container(keyedBy: FlexibleKeys.self) {
      label = c.firstNonEmptyString(for: [.label, .key, .title, .name])
      value = c.firstNonEmptyString(for: [.value, .text, .detail, .summary, .note, .description])
      return
    }
    label = ""
    value = ""
  }

  func encode(to encoder: Encoder) throws {
    if label.isEmpty {
      var single = encoder.singleValueContainer()
      try single.encode(value)
    } else {
      var c = encoder.container(keyedBy: FlexibleKeys.self)
      try c.encode(label, forKey: .label)
      try c.encode(value, forKey: .value)
    }
  }
}

struct ReviewBoardOption: Identifiable, Codable, Hashable {
  let id: String
  let label: String
  let detail: String
  let media: Int?
  let recommended: Bool

  enum CodingKeys: String, CodingKey {
    case id, label, detail, media, recommended
  }

  init(
    id: String,
    label: String,
    detail: String = "",
    media: Int? = nil,
    recommended: Bool = false
  ) {
    self.id = id
    self.label = label
    self.detail = detail
    self.media = media
    self.recommended = recommended
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    id = (try? c.decodeIfPresent(String.self, forKey: .id)) ?? UUID().uuidString
    label = (try? c.decodeIfPresent(String.self, forKey: .label)) ?? id
    detail = (try? c.decodeIfPresent(String.self, forKey: .detail)) ?? ""
    if let m = try? c.decodeIfPresent(Int.self, forKey: .media) {
      media = m
    } else {
      media = nil
    }
    recommended = (try? c.decodeIfPresent(Bool.self, forKey: .recommended)) ?? false
  }
}

enum ReviewBoardQuestionKind: String, Codable, Hashable {
  case single
  case multi
  case yesNo = "yes_no"
  case number
  case text

  init(from decoder: Decoder) throws {
    let c = try decoder.singleValueContainer()
    let raw = ((try? c.decode(String.self)) ?? "single").trimmingCharacters(in: .whitespacesAndNewlines)
    self = ReviewBoardQuestionKind(rawValue: raw) ?? .text
  }
}

struct ReviewBoardQuestion: Identifiable, Codable, Hashable {
  let id: String
  let prompt: String
  let kind: ReviewBoardQuestionKind
  let required: Bool
  let defaultValue: String?
  let options: [ReviewBoardOption]
  let allowOther: Bool
  let placeholder: String
  let min: Double?
  let max: Double?

  enum CodingKeys: String, CodingKey {
    case id, prompt, kind, required, options, placeholder, min, max
    case defaultValue = "default"
    case allowOther = "allow_other"
  }

  init(
    id: String,
    prompt: String,
    kind: ReviewBoardQuestionKind = .single,
    required: Bool = false,
    defaultValue: String? = nil,
    options: [ReviewBoardOption] = [],
    allowOther: Bool = false,
    placeholder: String = "",
    min: Double? = nil,
    max: Double? = nil
  ) {
    self.id = id
    self.prompt = prompt
    self.kind = kind
    self.required = required
    self.defaultValue = defaultValue
    self.options = options
    self.allowOther = allowOther
    self.placeholder = placeholder
    self.min = min
    self.max = max
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    id = (try? c.decodeIfPresent(String.self, forKey: .id)) ?? UUID().uuidString
    prompt = (try? c.decodeIfPresent(String.self, forKey: .prompt)) ?? id
    kind = (try? c.decodeIfPresent(ReviewBoardQuestionKind.self, forKey: .kind)) ?? .single
    required = (try? c.decodeIfPresent(Bool.self, forKey: .required)) ?? false
    defaultValue = try? c.decodeIfPresent(String.self, forKey: .defaultValue)
    options = (try? c.decodeIfPresent([ReviewBoardOption].self, forKey: .options)) ?? []
    allowOther = (try? c.decodeIfPresent(Bool.self, forKey: .allowOther)) ?? false
    placeholder = (try? c.decodeIfPresent(String.self, forKey: .placeholder)) ?? ""
    min = try? c.decodeIfPresent(Double.self, forKey: .min)
    max = try? c.decodeIfPresent(Double.self, forKey: .max)
  }
}

struct ReviewBoardAnswer: Codable, Hashable {
  var stringValue: String?
  var multiValue: [String]?
  var boolValue: Bool?
  var numberValue: Double?
  var other: String?

  enum CodingKeys: String, CodingKey {
    case value, other
  }

  init(
    stringValue: String? = nil,
    multiValue: [String]? = nil,
    boolValue: Bool? = nil,
    numberValue: Double? = nil,
    other: String? = nil
  ) {
    self.stringValue = stringValue
    self.multiValue = multiValue
    self.boolValue = boolValue
    self.numberValue = numberValue
    self.other = other
  }

  var hasContent: Bool {
    if let s = stringValue, !s.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
      return true
    }
    if let m = multiValue, !m.isEmpty {
      return true
    }
    if boolValue != nil || numberValue != nil {
      return true
    }
    if let o = other, !o.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
      return true
    }
    return false
  }

  init(from decoder: Decoder) throws {
    if let c = try? decoder.container(keyedBy: CodingKeys.self) {
      other = try? c.decodeIfPresent(String.self, forKey: .other)
      if let b = try? c.decodeIfPresent(Bool.self, forKey: .value) {
        boolValue = b
      } else if let arr = try? c.decodeIfPresent([String].self, forKey: .value) {
        multiValue = arr
      } else if let num = try? c.decodeIfPresent(Double.self, forKey: .value) {
        numberValue = num
      } else if let str = try? c.decodeIfPresent(String.self, forKey: .value) {
        stringValue = str
      }
      return
    }
    if let single = try? decoder.singleValueContainer() {
      if let b = try? single.decode(Bool.self) {
        boolValue = b
      } else if let arr = try? single.decode([String].self) {
        multiValue = arr
      } else if let num = try? single.decode(Double.self) {
        numberValue = num
      } else if let str = try? single.decode(String.self) {
        stringValue = str
      }
    }
  }

  func encode(to encoder: Encoder) throws {
    var c = encoder.container(keyedBy: CodingKeys.self)
    if let multiValue {
      try c.encode(multiValue, forKey: .value)
    } else if let boolValue {
      try c.encode(boolValue, forKey: .value)
    } else if let numberValue {
      try c.encode(numberValue, forKey: .value)
    } else if let stringValue {
      try c.encode(stringValue, forKey: .value)
    }
    if let other, !other.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
      try c.encode(other, forKey: .other)
    }
  }
}

struct ReviewBoardFeedbackSnapshot: Codable, Hashable {
  let decision: String
  let status: String
  let comment: String
  let answers: [String: ReviewBoardAnswer]
  let at: String

  enum CodingKeys: String, CodingKey {
    case decision, status, comment, answers, at
  }

  init(
    decision: String = "",
    status: String = "",
    comment: String = "",
    answers: [String: ReviewBoardAnswer] = [:],
    at: String = ""
  ) {
    self.decision = decision
    self.status = status
    self.comment = comment
    self.answers = answers
    self.at = at
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    decision = (try? c.decodeIfPresent(String.self, forKey: .decision)) ?? ""
    status = (try? c.decodeIfPresent(String.self, forKey: .status)) ?? ""
    comment = (try? c.decodeIfPresent(String.self, forKey: .comment)) ?? ""
    answers = (try? c.decodeIfPresent([String: ReviewBoardAnswer].self, forKey: .answers)) ?? [:]
    at = (try? c.decodeIfPresent(String.self, forKey: .at)) ?? ""
  }
}

struct ReviewBoardRecord: Identifiable, Codable, Hashable {
  let id: String
  let dirName: String
  let schema: String
  let title: String
  let ask: String
  let why: String
  let priority: String
  let author: String
  let group: String
  let createdAt: String
  let status: String
  let order: Int
  let details: [ReviewBoardDetailItem]
  let questions: [ReviewBoardQuestion]
  let media: [ReviewBoardMedia]
  let waiting: Bool
  let feedback: ReviewBoardFeedbackSnapshot
  let boardSha256: String
  let revision: Int
  let updatedAt: String
  let needsReReview: Bool
  let readinessTier: String

  enum CodingKeys: String, CodingKey {
    case id, schema, title, ask, why, priority, author, group, status, order, details, questions, media, waiting, feedback, revision
    case dirName = "dir_name"
    case createdAt = "created_at"
    case boardSha256 = "board_sha256"
    case updatedAt = "updated_at"
    case needsReReview = "needs_re_review"
    case readinessTier = "readiness_tier"
  }

  init(
    id: String,
    dirName: String = "",
    schema: String = "yaze.review_board.v2",
    title: String = "",
    ask: String = "",
    why: String = "",
    priority: String = "medium",
    author: String = "Agent",
    group: String = "",
    createdAt: String = "",
    status: String = "current",
    order: Int = 0,
    details: [ReviewBoardDetailItem] = [],
    questions: [ReviewBoardQuestion] = [],
    media: [ReviewBoardMedia] = [],
    waiting: Bool = true,
    feedback: ReviewBoardFeedbackSnapshot = ReviewBoardFeedbackSnapshot(),
    boardSha256: String = "",
    revision: Int = 1,
    updatedAt: String = "",
    needsReReview: Bool = false,
    readinessTier: String = ""
  ) {
    self.id = id
    self.dirName = dirName
    self.schema = schema
    self.title = title.isEmpty ? id : title
    self.ask = ask
    self.why = why
    self.priority = priority
    self.author = author
    self.group = group
    self.createdAt = createdAt
    self.status = status
    self.order = order
    self.details = details
    self.questions = questions
    self.media = media
    self.waiting = waiting
    self.feedback = feedback
    self.boardSha256 = boardSha256
    self.revision = revision
    self.updatedAt = updatedAt
    self.needsReReview = needsReReview
    self.readinessTier = readinessTier
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    id = try c.decode(String.self, forKey: .id)
    dirName = (try? c.decodeIfPresent(String.self, forKey: .dirName)) ?? id
    schema = (try? c.decodeIfPresent(String.self, forKey: .schema)) ?? "yaze.review_board.v2"
    title = (try? c.decodeIfPresent(String.self, forKey: .title)) ?? id
    ask = (try? c.decodeIfPresent(String.self, forKey: .ask)) ?? ""
    why = (try? c.decodeIfPresent(String.self, forKey: .why)) ?? ""
    priority = (try? c.decodeIfPresent(String.self, forKey: .priority)) ?? "medium"
    author = (try? c.decodeIfPresent(String.self, forKey: .author)) ?? "Agent"
    group = (try? c.decodeIfPresent(String.self, forKey: .group)) ?? ""
    createdAt = (try? c.decodeIfPresent(String.self, forKey: .createdAt)) ?? ""
    status = (try? c.decodeIfPresent(String.self, forKey: .status)) ?? "current"
    order = (try? c.decodeIfPresent(Int.self, forKey: .order)) ?? 0
    details = (try? c.decodeIfPresent([ReviewBoardDetailItem].self, forKey: .details)) ?? []
    questions = (try? c.decodeIfPresent([ReviewBoardQuestion].self, forKey: .questions)) ?? []
    media = (try? c.decodeIfPresent([ReviewBoardMedia].self, forKey: .media)) ?? []
    waiting = (try? c.decodeIfPresent(Bool.self, forKey: .waiting)) ?? false
    feedback = (try? c.decodeIfPresent(ReviewBoardFeedbackSnapshot.self, forKey: .feedback)) ?? ReviewBoardFeedbackSnapshot()
    boardSha256 = (try? c.decodeIfPresent(String.self, forKey: .boardSha256)) ?? ""
    revision = (try? c.decodeIfPresent(Int.self, forKey: .revision)) ?? 1
    updatedAt = (try? c.decodeIfPresent(String.self, forKey: .updatedAt)) ?? ""
    needsReReview = (try? c.decodeIfPresent(Bool.self, forKey: .needsReReview)) ?? false
    readinessTier = (try? c.decodeIfPresent(String.self, forKey: .readinessTier)) ?? ""
  }
}

struct ReviewBoardListResponse: Codable, Equatable {
  let boards: [ReviewBoardRecord]
  let total: Int
  let waiting: Int
  let answered: Int

  init(boards: [ReviewBoardRecord] = [], total: Int = 0, waiting: Int = 0, answered: Int = 0) {
    self.boards = boards
    self.total = total
    self.waiting = waiting
    self.answered = answered
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    boards = (try? c.decodeIfPresent([ReviewBoardRecord].self, forKey: .boards)) ?? []
    total = (try? c.decodeIfPresent(Int.self, forKey: .total)) ?? boards.count
    waiting = (try? c.decodeIfPresent(Int.self, forKey: .waiting)) ?? boards.filter(\.waiting).count
    answered = (try? c.decodeIfPresent(Int.self, forKey: .answered))
      ?? boards.filter { $0.status == "current" && !$0.waiting }.count
  }
}

struct ReviewBoardFeedbackRequest: Codable, Equatable {
  let decision: String
  let comment: String
  let answers: [String: ReviewBoardAnswer]

  init(decision: String, comment: String = "", answers: [String: ReviewBoardAnswer] = [:]) {
    self.decision = decision
    self.comment = comment
    self.answers = answers
  }
}

struct ReviewBoardFeedbackResponse: Codable, Equatable {
  let board: ReviewBoardRecord
  let summary: String

  init(board: ReviewBoardRecord, summary: String = "") {
    self.board = board
    self.summary = summary
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    board = try c.decode(ReviewBoardRecord.self, forKey: .board)
    summary = (try? c.decodeIfPresent(String.self, forKey: .summary)) ?? ""
  }
}

// MARK: - Enriched Board Proposals v2 (/api/proposals via board proxy)

enum ProposalQuickTags {
  static let defaults: [String] = [
    "good-silhouette",
    "clean-seam",
    "palette-fix",
    "too-busy",
    "retarget-base",
    "door-align",
  ]
}

struct BoardProposalPreview: Identifiable, Codable, Hashable {
  let key: String
  let thumb: String
  let full: String
  let caption: String

  var id: String {
    if !key.isEmpty { return key }
    if !full.isEmpty { return full }
    return thumb
  }

  var displayThumbPath: String { thumb.isEmpty ? full : thumb }
  var displayFullPath: String { full.isEmpty ? thumb : full }

  enum CodingKeys: String, CodingKey {
    case key, thumb, full, caption, url, label
  }

  init(key: String = "", thumb: String = "", full: String = "", caption: String = "") {
    self.key = key
    self.thumb = thumb
    self.full = full
    self.caption = caption
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    let fallbackUrl = (try? c.decodeIfPresent(String.self, forKey: .url)) ?? ""
    let decodedThumb = (try? c.decodeIfPresent(String.self, forKey: .thumb)) ?? fallbackUrl
    let decodedFull = (try? c.decodeIfPresent(String.self, forKey: .full)) ?? fallbackUrl
    key = (try? c.decodeIfPresent(String.self, forKey: .key)) ?? decodedFull
    thumb = decodedThumb.isEmpty ? decodedFull : decodedThumb
    full = decodedFull.isEmpty ? decodedThumb : decodedFull
    caption = (try? c.decodeIfPresent(String.self, forKey: .caption))
      ?? (try? c.decodeIfPresent(String.self, forKey: .label))
      ?? ""
  }

  func encode(to encoder: Encoder) throws {
    var c = encoder.container(keyedBy: CodingKeys.self)
    try c.encode(key, forKey: .key)
    try c.encode(thumb, forKey: .thumb)
    try c.encode(full, forKey: .full)
    try c.encode(caption, forKey: .caption)
  }
}

struct BoardProposalVerification: Codable, Hashable {
  let passed: Bool?
  let status: String?
  let summary: String?

  var isPassed: Bool {
    passed == true || status?.lowercased() == "pass" || status?.lowercased() == "passed"
  }

  init(passed: Bool? = nil, status: String? = nil, summary: String? = nil) {
    self.passed = passed
    self.status = status
    self.summary = summary
  }
}

struct BoardProposalBuild: Codable, Hashable {
  let status: String?
  let romSha256: String?
  let commit: String?

  enum CodingKeys: String, CodingKey {
    case status, commit
    case romSha256 = "rom_sha256"
  }

  init(status: String? = nil, romSha256: String? = nil, commit: String? = nil) {
    self.status = status
    self.romSha256 = romSha256
    self.commit = commit
  }
}

struct BoardProposalStoryBeat: Codable, Hashable {
  let speaker: String
  let messageId: String
  let room: String
  let lines: [String]
  let text: String

  var threeLines: [String] {
    let raw = !lines.isEmpty ? lines : text.components(separatedBy: .newlines)
    return [
      raw.count > 0 ? raw[0] : "",
      raw.count > 1 ? raw[1] : "",
      raw.count > 2 ? raw[2] : "",
    ]
  }

  enum CodingKeys: String, CodingKey {
    case speaker, room, lines, text
    case messageId = "message_id"
  }

  init(
    speaker: String = "",
    messageId: String = "",
    room: String = "",
    lines: [String] = [],
    text: String = ""
  ) {
    self.speaker = speaker
    self.messageId = messageId
    self.room = room
    self.lines = lines
    self.text = text
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    speaker = (try? c.decodeIfPresent(String.self, forKey: .speaker)) ?? ""
    if let msgStr = try? c.decodeIfPresent(String.self, forKey: .messageId) {
      messageId = msgStr
    } else if let msgInt = try? c.decodeIfPresent(Int.self, forKey: .messageId) {
      messageId = String(format: "0x%03X", msgInt)
    } else {
      messageId = ""
    }
    if let roomStr = try? c.decodeIfPresent(String.self, forKey: .room) {
      room = roomStr
    } else if let roomInt = try? c.decodeIfPresent(Int.self, forKey: .room) {
      room = String(format: "0x%03X", roomInt)
    } else {
      room = ""
    }
    lines = (try? c.decodeIfPresent([String].self, forKey: .lines)) ?? []
    text = (try? c.decodeIfPresent(String.self, forKey: .text)) ?? ""
  }
}

struct BoardProposalPlaytest: Codable, Hashable {
  let rom: String
  let state: String
  let instance: String

  init(rom: String = "", state: String = "", instance: String = "") {
    self.rom = rom
    self.state = state
    self.instance = instance
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    rom = (try? c.decodeIfPresent(String.self, forKey: .rom)) ?? ""
    state = (try? c.decodeIfPresent(String.self, forKey: .state)) ?? ""
    instance = (try? c.decodeIfPresent(String.self, forKey: .instance)) ?? ""
  }
}

struct BoardProposalVariant: Identifiable, Codable, Hashable {
  let id: String
  let label: String
  let caption: String
  let image: String

  private enum FlexibleKeys: String, CodingKey {
    case id, name, label, title, caption, summary, image, thumb, full, url
  }

  init(id: String, label: String = "", caption: String = "", image: String = "") {
    self.id = id
    self.label = label.isEmpty ? id : label
    self.caption = caption
    self.image = image
  }

  init(from decoder: Decoder) throws {
    if let single = try? decoder.singleValueContainer(),
       let str = try? single.decode(String.self) {
      id = str
      label = str
      caption = ""
      image = ""
      return
    }
    let c = try decoder.container(keyedBy: FlexibleKeys.self)
    let rawId = c.firstNonEmptyString(for: [.id, .name, .label, .title])
    let finalId = rawId.isEmpty ? UUID().uuidString : rawId
    let rawLabel = c.firstNonEmptyString(for: [.label, .title, .name])
    id = finalId
    label = rawLabel.isEmpty ? finalId : rawLabel
    caption = c.firstNonEmptyString(for: [.caption, .summary])
    image = c.firstNonEmptyString(for: [.image, .full, .thumb, .url])
  }

  func encode(to encoder: Encoder) throws {
    var c = encoder.container(keyedBy: FlexibleKeys.self)
    try c.encode(id, forKey: .id)
    try c.encode(label, forKey: .label)
    try c.encode(caption, forKey: .caption)
    try c.encode(image, forKey: .image)
  }
}

struct BoardProposalVerdictRecord: Codable, Hashable {
  let decision: String
  let comment: String
  let tags: [String]
  let at: String
  let storyLines: [String]?
  let selectedVariant: String?

  enum CodingKeys: String, CodingKey {
    case decision, comment, tags, at
    case storyLines = "story_lines"
    case selectedVariant = "selected_variant"
  }

  init(
    decision: String = "",
    comment: String = "",
    tags: [String] = [],
    at: String = "",
    storyLines: [String]? = nil,
    selectedVariant: String? = nil
  ) {
    self.decision = decision
    self.comment = comment
    self.tags = tags
    self.at = at
    self.storyLines = storyLines
    self.selectedVariant = selectedVariant
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    decision = (try? c.decodeIfPresent(String.self, forKey: .decision)) ?? ""
    comment = (try? c.decodeIfPresent(String.self, forKey: .comment)) ?? ""
    tags = (try? c.decodeIfPresent([String].self, forKey: .tags)) ?? []
    at = (try? c.decodeIfPresent(String.self, forKey: .at)) ?? ""
    storyLines = try? c.decodeIfPresent([String].self, forKey: .storyLines)
    selectedVariant = try? c.decodeIfPresent(String.self, forKey: .selectedVariant)
  }
}

struct BoardProposalEntry: Identifiable, Codable, Hashable {
  let id: String
  let kind: String
  let title: String
  let summary: String
  let state: String
  let author: String
  let branch: String
  let target: String
  let revision: Int
  let revisionSha256: String
  let baselineSha256: String
  let candidateSha256: String
  let sameBaseCand: Bool
  let staleVsLive: Bool
  let previews: [BoardProposalPreview]
  let viewerKind: String
  let variants: [BoardProposalVariant]
  let verification: BoardProposalVerification?
  let build: BoardProposalBuild?
  let reviewBoardId: String
  let dependsOn: [String]
  let playtest: BoardProposalPlaytest?
  let storyBeat: BoardProposalStoryBeat?
  let verdict: BoardProposalVerdictRecord?

  enum CodingKeys: String, CodingKey {
    case id, kind, title, summary, state, author, branch, target, revision
    case previews, variants, verification, build, playtest, verdict
    case revisionSha256 = "revision_sha256"
    case baselineSha256 = "baseline_sha256"
    case candidateSha256 = "candidate_sha256"
    case sameBaseCand = "same_base_cand"
    case staleVsLive = "stale_vs_live"
    case viewerKind = "viewer_kind"
    case reviewBoardId = "review_board_id"
    case dependsOn = "depends_on"
    case storyBeat = "story_beat"
  }

  init(
    id: String,
    kind: String = "",
    title: String = "",
    summary: String = "",
    state: String = "queued",
    author: String = "",
    branch: String = "",
    target: String = "",
    revision: Int = 1,
    revisionSha256: String = "",
    baselineSha256: String = "",
    candidateSha256: String = "",
    sameBaseCand: Bool = false,
    staleVsLive: Bool = false,
    previews: [BoardProposalPreview] = [],
    viewerKind: String = "",
    variants: [BoardProposalVariant] = [],
    verification: BoardProposalVerification? = nil,
    build: BoardProposalBuild? = nil,
    reviewBoardId: String = "",
    dependsOn: [String] = [],
    playtest: BoardProposalPlaytest? = nil,
    storyBeat: BoardProposalStoryBeat? = nil,
    verdict: BoardProposalVerdictRecord? = nil
  ) {
    self.id = id
    self.kind = kind
    self.title = title
    self.summary = summary
    self.state = state
    self.author = author
    self.branch = branch
    self.target = target
    self.revision = revision
    self.revisionSha256 = revisionSha256
    self.baselineSha256 = baselineSha256
    self.candidateSha256 = candidateSha256
    self.sameBaseCand = sameBaseCand
    self.staleVsLive = staleVsLive
    self.previews = previews
    self.viewerKind = viewerKind
    self.variants = variants
    self.verification = verification
    self.build = build
    self.reviewBoardId = reviewBoardId
    self.dependsOn = dependsOn
    self.playtest = playtest
    self.storyBeat = storyBeat
    self.verdict = verdict
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    id = try c.decode(String.self, forKey: .id)
    kind = (try? c.decodeIfPresent(String.self, forKey: .kind)) ?? ""
    title = (try? c.decodeIfPresent(String.self, forKey: .title)) ?? id
    summary = (try? c.decodeIfPresent(String.self, forKey: .summary)) ?? ""
    state = (try? c.decodeIfPresent(String.self, forKey: .state)) ?? "queued"
    author = (try? c.decodeIfPresent(String.self, forKey: .author)) ?? ""
    branch = (try? c.decodeIfPresent(String.self, forKey: .branch)) ?? ""
    if let targetStr = try? c.decodeIfPresent(String.self, forKey: .target) {
      target = targetStr
    } else {
      target = ""
    }
    revision = (try? c.decodeIfPresent(Int.self, forKey: .revision)) ?? 1
    revisionSha256 = (try? c.decodeIfPresent(String.self, forKey: .revisionSha256)) ?? ""
    baselineSha256 = (try? c.decodeIfPresent(String.self, forKey: .baselineSha256)) ?? ""
    candidateSha256 = (try? c.decodeIfPresent(String.self, forKey: .candidateSha256)) ?? ""
    sameBaseCand = (try? c.decodeIfPresent(Bool.self, forKey: .sameBaseCand)) ?? false
    staleVsLive = (try? c.decodeIfPresent(Bool.self, forKey: .staleVsLive)) ?? false
    previews = (try? c.decodeIfPresent([BoardProposalPreview].self, forKey: .previews)) ?? []
    viewerKind = (try? c.decodeIfPresent(String.self, forKey: .viewerKind)) ?? ""
    variants = (try? c.decodeIfPresent([BoardProposalVariant].self, forKey: .variants)) ?? []
    verification = try? c.decodeIfPresent(BoardProposalVerification.self, forKey: .verification)
    build = try? c.decodeIfPresent(BoardProposalBuild.self, forKey: .build)
    reviewBoardId = (try? c.decodeIfPresent(String.self, forKey: .reviewBoardId)) ?? ""
    dependsOn = (try? c.decodeIfPresent([String].self, forKey: .dependsOn)) ?? []
    playtest = try? c.decodeIfPresent(BoardProposalPlaytest.self, forKey: .playtest)
    storyBeat = try? c.decodeIfPresent(BoardProposalStoryBeat.self, forKey: .storyBeat)
    verdict = try? c.decodeIfPresent(BoardProposalVerdictRecord.self, forKey: .verdict)
  }
}

struct BoardProposalListResponse: Codable, Equatable {
  let entries: [BoardProposalEntry]
  let total: Int
  let waiting: Int
  let liveRomSha256: String
  let liveRomSha1: String

  enum CodingKeys: String, CodingKey {
    case entries, total, waiting
    case liveRomSha256 = "live_rom_sha256"
    case liveRomSha1 = "live_rom_sha1"
  }

  init(
    entries: [BoardProposalEntry] = [],
    total: Int = 0,
    waiting: Int = 0,
    liveRomSha256: String = "",
    liveRomSha1: String = ""
  ) {
    self.entries = entries
    self.total = total
    self.waiting = waiting
    self.liveRomSha256 = liveRomSha256
    self.liveRomSha1 = liveRomSha1
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    entries = (try? c.decodeIfPresent([BoardProposalEntry].self, forKey: .entries)) ?? []
    total = (try? c.decodeIfPresent(Int.self, forKey: .total)) ?? entries.count
    waiting = (try? c.decodeIfPresent(Int.self, forKey: .waiting)) ?? 0
    liveRomSha256 = (try? c.decodeIfPresent(String.self, forKey: .liveRomSha256)) ?? ""
    liveRomSha1 = (try? c.decodeIfPresent(String.self, forKey: .liveRomSha1)) ?? ""
  }
}

struct BoardProposalVerdictRequest: Codable, Equatable {
  let decision: String
  let comment: String
  let tags: [String]
  let selectedVariant: String?
  let storyLines: [String]?

  enum CodingKeys: String, CodingKey {
    case decision, comment, tags
    case selectedVariant = "selected_variant"
    case storyLines = "story_lines"
  }

  init(
    decision: String,
    comment: String = "",
    tags: [String] = [],
    selectedVariant: String? = nil,
    storyLines: [String]? = nil
  ) {
    self.decision = decision
    self.comment = comment
    self.tags = tags
    self.selectedVariant = selectedVariant
    self.storyLines = storyLines
  }
}

struct BoardProposalVerdictResponse: Codable, Equatable {
  let ok: Bool
  let state: String
  let summary: String
  let verdict: BoardProposalVerdictRecord?

  init(
    ok: Bool = true,
    state: String = "",
    summary: String = "",
    verdict: BoardProposalVerdictRecord? = nil
  ) {
    self.ok = ok
    self.state = state
    self.summary = summary
    self.verdict = verdict
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    ok = (try? c.decodeIfPresent(Bool.self, forKey: .ok)) ?? true
    state = (try? c.decodeIfPresent(String.self, forKey: .state)) ?? ""
    summary = (try? c.decodeIfPresent(String.self, forKey: .summary)) ?? ""
    verdict = try? c.decodeIfPresent(BoardProposalVerdictRecord.self, forKey: .verdict)
  }
}

struct BoardProposalPlaytestResponse: Codable, Equatable {
  let ok: Bool
  let launched: Bool
  let pid: Int?
  let instance: String
  let rom: String
  let target: String
  let error: String

  init(
    ok: Bool = true,
    launched: Bool = true,
    pid: Int? = nil,
    instance: String = "",
    rom: String = "",
    target: String = "mac",
    error: String = ""
  ) {
    self.ok = ok
    self.launched = launched
    self.pid = pid
    self.instance = instance
    self.rom = rom
    self.target = target
    self.error = error
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    ok = (try? c.decodeIfPresent(Bool.self, forKey: .ok)) ?? false
    launched = (try? c.decodeIfPresent(Bool.self, forKey: .launched)) ?? false
    pid = try? c.decodeIfPresent(Int.self, forKey: .pid)
    instance = (try? c.decodeIfPresent(String.self, forKey: .instance)) ?? ""
    rom = (try? c.decodeIfPresent(String.self, forKey: .rom)) ?? ""
    target = (try? c.decodeIfPresent(String.self, forKey: .target)) ?? "mac"
    error = (try? c.decodeIfPresent(String.self, forKey: .error)) ?? ""
  }
}

// MARK: - World Atlas (/atlas/index.json)

struct AtlasWorld: Identifiable, Codable, Hashable {
  let id: String
  let label: String
  let first: String

  init(id: String, label: String = "", first: String = "") {
    self.id = id
    self.label = label.isEmpty ? id : label
    self.first = first
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    id = try c.decode(String.self, forKey: .id)
    label = (try? c.decodeIfPresent(String.self, forKey: .label)) ?? id
    first = (try? c.decodeIfPresent(String.self, forKey: .first)) ?? ""
  }
}

struct AtlasArea: Identifiable, Codable, Hashable {
  let id: String
  let world: String
  let size: String
  let col: Int
  let row: Int
  let w: Int
  let h: Int
  let img: String
  let sprites: Int
  let entrances: Int
  let holes: Int

  var mapId: Int? { Int(id, radix: 16) }
  var imageRelativePath: String { img.isEmpty ? "" : "/atlas/\(img)" }
  var displayId: String { "$\(id.uppercased())" }

  init(
    id: String,
    world: String = "",
    size: String = "",
    col: Int = 0,
    row: Int = 0,
    w: Int = 1,
    h: Int = 1,
    img: String = "",
    sprites: Int = 0,
    entrances: Int = 0,
    holes: Int = 0
  ) {
    self.id = id
    self.world = world
    self.size = size
    self.col = col
    self.row = row
    self.w = w
    self.h = h
    self.img = img
    self.sprites = sprites
    self.entrances = entrances
    self.holes = holes
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    id = try c.decode(String.self, forKey: .id)
    world = (try? c.decodeIfPresent(String.self, forKey: .world)) ?? ""
    size = (try? c.decodeIfPresent(String.self, forKey: .size)) ?? ""
    col = (try? c.decodeIfPresent(Int.self, forKey: .col)) ?? 0
    row = (try? c.decodeIfPresent(Int.self, forKey: .row)) ?? 0
    w = (try? c.decodeIfPresent(Int.self, forKey: .w)) ?? 1
    h = (try? c.decodeIfPresent(Int.self, forKey: .h)) ?? 1
    img = (try? c.decodeIfPresent(String.self, forKey: .img)) ?? ""
    sprites = (try? c.decodeIfPresent(Int.self, forKey: .sprites)) ?? 0
    entrances = (try? c.decodeIfPresent(Int.self, forKey: .entrances)) ?? 0
    holes = (try? c.decodeIfPresent(Int.self, forKey: .holes)) ?? 0
  }
}

struct AtlasRoom: Identifiable, Codable, Hashable {
  let id: String
  let label: String
  let dungeon: String
  let img: String
  let imgRom: String
  let gfx: String
  let err: String

  var roomId: Int? { Int(id, radix: 16) }
  var imageRelativePath: String { img.isEmpty ? "" : "/atlas/\(img)" }
  var romImageRelativePath: String { imgRom.isEmpty ? "" : "/atlas/\(imgRom)" }
  var displayId: String { "$\(id.uppercased())" }

  enum CodingKeys: String, CodingKey {
    case id, label, dungeon, img, gfx, err
    case imgRom = "img_rom"
  }

  init(
    id: String,
    label: String = "",
    dungeon: String = "",
    img: String = "",
    imgRom: String = "",
    gfx: String = "",
    err: String = ""
  ) {
    self.id = id
    self.label = label.isEmpty ? "Room $\(id.uppercased())" : label
    self.dungeon = dungeon
    self.img = img
    self.imgRom = imgRom
    self.gfx = gfx
    self.err = err
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    id = try c.decode(String.self, forKey: .id)
    let rawLabel = (try? c.decodeIfPresent(String.self, forKey: .label)) ?? ""
    label = rawLabel.isEmpty ? "Room $\(id.uppercased())" : rawLabel
    dungeon = (try? c.decodeIfPresent(String.self, forKey: .dungeon)) ?? ""
    img = (try? c.decodeIfPresent(String.self, forKey: .img)) ?? ""
    imgRom = (try? c.decodeIfPresent(String.self, forKey: .imgRom)) ?? ""
    gfx = (try? c.decodeIfPresent(String.self, forKey: .gfx)) ?? ""
    err = (try? c.decodeIfPresent(String.self, forKey: .err)) ?? ""
  }
}

struct AtlasIndexResponse: Codable, Equatable {
  let built: String
  let romSha1: String
  let worlds: [AtlasWorld]
  let areas: [AtlasArea]
  let rooms: [AtlasRoom]

  enum CodingKeys: String, CodingKey {
    case built, worlds, areas, rooms
    case romSha1 = "rom_sha1"
  }

  init(
    built: String = "",
    romSha1: String = "",
    worlds: [AtlasWorld] = [],
    areas: [AtlasArea] = [],
    rooms: [AtlasRoom] = []
  ) {
    self.built = built
    self.romSha1 = romSha1
    self.worlds = worlds
    self.areas = areas
    self.rooms = rooms
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    built = (try? c.decodeIfPresent(String.self, forKey: .built)) ?? ""
    romSha1 = (try? c.decodeIfPresent(String.self, forKey: .romSha1)) ?? ""
    worlds = (try? c.decodeIfPresent([AtlasWorld].self, forKey: .worlds)) ?? []
    areas = (try? c.decodeIfPresent([AtlasArea].self, forKey: .areas)) ?? []
    rooms = (try? c.decodeIfPresent([AtlasRoom].self, forKey: .rooms)) ?? []
  }
}

// MARK: - Showcase Gallery (/api/showcase)

struct ShowcaseEntry: Identifiable, Codable, Hashable {
  let id: String
  let caption: String
  let context: String
  let collection: String
  let agent: String
  let credit: String
  let source: String
  let imageCount: Int
  let stamp: Int64

  var thumbPath: String { "/showcase/thumb/\(id)" }
  var fullPath: String { "/showcase/image/\(id)" }
  var displayTitle: String { caption.isEmpty ? id : caption }

  enum CodingKeys: String, CodingKey {
    case id, caption, context, collection, agent, credit, source, stamp
    case imageCount = "image_count"
  }

  init(
    id: String,
    caption: String = "",
    context: String = "",
    collection: String = "",
    agent: String = "",
    credit: String = "",
    source: String = "",
    imageCount: Int = 1,
    stamp: Int64 = 0
  ) {
    self.id = id
    self.caption = caption
    self.context = context
    self.collection = collection
    self.agent = agent
    self.credit = credit
    self.source = source
    self.imageCount = imageCount
    self.stamp = stamp
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    id = try c.decode(String.self, forKey: .id)
    caption = (try? c.decodeIfPresent(String.self, forKey: .caption)) ?? ""
    context = (try? c.decodeIfPresent(String.self, forKey: .context)) ?? ""
    collection = (try? c.decodeIfPresent(String.self, forKey: .collection)) ?? ""
    agent = (try? c.decodeIfPresent(String.self, forKey: .agent)) ?? ""
    credit = (try? c.decodeIfPresent(String.self, forKey: .credit)) ?? ""
    source = (try? c.decodeIfPresent(String.self, forKey: .source)) ?? ""
    imageCount = (try? c.decodeIfPresent(Int.self, forKey: .imageCount)) ?? 1
    stamp = (try? c.decodeIfPresent(Int64.self, forKey: .stamp)) ?? 0
  }
}

struct ShowcaseResponse: Codable, Equatable {
  let entries: [ShowcaseEntry]
  let total: Int
  let imageTotal: Int
  let agents: [String]
  let page: Int

  enum CodingKeys: String, CodingKey {
    case entries, total, agents, page
    case imageTotal = "image_total"
  }

  init(
    entries: [ShowcaseEntry] = [],
    total: Int = 0,
    imageTotal: Int = 0,
    agents: [String] = [],
    page: Int = 0
  ) {
    self.entries = entries
    self.total = total
    self.imageTotal = imageTotal
    self.agents = agents
    self.page = page
  }

  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    entries = (try? c.decodeIfPresent([ShowcaseEntry].self, forKey: .entries)) ?? []
    total = (try? c.decodeIfPresent(Int.self, forKey: .total)) ?? entries.count
    imageTotal = (try? c.decodeIfPresent(Int.self, forKey: .imageTotal)) ?? entries.count
    agents = (try? c.decodeIfPresent([String].self, forKey: .agents)) ?? []
    page = (try? c.decodeIfPresent(Int.self, forKey: .page)) ?? 0
  }
}
