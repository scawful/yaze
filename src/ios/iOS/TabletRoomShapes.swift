import Foundation

// One proposal is one immutable set of Tile8 footprints. It never inserts
// synthetic rows into TabletConstruction or changes a native priority bit.
struct RoomShape {
  enum Tool: String, CaseIterable, Codable {
    case run = "Wall run", corner = "Corner", turn = "Turn", diagonal = "Diagonal", pit = "Pit outline"
  }
  enum Role: String { case wall, corner, cap, cover, support, mask, rim }
  struct Point: Hashable, Codable {
    let x, y: Int
    init(_ x: Int,_ y: Int) { self.x = x; self.y = y }
    func offset(_ dx: Int,_ dy: Int) -> Self { Self(x+dx,y+dy) }
    var inside: Bool { (0..<64).contains(x) && (0..<64).contains(y) }
    var index: Int { y*64+x }
  }
  struct Piece {
    let role: Role
    let kind, size: Int
    let anchor: Point
    let tiles: Set<Point>
    init(_ role: Role,_ kind: Int,_ size: Int,_ anchor: Point,_ tiles: Set<Point>) {
      self.role = role; self.kind = kind; self.size = size
      self.anchor = anchor; self.tiles = tiles
    }
    static func rect(_ role: Role,_ kind: Int,_ size: Int,_ a: Point,_ w: Int,_ h: Int) -> Piece {
      var cells = Set<Point>()
      for y in 0..<h { for x in 0..<w { cells.insert(a.offset(x,y)) } }
      return Piece(role,kind,size,a,cells)
    }
  }

  let tool: Tool
  let list: Int
  let pieces: [Piece]
  // Replay the original drag through the same geometry and bounds checks.
  // A mask or supporting wall can never reopen as an independent edit.
  struct Stroke: Codable {
    let tool: Tool
    let from, to: Point
    let list: Int
    let flip: Bool

    func replay() throws -> RoomShape {
      guard let shape = RoomShape.drag(tool,from:from,to:to,list:list,flip:flip)
      else { throw CocoaError(.fileReadCorruptFile) }
      return shape
    }
  }
  var stroke: Stroke? = nil
  var tiles: Set<Point> { pieces.reduce(into:Set<Point>()) { $0.formUnion($1.tiles) } }
  var bg: Int { list == 1 ? 1 : 0 }

  // Native routines 5/6 draw size+6 five-tile columns. The cover uses
  // size+4 rows, and A3 alone takes its origin from the bottom.
  static func diagonal(_ a: Point,_ direction: Int,_ count: Int) -> [Piece] {
    guard (0...3).contains(direction), (6...20).contains(count) else { return [] }
    let west = direction < 2, north = direction % 2 == 0
    let dy = west == north ? -1 : 1
    let side = count-1
    let top = [1-count,5,0,4][direction]
    let origin = a.offset(west ? 0 : 1,top)
    var face = Set<Point>(), triangle = Set<Point>()
    for x in 0..<count {
      for row in 0..<5 { face.insert(a.offset(x,x*dy+row)) }
    }
    for row in 0..<side {
      let low = west ? 0 : row
      let high = direction == 0 ? side-row : (direction == 1 ? row+1 : side)
      for x in low..<high { triangle.insert(origin.offset(x,direction == 3 ? -row : row)) }
    }
    // Compare every back-edge tile, including the one-cell gaps below the
    // doctor's reporting threshold. No layout wall counts as a cover.
    for x in (west ? 0 : 1)..<(west ? count-1 : count) {
      guard triangle.contains(a.offset(x,x*dy+(north ? -1 : 5))) else { return [] }
    }
    // A 12-tile join is the measured reference length. No extrapolation of
    // stream identity: a different length needs a different matching donor.
    let join = [1,3,count,4-count][direction]
    let support = a.offset(west ? 0 : count-4,join-(north ? 0 : 11))
    return [Piece(.wall,0x0D+direction,count-6,a,face),
            .rect(.support,west ? 0x61 : 0x62,6,support,4,12),
            Piece(.cover,0xA0+direction,count-5,origin,triangle)]
  }

