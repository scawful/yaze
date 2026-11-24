import Foundation

enum ProposalKind: Hashable, Codable {
  case workbench
  case dungeon
  case overworld
  case actor
  case privateRom
  case unknown(String)

  init(rawValue: String) {
    switch rawValue {
    case "workbench": self = .workbench
    case "dungeon": self = .dungeon
    case "overworld": self = .overworld
    case "actor": self = .actor
    case "private_rom": self = .privateRom
    default: self = .unknown(rawValue)
    }
  }

  var rawValue: String {
    switch self {
    case .workbench: return "workbench"
    case .dungeon: return "dungeon"
    case .overworld: return "overworld"
    case .actor: return "actor"
    case .privateRom: return "private_rom"
    case .unknown(let value): return value
    }
  }

  var displayName: String {
    switch self {
    case .workbench: return "Workbench"
    case .dungeon: return "Dungeon"
    case .overworld: return "Overworld"
    case .actor: return "Actor"
    case .privateRom: return "Private ROM"
    case .unknown(let value): return value.capitalized
    }
  }

  var systemImage: String {
    switch self {
    case .workbench: return "hammer"
    case .dungeon: return "square.grid.3x3"
    case .overworld: return "map"
    case .actor: return "figure.walk"
    case .privateRom: return "cpu"
    case .unknown: return "doc"
    }
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.singleValueContainer()
    self.init(rawValue: try container.decode(String.self))
  }

  func encode(to encoder: Encoder) throws {
    var container = encoder.singleValueContainer()
    try container.encode(rawValue)
  }

  static var knownCases: [ProposalKind] {
    [.workbench, .dungeon, .overworld, .actor, .privateRom]
  }
}

enum ProposalQueueState: String, Codable, CaseIterable, Hashable {
  case queued
  case inReview = "in_review"
  case later
  case applied
  case dismissed
  case landed

  var displayName: String {
    switch self {
    case .queued: return "Queued"
    case .inReview: return "In Review"
    case .later: return "Later"
    case .applied: return "Applied"
    case .dismissed: return "Dismissed"
    case .landed: return "Landed"
    }
  }

  var isWaiting: Bool {
    self == .queued || self == .inReview
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.singleValueContainer()
    let raw = (try? container.decode(String.self)) ?? "queued"
    self = ProposalQueueState(rawValue: raw) ?? .queued
  }
}

enum ProposalVerdict: String, Codable, CaseIterable, Hashable {
  case approved
  case needsChanges = "needs_changes"
  case none

  var displayName: String {
    switch self {
    case .approved: return "Approved"
    case .needsChanges: return "Needs Changes"
    case .none: return "Pending"
    }
  }
}

enum ProposalDecision: String, Codable, CaseIterable, Hashable {
  case approve
  case needsChanges = "needs_changes"
  case comment

  var displayName: String {
    switch self {
    case .approve: return "Approve"
    case .needsChanges: return "Needs Changes"
    case .comment: return "Comment"
    }
  }
}

struct ProposalSummary: Identifiable, Codable, Hashable {
  let id: String
  let kind: String
  let title: String
  let summary: String
  let author: String
  let branch: String
  let target: String
  let schema: String
  var state: ProposalQueueState
  let revision: Int
  let revisionSha256: String
  let offeredAt: String
  let updatedAt: String
  let previewCount: Int
  var verdict: ProposalVerdict
  var commentCount: Int
  let viewerKind: String?
  let reviewBoardId: String?
  let liveBaseSha256: String?
  let dependsOn: [String]?

  var compositeID: String { "\(kind):\(id)" }
  var proposalKind: ProposalKind { ProposalKind(rawValue: kind) }
  var displayTitle: String { title.isEmpty ? id : title }

  enum CodingKeys: String, CodingKey {
    case id, kind, title, summary, author, branch, target, schema, state, revision, verdict
    case revisionSha256 = "revision_sha256"
    case offeredAt = "offered_at"
    case updatedAt = "updated_at"
    case previewCount = "preview_count"
    case commentCount = "comment_count"
    case viewerKind = "viewer_kind"
    case reviewBoardId = "review_board_id"
    case liveBaseSha256 = "live_base_sha256"
    case dependsOn = "depends_on"
  }

