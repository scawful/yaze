import Foundation
import CoreGraphics

enum CanvasTargetKind: String, Codable, CaseIterable, Hashable {
  case room
  case map
  case sheet

  var displayName: String {
    switch self {
    case .room: return "Room"
    case .map: return "Map"
    case .sheet: return "Sheet"
    }
  }

  var maxId: Int {
    switch self {
    case .room: return CanvasTarget.maxRoomId
    case .map: return CanvasTarget.maxMapId
    case .sheet: return CanvasTarget.maxSheetId
    }
  }

  var unitLabel: String {
    switch self {
    case .room: return "8px tiles (0..64)"
    case .map: return "map px (0..512)"
    case .sheet: return "sheet px"
    }
  }
}

struct CanvasTarget: Hashable, Codable, Comparable {
  static let maxRoomId = 0x1FF
  static let maxMapId = 0xBF
  static let maxSheetId = 0xFFFF

  let kind: CanvasTargetKind
  let id: Int

  init(kind: CanvasTargetKind, id: Int) {
    self.kind = kind
    self.id = id
  }

  init?(parsing text: String) {
    let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
    let parts = trimmed.split(separator: ":", maxSplits: 1, omittingEmptySubsequences: false)
    guard parts.count == 2,
          let kind = CanvasTargetKind(rawValue: String(parts[0]).lowercased()) else {
      return nil
    }
    let idText = String(parts[1]).trimmingCharacters(in: .whitespacesAndNewlines)
    let parsedId: Int?
    if idText.lowercased().hasPrefix("0x") {
      parsedId = Int(idText.dropFirst(2), radix: 16)
    } else if idText.hasPrefix("$") {
      parsedId = Int(idText.dropFirst(1), radix: 16)
    } else {
      parsedId = Int(idText, radix: 10)
    }
    guard let value = parsedId, (0...kind.maxId).contains(value) else {
      return nil
    }
    self.kind = kind
    self.id = value
  }

  var formatted: String {
    String(format: "%@:0x%02X", kind.rawValue, id)
  }

  var displayTitle: String {
    switch kind {
    case .room: return String(format: "Room 0x%03X", id)
    case .map: return String(format: "Map 0x%02X", id)
    case .sheet: return String(format: "Sheet 0x%02X", id)
    }
  }

  static func < (lhs: CanvasTarget, rhs: CanvasTarget) -> Bool {
    if lhs.kind != rhs.kind {
      return lhs.kind.rawValue < rhs.kind.rawValue
    }
    return lhs.id < rhs.id
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.singleValueContainer()
    let raw = try container.decode(String.self)
    guard let target = CanvasTarget(parsing: raw) else {
      throw DecodingError.dataCorruptedError(in: container, debugDescription: "Invalid target: \(raw)")
    }
    self = target
  }

  func encode(to encoder: Encoder) throws {
    var container = encoder.singleValueContainer()
    try container.encode(formatted)
  }
}

enum CanvasShapeType: String, Codable, CaseIterable, Hashable {
  case rect
  case path
  case marker
  case ellipse
  case arrow

  var displayName: String {
    switch self {
    case .rect: return "Box"
    case .path: return "Pencil"
    case .marker: return "Pin"
    case .ellipse: return "Ellipse"
    case .arrow: return "Arrow"
    }
  }

  var systemImage: String {
    switch self {
    case .rect: return "rectangle"
    case .path: return "pencil.tip"
    case .marker: return "mappin.and.ellipse"
    case .ellipse: return "circle"
    case .arrow: return "arrow.up.right"
    }
  }
}

/// Wire Contract v1 encodes points as 2-element arrays `[x, y]`.
struct CanvasPoint: Codable, Hashable {
  var x: Double
  var y: Double

  init(x: Double, y: Double) {
    self.x = x
    self.y = y
  }

  init(_ point: CGPoint) {
    self.x = Double(point.x)
    self.y = Double(point.y)
  }

  var cgPoint: CGPoint {
    CGPoint(x: x, y: y)
  }