  static func drag(_ tool: Tool, from a: Point, to b: Point, list: Int, flip: Bool = false) -> Self? {
    guard a.inside, b.inside, (0...2).contains(list) else { return nil }
    let dx = b.x-a.x, dy = b.y-a.y
    let w = abs(dx), h = abs(dy)
    let x = min(a.x,b.x), y = min(a.y,b.y)
    let east = dx >= 0, south = dy >= 0
    var parts = [Piece]()
    func run(_ id: Int,_ start: Point,_ length: Int) {
      let vertical = id >= 0x61
      parts.append(.rect(.wall,id,length/2,start,vertical ? 4 : length,vertical ? length : 4))
    }
    func corner(_ id: Int,_ p: Point,_ role: Role = .corner) {
      parts.append(.rect(role,id,0,p,4,4))
    }
    switch tool {
    case .diagonal:
      guard w >= 5, w <= 19, abs(w-h) <= 2 else { return nil }
      let north = (dy < 0) != flip
      let west = (dx > 0) != flip
      let dir = (west ? 0 : 2) + (north ? 0 : 1)
      let origin = east ? a : a.offset(-w,dy < 0 ? -w : w)
      parts = diagonal(origin,dir,w+1)
    case .run:
      let horizontal = w >= h
      let span = max(w,h)/2*2
      guard (2...30).contains(span) || span == 52 else { return nil }
      let p = horizontal ? Point(x,a.y) : Point(a.x,y)
      let kind = horizontal ? (flip ? 2 : 1) : (flip ? 0x62 : 0x61)
      parts = [.rect(.wall,kind,span == 52 ? 0 : span/2,p,horizontal ? span : 4,horizontal ? 4 : span)]
      corner(horizontal ? (flip ? 0x101 : 0x100) : (flip ? 0x102 : 0x100),
             p.offset(horizontal ? -4 : 0,horizontal ? 0 : -4),.cap)
      corner(horizontal ? (flip ? 0x103 : 0x102) : (flip ? 0x103 : 0x101),
             p.offset(horizontal ? span : 0,horizontal ? 0 : span),.cap)
    case .turn, .corner:
      let u = w/2*2, v = h/2*2
      guard (2...30).contains(u), (2...30).contains(v) else { return nil }
      // Corner arms follow WallCornerArmSides. The turn adds a second
      // corner and parallel return face, with the opening facing the drag.
      let top = south ? 1 : 2, side = east ? 0x61 : 0x62
      let horizontal = a.offset(east ? 4 : -u,0)
      let vertical = a.offset(0,south ? 4 : -v)
      let id = 0x100 + (east ? 0 : 2) + (south ? 0 : 1)
      corner(id,a)
      run(top,horizontal,u)
      run(side,vertical,v)
      if tool == .turn {
        let end = a.offset(east ? u+4 : -u-4,0)
        corner(id ^ 2,end)
        run(east ? 0x62 : 0x61,Point(end.x,vertical.y),v)
      }
    case .pit:
      let u = (w+1)/4*4, v = (h+1)/4*4
      guard (4...16).contains(u), (4...16).contains(v) else { return nil }
      let p = Point(x,y)
      parts = [.rect(.mask,0xC2,(u/4-1)*4+v/4-1,p,u,v),
               .rect(.rim,0x27,u-3,p,u,1), .rect(.rim,0x28,u-3,p.offset(0,v-1),u,1),
               .rect(.rim,0x6A,v-3,p.offset(0,1),1,v-2),
               .rect(.rim,0x6B,v-3,p.offset(u-1,1),1,v-2)]
    }
    guard !parts.isEmpty, parts.allSatisfy({ $0.tiles.allSatisfy(\.inside) }) else { return nil }
    return Self(tool:tool,list:list,pieces:parts,
                stroke:Stroke(tool:tool,from:a,to:b,list:list,flip:flip))
  }

  struct Match {
    let indices: [Int] // in donor stream order, including every support and mask
    let native: Bool
  }