  init(
    id: String,
    kind: String,
    title: String,
    summary: String = "",
    author: String = "",
    branch: String = "",
    target: String = "",
    schema: String = "",
    state: ProposalQueueState = .queued,
    revision: Int = 1,
    revisionSha256: String = "",
    offeredAt: String = "",
    updatedAt: String = "",
    previewCount: Int = 0,
    verdict: ProposalVerdict = .none,
    commentCount: Int = 0,
    viewerKind: String? = nil,
    reviewBoardId: String? = nil,
    liveBaseSha256: String? = nil,
    dependsOn: [String]? = nil
  ) {
    self.id = id
    self.kind = kind
    self.title = title
    self.summary = summary
    self.author = author
    self.branch = branch
    self.target = target
    self.schema = schema
    self.state = state
    self.revision = revision
    self.revisionSha256 = revisionSha256
    self.offeredAt = offeredAt
    self.updatedAt = updatedAt
    self.previewCount = previewCount
    self.verdict = verdict
    self.commentCount = commentCount
    self.viewerKind = viewerKind
    self.reviewBoardId = reviewBoardId
    self.liveBaseSha256 = liveBaseSha256
    self.dependsOn = dependsOn
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    id = try container.decode(String.self, forKey: .id)
    kind = try container.decode(String.self, forKey: .kind)
    title = try container.decodeIfPresent(String.self, forKey: .title) ?? ""
    summary = try container.decodeIfPresent(String.self, forKey: .summary) ?? ""
    author = try container.decodeIfPresent(String.self, forKey: .author) ?? ""
    branch = try container.decodeIfPresent(String.self, forKey: .branch) ?? ""
    target = try container.decodeIfPresent(String.self, forKey: .target) ?? ""
    schema = try container.decodeIfPresent(String.self, forKey: .schema) ?? ""
    state = try container.decodeIfPresent(ProposalQueueState.self, forKey: .state) ?? .queued
    revision = try container.decodeIfPresent(Int.self, forKey: .revision) ?? 1
    revisionSha256 = try container.decodeIfPresent(String.self, forKey: .revisionSha256) ?? ""
    offeredAt = try container.decodeIfPresent(String.self, forKey: .offeredAt) ?? ""
    updatedAt = try container.decodeIfPresent(String.self, forKey: .updatedAt) ?? ""
    previewCount = try container.decodeIfPresent(Int.self, forKey: .previewCount) ?? 0
    verdict = try container.decodeIfPresent(ProposalVerdict.self, forKey: .verdict) ?? .none
    commentCount = try container.decodeIfPresent(Int.self, forKey: .commentCount) ?? 0
    viewerKind = try container.decodeIfPresent(String.self, forKey: .viewerKind)
    reviewBoardId = try container.decodeIfPresent(String.self, forKey: .reviewBoardId)
    liveBaseSha256 = try container.decodeIfPresent(String.self, forKey: .liveBaseSha256)
    dependsOn = try container.decodeIfPresent([String].self, forKey: .dependsOn)
  }
}

struct ProposalListResponse: Codable, Equatable {
  let proposalsDir: String
  let totalCount: Int
  let waitingCount: Int
  let proposals: [ProposalSummary]

  enum CodingKeys: String, CodingKey {
    case proposalsDir = "proposals_dir"
    case totalCount = "total_count"
    case waitingCount = "waiting_count"
    case proposals
  }

  init(proposalsDir: String = "", totalCount: Int, waitingCount: Int, proposals: [ProposalSummary]) {
    self.proposalsDir = proposalsDir
    self.totalCount = totalCount
    self.waitingCount = waitingCount
    self.proposals = proposals
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    proposalsDir = try container.decodeIfPresent(String.self, forKey: .proposalsDir) ?? ""
    proposals = try container.decodeIfPresent([ProposalSummary].self, forKey: .proposals) ?? []
    totalCount = try container.decodeIfPresent(Int.self, forKey: .totalCount) ?? proposals.count
    waitingCount = try container.decodeIfPresent(Int.self, forKey: .waitingCount)
      ?? proposals.filter(\.state.isWaiting).count
  }
}

struct ProposalPreviewRef: Identifiable, Codable, Hashable {
  var id: Int { index }
  let index: Int
  let label: String
  let sha256: String
  let width: Int
  let height: Int
  let url: String