  func distance(to other: CanvasPoint) -> Double {
    hypot(other.x - x, other.y - y)
  }

  init(from decoder: Decoder) throws {
    var container = try decoder.unkeyedContainer()
    x = try container.decode(Double.self)
    y = try container.decode(Double.self)
  }

  func encode(to encoder: Encoder) throws {
    var container = encoder.unkeyedContainer()
    try container.encode(x)
    try container.encode(y)
  }
}

struct CanvasShape: Codable, Hashable {
  let type: CanvasShapeType
  let points: [CanvasPoint]

  var isValidPointCount: Bool {
    switch type {
    case .marker: return points.count == 1
    case .rect, .ellipse, .arrow: return points.count == 2
    case .path: return points.count >= 2
    }
  }

  enum CodingKeys: String, CodingKey {
    case type, points
  }
}

enum CanvasAnnotationPriority: String, Codable, CaseIterable, Hashable {
  case note
  case bug
  case blocker

  var displayName: String {
    switch self {
    case .note: return "Note"
    case .bug: return "Bug"
    case .blocker: return "Blocker"
    }
  }

  var sortRank: Int {
    switch self {
    case .note: return 0
    case .bug: return 1
    case .blocker: return 2
    }
  }
}

enum CanvasAnnotationStatus: String, Codable, CaseIterable, Hashable {
  case open
  case addressed
  case closed

  var displayName: String {
    switch self {
    case .open: return "Open"
    case .addressed: return "Addressed"
    case .closed: return "Closed"
    }
  }
}

struct CanvasAnnotationReply: Codable, Hashable, Identifiable {
  var id: String { "\(createdAt)|\(author)|\(text)" }
  let author: String
  let createdAt: String
  let text: String
  let link: String?

  enum CodingKeys: String, CodingKey {
    case author
    case createdAt = "created_at"
    case text
    case link
  }

  init(author: String, createdAt: String = "", text: String, link: String? = nil) {
    self.author = author
    self.createdAt = createdAt
    self.text = text
    self.link = link
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    author = try container.decodeIfPresent(String.self, forKey: .author) ?? ""
    createdAt = try container.decodeIfPresent(String.self, forKey: .createdAt) ?? ""
    text = try container.decodeIfPresent(String.self, forKey: .text) ?? ""
    link = try container.decodeIfPresent(String.self, forKey: .link)
  }
}

struct CanvasAnnotation: Identifiable, Codable, Hashable {
  let id: String
  var target: String
  var status: CanvasAnnotationStatus
  var priority: CanvasAnnotationPriority
  var note: String
  var createdAt: String
  var romSha1: String?
  var category: String?
  var link: String?
  var shapes: [CanvasShape]
  var replies: [CanvasAnnotationReply]

  var parsedTarget: CanvasTarget? {
    CanvasTarget(parsing: target)
  }

  enum CodingKeys: String, CodingKey {
    case id, target, status, priority, note, category, link, shapes, replies
    case createdAt = "created_at"
    case romSha1 = "rom_sha1"
  }

  init(
    id: String,
    target: String,
    status: CanvasAnnotationStatus = .open,
    priority: CanvasAnnotationPriority = .note,
    note: String,
    createdAt: String = "",
    romSha1: String? = nil,
    category: String? = nil,
    link: String? = nil,
    shapes: [CanvasShape] = [],
    replies: [CanvasAnnotationReply] = []
  ) {
    self.id = id
    self.target = target
    self.status = status
    self.priority = priority
    self.note = note
    self.createdAt = createdAt
    self.romSha1 = romSha1
    self.category = category
    self.link = link
    self.shapes = shapes
    self.replies = replies
  }

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    id = try container.decode(String.self, forKey: .id)
    target = try container.decode(String.self, forKey: .target)
    status = try container.decodeIfPresent(CanvasAnnotationStatus.self, forKey: .status) ?? .open
    priority = try container.decodeIfPresent(CanvasAnnotationPriority.self, forKey: .priority) ?? .note
    note = try container.decodeIfPresent(String.self, forKey: .note) ?? ""
    createdAt = try container.decodeIfPresent(String.self, forKey: .createdAt) ?? ""
    romSha1 = try container.decodeIfPresent(String.self, forKey: .romSha1)
    category = try container.decodeIfPresent(String.self, forKey: .category)
    link = try container.decodeIfPresent(String.self, forKey: .link)
    shapes = try container.decodeIfPresent([CanvasShape].self, forKey: .shapes) ?? []
    replies = try container.decodeIfPresent([CanvasAnnotationReply].self, forKey: .replies) ?? []
  }
}