  // Compare complete footprints under one translation, never a bounding box
  // or a list of individual matches from unrelated corners.
  func donor(in room: TabletLibraryData) -> Match? {
    guard let objects = room.objects, let cells = room.art?.assembly,
          cells.count == objects.count, let first = pieces.first else { return nil }
    let native = room.construction?.rows
    if let native, native.count != objects.count { return nil }
    guard objects.enumerated().allSatisfy({ $0.offset == $0.element.index &&
      Point($0.element.x,$0.element.y).inside }) else { return nil }
    for anchor in objects where anchor.id == first.kind {
      let dx = anchor.x-first.anchor.x, dy = anchor.y-first.anchor.y
      var indices = [Int]()
      for piece in pieces {
        let target = piece.anchor.offset(dx,dy)
        let hits = objects.filter { o in
          guard o.id == piece.kind, o.x == target.x, o.y == target.y else { return false }
          if let n = native?[o.index] {
            guard n.index == o.index, n.kind == o.id, n.x == o.x, n.y == o.y,
                  n.size == piece.size, n.layer == list, n.valid, n.options == 0, !n.both,
                  n.interaction == nil, n.source == "vanilla_object_catalog",
                  n.expanded == nil, n.flags == nil else { return false }
          }
          let trace = cells[o.index]
          guard trace.count == piece.tiles.count,
                trace.allSatisfy({ $0.layer == bg && Point($0.x,$0.y).inside }) else { return false }
          return Set(trace.map { Point($0.x-dx,$0.y-dy) }) == piece.tiles
        }
        guard hits.count == 1 else { break }
        indices.append(hits[0].index)
      }
      guard indices.count == pieces.count, Set(indices).count == pieces.count else { continue }
      if tool == .diagonal || tool == .pit {
        guard indices.dropFirst().allSatisfy({ $0 > anchor.index }) else { continue }
      }
      return Match(indices:indices.sorted(),native:native != nil)
    }
    return nil
  }
}

struct ShapeReview {
  typealias Point = RoomShape.Point
  let reserved: Set<Point>
  let high: [Set<Point>]
  let validLayout: Bool
  let complete: Bool
  let findings: [String]?

  init(room: TabletLibraryData,key: TabletLibraryKey,placements: [TabletConstruction.Placement]) {
    let bound = room.matches(key) && key.kind == "room"
    let check = room.shapeCheck
    if let c = check, bound, c.room == key.id, (0...2).contains(c.layout),
       (296...[296,320,336][c.layout]).contains(c.capacity), (0..<c.capacity).contains(key.id) {
      validLayout = true
      findings = c.issues
    } else {
      validLayout = bound && (0..<296).contains(key.id)
      findings = nil
    }
    var blocked = Set<Point>()
    func block(_ x: Int,_ y: Int,_ w: Int,_ h: Int) {
      for row in 0..<h { for col in 0..<w {
        let p = Point(x+col,y+row)
        if p.inside { blocked.insert(p) }
      } }
    }
    // Keep the source and any moved/drafted objects clear. A door anchor
    // alone cannot certify the full approach, so reserve its corridor too.
    var known = room.incomplete == false && room.doorRows != nil && room.construction != nil
    for door in room.doorRows ?? [] {
      guard Point(door.x,door.y).inside else { known = false; continue }
      block(door.x-6,door.y-6,13,13)
    }
    for actor in room.actors ?? [] {
      guard (0..<32).contains(actor.x), (0..<32).contains(actor.y) else { known = false; continue }
      block(actor.x*2-1,actor.y*2-1,4,4)
    }
    let assembly = room.art?.assembly ?? []
    if assembly.count != room.objects?.count { known = false }
    for trace in assembly {
      if trace.isEmpty { known = false }
      for c in trace {
        if Point(c.x,c.y).inside { blocked.insert(Point(c.x,c.y)) } else { known = false }
      }
    }
    for row in placements {
      guard let objects = room.objects, objects.indices.contains(row.source), Point(row.x,row.y).inside
      else { known = false; continue }
      let source = objects[row.source]
      if row.id != row.source || source.x != row.x || source.y != row.y || row.size != nil {
        block(row.x,row.y,row.width,row.height)
      }
    }
    var priority = [Set<Point>(),Set<Point>()]
    if let words = room.art?.finalWords, words.count == 16384 {
      for i in 0..<4096 {
        for plane in 0...1 {
          let offset = 4*i+plane*2
          let word = Int(words[offset])+256*Int(words[offset+1])
          if word != 65535 && word & 8192 != 0 { priority[plane].insert(Point(i%64,i/64)) }
        }
      }
    } else { known = false }
    reserved = blocked
    high = priority
    complete = known
  }
}