  init(index: Int, label: String, sha256: String = "", width: Int = 0, height: Int = 0, url: String = "") {
    self.index = index
    self.label = label
    self.sha256 = sha256
    self.width = width
    self.height = height
    self.url = url
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    index = try container.decode(Int.self, forKey: .index)
    label = try container.decodeIfPresent(String.self, forKey: .label) ?? ""
    sha256 = try container.decodeIfPresent(String.self, forKey: .sha256) ?? ""
    width = try container.decodeIfPresent(Int.self, forKey: .width) ?? 0
    height = try container.decodeIfPresent(Int.self, forKey: .height) ?? 0
    url = try container.decodeIfPresent(String.self, forKey: .url) ?? ""
  }
}

struct ProposalFeedbackEntry: Identifiable, Codable, Hashable {
  let id: String
  let at: String
  let author: String
  let decision: ProposalDecision
  let comment: String
  let revisionSha256: String
  let shapes: [CanvasShape]?

  enum CodingKeys: String, CodingKey {
    case id, at, author, decision, comment, shapes
    case revisionSha256 = "revision_sha256"
  }

  init(
    id: String,
    at: String,
    author: String,
    decision: ProposalDecision,
    comment: String,
    revisionSha256: String,
    shapes: [CanvasShape]? = nil
  ) {
    self.id = id
    self.at = at
    self.author = author
    self.decision = decision
    self.comment = comment
    self.revisionSha256 = revisionSha256
    self.shapes = shapes
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    id = try container.decodeIfPresent(String.self, forKey: .id) ?? UUID().uuidString
    at = try container.decodeIfPresent(String.self, forKey: .at) ?? ""
    author = try container.decodeIfPresent(String.self, forKey: .author) ?? ""
    decision = try container.decodeIfPresent(ProposalDecision.self, forKey: .decision) ?? .comment
    comment = try container.decodeIfPresent(String.self, forKey: .comment) ?? ""
    revisionSha256 = try container.decodeIfPresent(String.self, forKey: .revisionSha256) ?? ""
    shapes = try container.decodeIfPresent([CanvasShape].self, forKey: .shapes)
  }
}

struct ProposalDetail: Identifiable, Codable, Hashable {
  let id: String
  let kind: String
  let title: String
  let summary: String
  let author: String
  let branch: String
  let target: String
  let schema: String
  var state: ProposalQueueState
  let revision: Int
  let revisionSha256: String
  let offeredAt: String
  let updatedAt: String
  let previewCount: Int
  var verdict: ProposalVerdict
  var commentCount: Int
  let previews: [ProposalPreviewRef]
  var feedback: [ProposalFeedbackEntry]
  let viewerKind: String?
  let reviewBoardId: String?
  let liveBaseSha256: String?
  let dependsOn: [String]?

  var proposalKind: ProposalKind { ProposalKind(rawValue: kind) }
  var displayTitle: String { title.isEmpty ? id : title }

  var asSummary: ProposalSummary {
    ProposalSummary(
      id: id,
      kind: kind,
      title: title,
      summary: summary,
      author: author,
      branch: branch,
      target: target,
      schema: schema,
      state: state,
      revision: revision,
      revisionSha256: revisionSha256,
      offeredAt: offeredAt,
      updatedAt: updatedAt,
      previewCount: max(previewCount, previews.count),
      verdict: verdict,
      commentCount: max(commentCount, feedback.count),
      viewerKind: viewerKind,
      reviewBoardId: reviewBoardId,
      liveBaseSha256: liveBaseSha256,
      dependsOn: dependsOn
    )
  }

  enum CodingKeys: String, CodingKey {
    case id, kind, title, summary, author, branch, target, schema, state, revision, verdict
    case revisionSha256 = "revision_sha256"
    case offeredAt = "offered_at"
    case updatedAt = "updated_at"
    case previewCount = "preview_count"
    case commentCount = "comment_count"
    case previews, feedback
    case viewerKind = "viewer_kind"
    case reviewBoardId = "review_board_id"
    case liveBaseSha256 = "live_base_sha256"
    case dependsOn = "depends_on"
  }