struct CanvasAnnotationListResponse: Codable, Equatable {
  let format: String?
  let version: Int?
  let annotations: [CanvasAnnotation]

  init(format: String? = "yaze-canvas-annotations", version: Int? = 1, annotations: [CanvasAnnotation]) {
    self.format = format
    self.version = version
    self.annotations = annotations
  }
}

struct CanvasAnnotationCreateRequest: Codable, Equatable {
  let target: String
  let priority: CanvasAnnotationPriority
  let note: String
  let shapes: [CanvasShape]
  let link: String?
  let category: String?

  init(
    target: String,
    priority: CanvasAnnotationPriority = .note,
    note: String,
    shapes: [CanvasShape] = [],
    link: String? = nil,
    category: String? = nil
  ) {
    self.target = target
    self.priority = priority
    self.note = note
    self.shapes = shapes
    self.link = link
    self.category = category
  }
}

struct CanvasAnnotationUpdateRequest: Codable, Equatable {
  let target: String?
  let status: CanvasAnnotationStatus?
  let priority: CanvasAnnotationPriority?
  let note: String?
  let shapes: [CanvasShape]?
  let link: String?
  let category: String?

  init(
    target: String? = nil,
    status: CanvasAnnotationStatus? = nil,
    priority: CanvasAnnotationPriority? = nil,
    note: String? = nil,
    shapes: [CanvasShape]? = nil,
    link: String? = nil,
    category: String? = nil
  ) {
    self.target = target
    self.status = status
    self.priority = priority
    self.note = note
    self.shapes = shapes
    self.link = link
    self.category = category
  }
}

struct CanvasAnnotationReplyRequest: Codable, Equatable {
  let author: String
  let text: String
  let status: CanvasAnnotationStatus?
  let link: String?

  init(author: String = "scawful", text: String, status: CanvasAnnotationStatus? = nil, link: String? = nil) {
    self.author = author
    self.text = text
    self.status = status
    self.link = link
  }
}

/// Maps between UIView/scroll coordinates and game units (`room` 0..64 8px tiles,
/// `map` 0..512 pixels, or `sheet` pixels).
struct CanvasCoordinateSpace: Hashable {
  let kind: CanvasTargetKind
  let width: Double
  let height: Double

  static let room = CanvasCoordinateSpace(kind: .room, width: 64.0, height: 64.0)
  static let map = CanvasCoordinateSpace(kind: .map, width: 512.0, height: 512.0)

  static func sheet(width: Double, height: Double) -> CanvasCoordinateSpace {
    CanvasCoordinateSpace(kind: .sheet, width: max(1.0, width), height: max(1.0, height))
  }

  static func forTarget(_ target: CanvasTarget?, imagePixelSize: CGSize) -> CanvasCoordinateSpace {
    switch target?.kind ?? .room {
    case .room:
      return .room
    case .map:
      return .map
    case .sheet:
      let w = imagePixelSize.width > 0 ? Double(imagePixelSize.width) : 128.0
      let h = imagePixelSize.height > 0 ? Double(imagePixelSize.height) : 128.0
      return .sheet(width: w, height: h)
    }
  }

  var defaultSimplifyEpsilon: Double {
    switch kind {
    case .room: return 0.35
    case .map: return 2.5
    case .sheet: return max(0.75, min(width, height) * 0.006)
    }
  }

  func clamp(_ point: CanvasPoint) -> CanvasPoint {
    CanvasPoint(
      x: min(max(point.x, 0.0), width),
      y: min(max(point.y, 0.0), height)
    )
  }