struct ShapeProposals {
  private(set) var groups = [RoomShape]()
  private(set) var future = [RoomShape]()
  func conflicts(_ shape: RoomShape, review: ShapeReview) -> Set<RoomShape.Point> {
    var reserved = review.reserved
    for group in groups { reserved.formUnion(group.tiles) }
    return shape.tiles.intersection(reserved)
  }
  mutating func keep(_ shape: RoomShape, review: ShapeReview) -> Bool {
    guard review.validLayout, conflicts(shape,review:review).isEmpty else { return false }
    groups.append(shape)
    future.removeAll()
    return true
  }
  mutating func undo() { if let group = groups.popLast() { future.append(group) } }
  mutating func redo() { if let group = future.popLast() { groups.append(group) } }
}

// The undo cursor partitions one chronological sequence. Pending previews
// stay outside that sequence until Keep, even across process termination.
struct ShapeDraft {
  private struct Snapshot: Codable {
    let schema: Int
    let key: TabletLibraryKey
    let kit: Int?
    let profile, kitName: String?
    let strokes: [RoomShape.Stroke]
    let cursor: Int
    let pending: RoomShape.Stroke?
  }
  private let key: TabletLibraryKey
  private let kit: Int?
  private let profile, kitName: String?
  let file: URL
  private var baseline: Data?
  private var opened = false

  init(room: TabletLibraryData,key: TabletLibraryKey,folder: URL) {
    self.key = key
    kit = room.construction?.kit
    profile = room.construction?.profile
    kitName = room.construction?.kitName
    file = folder.appendingPathComponent(key.version + "-" + key.filename)
  }

  private func read() throws -> Data? {
    do { return try Data(contentsOf:file) }
    catch let e as NSError where e.domain == NSCocoaErrorDomain && e.code == NSFileReadNoSuchFileError { return nil }
  }

  mutating func open(_ review: ShapeReview) throws -> (ShapeProposals,RoomShape?) {
    guard review.validLayout else { throw CocoaError(.fileReadCorruptFile) }
    var proposals = ShapeProposals()
    var pending: RoomShape?
    let bytes = try read()
    if let bytes {
      let saved = try JSONDecoder().decode(Snapshot.self,from:bytes)
      guard saved.schema == 1, saved.key == key, saved.kit == kit,
            saved.profile == profile, saved.kitName == kitName,
            (0...saved.strokes.count).contains(saved.cursor) else {
        throw CocoaError(.fileReadCorruptFile)
      }
      for stroke in saved.strokes {
        guard proposals.keep(try stroke.replay(),review:review)
        else { throw CocoaError(.fileReadCorruptFile) }
      }
      while proposals.groups.count > saved.cursor { proposals.undo() }
      pending = try saved.pending?.replay()
    }
    baseline = bytes
    opened = true
    return (proposals,pending)
  }

  mutating func save(_ proposals: ShapeProposals, pending: RoomShape?) throws {
    guard opened, try read() == baseline else { throw CocoaError(.fileWriteFileExists) }
    let history = proposals.groups + proposals.future.reversed()
    let strokes = history.compactMap(\.stroke)
    guard strokes.count == history.count, pending == nil || pending?.stroke != nil
    else { throw CocoaError(.fileWriteUnknown) }
    let saved = Snapshot(schema:1,key:key,kit:kit,profile:profile,kitName:kitName,
                         strokes:strokes,cursor:proposals.groups.count,pending:pending?.stroke)
    let data = try JSONEncoder().encode(saved)
    try FileManager.default.createDirectory(at:file.deletingLastPathComponent(),withIntermediateDirectories:true)
    try data.write(to:file,options:.atomic)
    baseline = data
  }
}

import SwiftUI
import UIKit

struct TabletRoomShapes: View {
  let room: TabletLibraryData
  let key: TabletLibraryKey
  let review: ShapeReview
  let image: UIImage?
  @State private var tool = RoomShape.Tool.diagonal
  @State private var list = 0
  @State private var flip = false
  @State private var preview: RoomShape?
  @State private var proposals = ShapeProposals()
  @State private var showPriority = true
  @State private var showDonor = false
  @State private var dragging = false
  @State private var message = ""
  @State private var draft: ShapeDraft?
  @State private var draftWarning = ""