  init(
    id: String,
    kind: String,
    title: String,
    summary: String = "",
    author: String = "",
    branch: String = "",
    target: String = "",
    schema: String = "",
    state: ProposalQueueState = .queued,
    revision: Int = 1,
    revisionSha256: String = "",
    offeredAt: String = "",
    updatedAt: String = "",
    previewCount: Int = 0,
    verdict: ProposalVerdict = .none,
    commentCount: Int = 0,
    previews: [ProposalPreviewRef] = [],
    feedback: [ProposalFeedbackEntry] = [],
    viewerKind: String? = nil,
    reviewBoardId: String? = nil,
    liveBaseSha256: String? = nil,
    dependsOn: [String]? = nil
  ) {
    self.id = id
    self.kind = kind
    self.title = title
    self.summary = summary
    self.author = author
    self.branch = branch
    self.target = target
    self.schema = schema
    self.state = state
    self.revision = revision
    self.revisionSha256 = revisionSha256
    self.offeredAt = offeredAt
    self.updatedAt = updatedAt
    self.previewCount = previewCount
    self.verdict = verdict
    self.commentCount = commentCount
    self.previews = previews
    self.feedback = feedback
    self.viewerKind = viewerKind
    self.reviewBoardId = reviewBoardId
    self.liveBaseSha256 = liveBaseSha256
    self.dependsOn = dependsOn
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    id = try container.decode(String.self, forKey: .id)
    kind = try container.decode(String.self, forKey: .kind)
    title = try container.decodeIfPresent(String.self, forKey: .title) ?? ""
    summary = try container.decodeIfPresent(String.self, forKey: .summary) ?? ""
    author = try container.decodeIfPresent(String.self, forKey: .author) ?? ""
    branch = try container.decodeIfPresent(String.self, forKey: .branch) ?? ""
    target = try container.decodeIfPresent(String.self, forKey: .target) ?? ""
    schema = try container.decodeIfPresent(String.self, forKey: .schema) ?? ""
    state = try container.decodeIfPresent(ProposalQueueState.self, forKey: .state) ?? .queued
    revision = try container.decodeIfPresent(Int.self, forKey: .revision) ?? 1
    revisionSha256 = try container.decodeIfPresent(String.self, forKey: .revisionSha256) ?? ""
    offeredAt = try container.decodeIfPresent(String.self, forKey: .offeredAt) ?? ""
    updatedAt = try container.decodeIfPresent(String.self, forKey: .updatedAt) ?? ""
    previews = try container.decodeIfPresent([ProposalPreviewRef].self, forKey: .previews) ?? []
    feedback = try container.decodeIfPresent([ProposalFeedbackEntry].self, forKey: .feedback) ?? []
    previewCount = try container.decodeIfPresent(Int.self, forKey: .previewCount) ?? previews.count
    verdict = try container.decodeIfPresent(ProposalVerdict.self, forKey: .verdict) ?? .none
    commentCount = try container.decodeIfPresent(Int.self, forKey: .commentCount) ?? feedback.count
    viewerKind = try container.decodeIfPresent(String.self, forKey: .viewerKind)
    reviewBoardId = try container.decodeIfPresent(String.self, forKey: .reviewBoardId)
    liveBaseSha256 = try container.decodeIfPresent(String.self, forKey: .liveBaseSha256)
    dependsOn = try container.decodeIfPresent([String].self, forKey: .dependsOn)
  }
}

struct ProposalStateUpdateRequest: Codable, Equatable {
  let state: ProposalQueueState
  let expectedRevisionSha256: String

  enum CodingKeys: String, CodingKey {
    case state
    case expectedRevisionSha256 = "expected_revision_sha256"
  }
}

struct ProposalFeedbackRequest: Codable, Equatable {
  let decision: ProposalDecision
  let author: String
  let comment: String
  let revisionSha256: String
  let shapes: [CanvasShape]

  enum CodingKeys: String, CodingKey {
    case decision, author, comment, shapes
    case revisionSha256 = "revision_sha256"
  }
}

enum ProposalPreviewPairDetector {
  static func defaultComparisonIndices(in previews: [ProposalPreviewRef]) -> (before: Int, after: Int)? {
    guard previews.count >= 2 else { return nil }
    let indexed = previews.map { ($0.index, $0.label.lowercased()) }
    if let before = indexed.first(where: { $0.1.contains("before") || $0.1.contains("baseline") }),
       let after = indexed.first(where: { $0.1.contains("after") || $0.1.contains("candidate") || $0.1.contains("proposed") }),
       before.0 != after.0 {
      return (before.0, after.0)
    }
    return (previews[0].index, previews[1].index)
  }
}