  func viewPointToGamePoint(_ viewPoint: CGPoint, imageFrame: CGRect, clamp shouldClamp: Bool = true) -> CanvasPoint {
    guard imageFrame.width > 0, imageFrame.height > 0 else {
      return CanvasPoint(x: 0, y: 0)
    }
    let normalizedX = Double((viewPoint.x - imageFrame.minX) / imageFrame.width)
    let normalizedY = Double((viewPoint.y - imageFrame.minY) / imageFrame.height)
    let raw = CanvasPoint(x: normalizedX * width, y: normalizedY * height)
    return shouldClamp ? clamp(raw) : raw
  }

  func gamePointToViewPoint(_ gamePoint: CanvasPoint, imageFrame: CGRect) -> CGPoint {
    guard width > 0, height > 0 else {
      return imageFrame.origin
    }
    let vx = imageFrame.minX + CGFloat(gamePoint.x / width) * imageFrame.width
    let vy = imageFrame.minY + CGFloat(gamePoint.y / height) * imageFrame.height
    return CGPoint(x: vx, y: vy)
  }
}

/// Ramer-Douglas-Peucker polyline simplification matching C++ `CanvasAnnotation` paths.
enum CanvasStrokeSimplifier {
  static func simplify(points: [CanvasPoint], epsilon: Double) -> [CanvasPoint] {
    let cleaned = deduplicateConsecutive(points)
    guard cleaned.count > 2, epsilon > 0 else {
      return cleaned
    }
    var keep = Array(repeating: false, count: cleaned.count)
    keep[0] = true
    keep[cleaned.count - 1] = true
    simplifyRange(points: cleaned, first: 0, last: cleaned.count - 1, epsilon: epsilon, keep: &keep)
    var result: [CanvasPoint] = []
    result.reserveCapacity(cleaned.count)
    for (idx, point) in cleaned.enumerated() where keep[idx] {
      result.append(point)
    }
    if result.count < 2, let first = cleaned.first, let last = cleaned.last {
      return [first, last]
    }
    return result
  }

  static func deduplicateConsecutive(_ points: [CanvasPoint], minimumDistance: Double = 1e-4) -> [CanvasPoint] {
    var result: [CanvasPoint] = []
    result.reserveCapacity(points.count)
    for point in points {
      guard point.x.isFinite && point.y.isFinite else { continue }
      if let last = result.last, last.distance(to: point) < minimumDistance {
        continue
      }
      result.append(point)
    }
    return result
  }

  private static func simplifyRange(
    points: [CanvasPoint],
    first: Int,
    last: Int,
    epsilon: Double,
    keep: inout [Bool]
  ) {
    guard last > first + 1 else { return }
    var worstDistance = 0.0
    var worstIndex = first
    let start = points[first]
    let end = points[last]
    for index in (first + 1)..<last {
      let dist = perpendicularDistance(point: points[index], lineStart: start, lineEnd: end)
      if dist > worstDistance {
        worstDistance = dist
        worstIndex = index
      }
    }
    if worstDistance > epsilon {
      keep[worstIndex] = true
      simplifyRange(points: points, first: first, last: worstIndex, epsilon: epsilon, keep: &keep)
      simplifyRange(points: points, first: worstIndex, last: last, epsilon: epsilon, keep: &keep)
    }
  }

  private static func perpendicularDistance(
    point: CanvasPoint,
    lineStart: CanvasPoint,
    lineEnd: CanvasPoint
  ) -> Double {
    let dx = lineEnd.x - lineStart.x
    let dy = lineEnd.y - lineStart.y
    let lengthSquared = dx * dx + dy * dy
    guard lengthSquared > 1e-12 else {
      return point.distance(to: lineStart)
    }
    let t = min(max(((point.x - lineStart.x) * dx + (point.y - lineStart.y) * dy) / lengthSquared, 0.0), 1.0)
    let projected = CanvasPoint(x: lineStart.x + t * dx, y: lineStart.y + t * dy)
    return point.distance(to: projected)
  }
}