  init(room: TabletLibraryData,key: TabletLibraryKey,placements: [TabletConstruction.Placement]) {
    self.room = room
    self.key = key
    review = ShapeReview(room:room,key:key,placements:placements)
    image = room.image.flatMap { UIImage(data:$0) }
  }

  private func tint(_ role: RoomShape.Role) -> Color {
    switch role {
    case .wall: return .cyan
    case .corner, .cap: return .yellow
    case .support: return .orange
    case .cover, .mask: return .purple
    case .rim: return .mint
    }
  }

  private func board(_ side: CGFloat) -> some View {
    let unit = side/64
    let indices = showDonor ? preview?.donor(in:room)?.indices : nil
    return Canvas { context,size in
      if let image {
        context.draw(Image(uiImage:image).interpolation(.none),in:CGRect(origin:.zero,size:size))
      }
      func shade(_ points: Set<RoomShape.Point>,_ color: Color) {
        var path = Path()
        for p in points {
          path.addRect(CGRect(x:CGFloat(p.x)*unit,y:CGFloat(p.y)*unit,width:unit,height:unit))
        }
        context.fill(path,with:.color(color))
      }
      for shape in proposals.groups {
        for piece in shape.pieces { shade(piece.tiles,tint(piece.role).opacity(0.45)) }
      }
      if let indices, let traces = room.art?.assembly {
        for i in indices {
          shade(Set(traces[i].map { RoomShape.Point($0.x,$0.y) }),.yellow.opacity(0.45))
        }
      } else if let preview {
        for piece in preview.pieces { shade(piece.tiles,tint(piece.role).opacity(0.75)) }
        shade(proposals.conflicts(preview,review:review),.red.opacity(0.85))
      }
      if showPriority {
        for point in review.high[list == 1 ? 1 : 0] {
          let rect = CGRect(x:CGFloat(point.x)*unit,y:CGFloat(point.y)*unit,width:unit/2,height:unit/2)
          context.fill(Path(rect),with:.color(.white.opacity(0.8)))
        }
      }
    }
    .frame(width:side,height:side)
    .contentShape(Rectangle())
    .gesture(DragGesture(minimumDistance:0).onChanged { value in
      guard unit > 0 else { return }
      func point(_ p: CGPoint) -> RoomShape.Point {
        RoomShape.Point(Int(floor(p.x/unit)),Int(floor(p.y/unit)))
      }
      dragging = true
      showDonor = false
      message = ""
      preview = RoomShape.drag(tool,from:point(value.startLocation),to:point(value.location),list:list,flip:flip)
    }.onEnded { _ in
      dragging = false
      saveDraft()
      if preview == nil { message = "No complete shape fits this drag." }
    })
    .accessibilityLabel("Room shapes. Drag to preview a group.")
  }

  private var hint: String {
    switch tool {
    case .run: return "Drag along one axis. Length snaps to pairs, up to 30 tiles or exactly 52. Leave four tiles per cap."
    case .turn: return "Drag from a bend to size both legs and the return. Open ends need a join."
    case .corner: return "Drag away from the corner to extend both arms."
    case .diagonal: return "Drag along a 45° slope for 6–20 columns. Leave room for the cover and 12-tile support."
    case .pit: return "Drag a box. The mask snaps to four-tile blocks, up to 16 × 16."
    }
  }

  @ViewBuilder private func details(_ draft: RoomShape) -> some View {
    let conflicts = proposals.conflicts(draft,review:review)
    let priority = draft.tiles.intersection(review.high[draft.bg]).count
    Text("\(draft.tiles.count) tiles · \(priority) high priority · BG\(draft.bg+1)")
    ForEach(draft.pieces.indices,id:\.self) { i in
      let part = draft.pieces[i]
      HStack {
        Rectangle().fill(tint(part.role)).frame(width:12,height:12)
        Text(String(format:"%@ $%03X (%d,%d) ×%d",part.role.rawValue,part.kind,
                    part.anchor.x,part.anchor.y,part.size))
      }.font(.caption.monospaced())
    }
    if !dragging {
      if let match = draft.donor(in:room) {
        Text(match.native ? "Complete native footprint match" : "Trace match only · list and size unverified")
        Text("Source order " + match.indices.map { "#\($0)" }.joined(separator:" → ")).font(.caption)
        Toggle("Show source group",isOn:$showDonor)
      } else {
        Text("No complete matching group in this room. Geometry guide only.").foregroundStyle(.orange)
      }
    }
    if !conflicts.isEmpty {
      Text("\(conflicts.count) red tiles touch protected content or another proposal.").foregroundStyle(.red)
    }
    Button("Keep as one sketch") {
      if proposals.keep(draft,review:review) { clear() }
    }.disabled(!review.validLayout || !conflicts.isEmpty || dragging || showDonor)
  }

  private func restore() {
    guard draft == nil, review.validLayout, room.matches(key) else { return }
    var store = ShapeDraft(room:room,key:key,
      folder:URL.applicationSupportDirectory.appendingPathComponent("Yaze/RoomShapes"))
    do {
      let (history,pending) = try store.open(review)
      proposals = history
      preview = pending
      if let last = (pending ?? history.groups.last ?? history.future.last)?.stroke {
        tool = last.tool
        list = last.list
        flip = last.flip
      }
      draft = store
    } catch {
      draftWarning = "Couldn’t reopen this draft against the current room. Saved file kept. Session only."
    }
  }

  private func saveDraft() {
    guard var store = draft else { return }
    do {
      try store.save(proposals,pending:preview)
      draft = store
      draftWarning = ""
    } catch {
      draftWarning = "Changes unsaved. Check for another draft before leaving."
    }
  }

  private func clear() {
    preview = nil
    message = ""
    showDonor = false
    saveDraft()
  }

  private var inspector: some View {
    ScrollView {
      VStack(alignment:.leading,spacing:10) {
        Text(String(format:"Room $%03X · %@",key.id,room.construction?.kitName ?? room.construction?.profile ?? "Kit unknown"))
        Text("Local sketches · Collision, joins and door clearance require Mac review.")
          .font(.caption)
        if !draftWarning.isEmpty {
          Text(draftWarning).foregroundStyle(.orange)
          if draft != nil { Button("Retry save") { saveDraft() } }
        } else if draft != nil {
          Text("Autosave on iPad · \(proposals.groups.count) kept").font(.caption)
        }
        HStack {
          Button("Undo") { proposals.undo(); clear() }.disabled(proposals.groups.isEmpty)
          Button("Redo") { proposals.redo(); clear() }.disabled(proposals.future.isEmpty)
          Button("Clear") { clear() }.disabled(preview == nil)
        }
        Picker("Shape",selection:$tool) {
          ForEach(RoomShape.Tool.allCases,id:\.self) { Text($0.rawValue).tag($0) }
        }.onChange(of:tool) { _,value in if let preview, preview.tool != value { clear() } }
        Picker("Stream list",selection:$list) {
          ForEach(0...2,id:\.self) { Text("List \($0)").tag($0) }
        }.pickerStyle(.segmented).onChange(of:list) { _,value in if let preview, preview.list != value { clear() } }
        if tool == .diagonal || tool == .run {
          Toggle("Opposite face",isOn:$flip).onChange(of:flip) { _,value in if let preview, preview.stroke?.flip != value { clear() } }
        }
        Toggle("White priority markers",isOn:$showPriority)
        Text(hint).font(.caption)
        if !message.isEmpty { Text(message) }
        if let preview { details(preview) }
        Divider()
        if !review.complete { Text("Some native traces, priorities or door data are missing.").foregroundStyle(.orange) }
        if let findings = review.findings {
          Text("Dungeon doctor · original room only")
          Text(findings.isEmpty ? "No reported issues" : findings.joined(separator:"\n")).font(.caption)
        } else { Text("No matching dungeon-doctor report.").font(.caption) }
      }.buttonStyle(.bordered).frame(maxWidth:.infinity,alignment:.leading)
    }
  }

  var body: some View {
    Group {
      if !review.validLayout || image == nil {
        ContentUnavailableView("Room data unavailable",systemImage:"square.on.circle",
          description:Text("Refresh the selected room and entrance. Expanded rooms require a validated OOSR layout."))
      } else {
        GeometryReader { proxy in
          if proxy.size.width < 620 {
            VStack { board(min(proxy.size.width,proxy.size.height*0.55)); inspector }
          } else {
            HStack { board(min(proxy.size.height,proxy.size.width-300)); inspector }
          }
        }.padding()
      }
    }.navigationTitle("Room shapes").onAppear { restore() }
  }
}
