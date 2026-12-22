import Foundation

// A local plan against the library stream. Source indices never change, even
// when a placement disappears. Copies inherit a trace, never its identity.
struct TabletConstruction {
  typealias Manifest = TabletLibraryData.Construction
  struct Placement: Codable, Equatable, Identifiable {
    let id, source, kind: Int
    var x, y: Int
    var size: Int?
    var fixedWidth, fixedHeight: Int?
    var vertical: Bool { kind == 0x61 || kind == 0x62 }
    var repeats: Int { size == 0 ? 26 : (size ?? 2) }
    var width: Int { fixedWidth ?? (vertical ? 4 : repeats * 2) }
    var height: Int { fixedHeight ?? (vertical ? repeats * 2 : 4) }
    var fits: Bool {
      x < 63 && (0...(64-width)).contains(x) && (0...(64-height)).contains(y)
    }
  }

  // object_dimensions.cc: GetSize_1to15or26 and RoomDraw_4x4.
  // Reject clipped, overlapping, mixed-layer or non-repeating traces.
  static let counts = Array(1...15) + [26]
  static func template(_ row: Placement, _ cells: [TabletLibraryData.Art.Cell],
                       _ manifest: Manifest?) -> Placement? {
    var p = row
    let record = manifest?.rows[row.source]
    if let r = record {
      guard r.valid, r.interaction == nil, r.options == 0, !r.both else { return nil }
      if row.kind == 0x31 {
        guard r.expanded == nil, r.flags == nil, r.slug == nil,
              ["vanilla_object_catalog","project_object_labels"].contains(r.source) else { return nil }
      } else if r.expanded == nil {
        guard r.source == "vanilla_object_catalog", r.flags == nil, r.slug == nil,
              manifest?.catalog.contains(where:{ $0.family == "custom" && $0.id == row.kind }) != true
        else { return nil }
      } else if row.kind != 0xF7 { return nil }
    }
    switch p.kind {
    case 0x31:
      guard let r = record, r.size == 13,
            let slot = manifest?.catalog.first(where:{ $0.family == "custom" && $0.id == 0x31 && $0.param == 13 }),
            slot.name == "wall_sword_house", let w = slot.width, let h = slot.height,
            (1...64).contains(w), (1...64).contains(h) else { return nil }
      p.fixedWidth = w
      p.fixedHeight = h
    case 0xF7:
      // Keep upper/lower variants opaque. No generic $F7 size interpretation.
      guard let r = record, r.source == "expanded_object_catalog",
            r.expanded == 2, r.slug == "kalyxo.paired_arch", r.flags == 0,
            (r.parameter == "upper" || r.parameter == "lower"), (0...1).contains(r.size),
            let entry = manifest?.catalog.first(where:{ $0.family == "expanded" && $0.id == 2 }),
            entry.slug == r.slug, entry.compiled == true, entry.passive == true, entry.oriented == true,
            let w = entry.width, let h = entry.height, (1...64).contains(w), (1...64).contains(h)
      else { return nil }
      p.fixedWidth = w
      p.fixedHeight = h
    case 1, 2, 0x61, 0x62:
      let n = cells.count / 8
      guard counts.contains(n) else { return nil }
      p.size = n == 26 ? 0 : n
      if let record, p.size != record.size { return nil }
    case 0x100...0x107:
      if let record, record.size != 0 { return nil }
    default: return nil
    }
    guard p.fits, cells.count == p.width*p.height, let first = cells.first,
          (0...2).contains(first.layer) else { return nil }
    var seen = Set<Int>(), pattern = [Int:[Int]]()
    for c in cells {
      guard c.layer == first.layer, (p.x..<p.x+p.width).contains(c.x),
            (p.y..<p.y+p.height).contains(c.y), seen.insert(c.y*64+c.x).inserted else { return nil }
      if p.size != nil {
        let slot = (c.y-p.y) % (p.vertical ? 2 : 4)*4 + (c.x-p.x) % (p.vertical ? 4 : 2)
        let tile = [c.page,c.tile,c.flip]
        if let old = pattern[slot], old != tile { return nil }
        pattern[slot] = tile
      }
    }
    return p
  }

  struct Plan: Codable {
    let key: TabletLibraryKey
    let original, rows: [Placement]
    var manifest: Manifest?
    var nextID: Int?
  }
  struct Stamp: Codable, Identifiable {
    struct Part: Codable {
      let row: Placement
      let native: Manifest.Record
    }
    var id = UUID()
    let key: TabletLibraryKey
    let profile: String
    let kit: Int?
    let kitName: String?
    let parts: [Part]
    var title: String { String(format:"$%03X · %d pieces",key.id,parts.count) }
  }
  let manifest: Manifest?
  private var shelf: URL { file.deletingLastPathComponent().appendingPathComponent(key.version+"-stamps") }
  func stamps() throws -> [Stamp] {
    guard FileManager.default.fileExists(atPath:shelf.path) else { return [] }
    return try FileManager.default.contentsOfDirectory(at:shelf,includingPropertiesForKeys:nil)
      .filter { $0.pathExtension == "json" }.map {
        try JSONDecoder().decode(Stamp.self,from:Data(contentsOf:$0))
      }.sorted { $0.id.uuidString < $1.id.uuidString }
  }
  func copy(_ ids: Set<Int>) throws -> Stamp {
    guard let manifest, !ids.isEmpty, ids.count <= 128 else { throw CocoaError(.fileWriteUnknown) }
    let pieces = rows.filter { ids.contains($0.id) && editable.contains($0.source) }
    guard pieces.count == ids.count else { throw CocoaError(.fileWriteUnknown) }
    let stamp = Stamp(key:key,profile:manifest.profile,kit:manifest.kit,kitName:manifest.kitName,
                      parts:pieces.map { Stamp.Part(row:$0,native:manifest.rows[$0.source]) })
    try FileManager.default.createDirectory(at:shelf,withIntermediateDirectories:true)
    try JSONEncoder().encode(stamp).write(to:shelf.appendingPathComponent(stamp.id.uuidString+".json"),options:.atomic)
    return stamp
  }

  // Bind to matching *destination* occurrences, never to a donor sheet or
  // stream index. Refuse the entire group if any member is incompatible.
  func resolve(_ stamp: Stamp, x: Int, y: Int) -> [Placement]? {
    guard let manifest, stamp.key.kind == "room", stamp.key.version == key.version,
          stamp.profile == manifest.profile, stamp.profile != "unknown", stamp.kit == manifest.kit,
          stamp.kitName == manifest.kitName,
          (0..<64).contains(x), (0..<64).contains(y), (1...128).contains(stamp.parts.count),
          let left = stamp.parts.map({ $0.row.x }).min(), let top = stamp.parts.map({ $0.row.y }).min()
    else { return nil }
    var additions = [Placement]()
    for part in stamp.parts {
      let n = part.native, p = part.row
      guard (0..<64).contains(p.x), (0..<64).contains(p.y), n.index == p.source,
            n.kind == p.kind, n.valid, n.options == 0, !n.both, n.interaction == nil,
            (0...15).contains(p.size ?? 0),
            let match = original.first(where:{ base in
              let d = manifest.rows[base.source]
              return editable.contains(base.source) && d.kind == n.kind && d.layer == n.layer
                && d.source == n.source && d.expanded == n.expanded && d.flags == n.flags
                && d.slug == n.slug && d.parameter == n.parameter && d.size == n.size
                && base.fixedWidth == p.fixedWidth && base.fixedHeight == p.fixedHeight
                && (base.size == nil) == (p.size == nil)
            }) else { return nil }
      let new = Placement(id:next+additions.count,source:match.source,kind:p.kind,
                          x:x+p.x-left,y:y+p.y-top,size:p.size,
                          fixedWidth:match.fixedWidth,fixedHeight:match.fixedHeight)
      guard new.fits else { return nil }
      additions.append(new)
    }
    return additions
  }
  mutating func paste(_ stamp: Stamp, x: Int, y: Int) -> Set<Int>? {
    guard let additions = resolve(stamp,x:x,y:y), commit(rows+additions) else { return nil }
    next += additions.count
    return Set(additions.map(\.id))
  }
  mutating func shift(_ ids: Set<Int>, dx: Int, dy: Int) -> Bool {
    guard (-63...63).contains(dx), (-63...63).contains(dy),
          rows.filter({ ids.contains($0.id) && editable.contains($0.source) }).count == ids.count
    else { return false }
    var list = rows
    for i in list.indices where ids.contains(list[i].id) { list[i].x += dx; list[i].y += dy }
    return commit(list)
  }
  let key: TabletLibraryKey
  let original: [Placement]
  let editable: Set<Int>
  private(set) var rows: [Placement]
  private var past = [[Placement]](), future = [[Placement]]()
  private var saved: [Placement]
  private var baseline: Data?
  private let file: URL
  private var next: Int
  // The draft uses creation order for stable identity. Within each native list,
  // keep surviving originals in place and append only that list’s new rows.
  var stream: [Placement] {
    guard let manifest else { return rows }
    return (0...2).flatMap { layer in rows.filter { manifest.rows[$0.source].layer == layer } }
  }
  var dirty: Bool { saved != rows }
  var canUndo: Bool { !past.isEmpty }
  var canRedo: Bool { !future.isEmpty }

  static var folder: URL { URL.applicationSupportDirectory.appendingPathComponent("Yaze/Construction") }
  static func file(_ key: TabletLibraryKey, in folder: URL) -> URL {
    folder.appendingPathComponent(key.version+"-"+key.filename)
  }

  init(room: TabletLibraryData, key: TabletLibraryKey, folder: URL) throws {
    guard key.kind == "room", room.matches(key), let objects = room.objects,
          let assembly = room.art?.assembly, assembly.count == objects.count
    else { throw CocoaError(.fileReadCorruptFile) }
    manifest = room.construction
    if let manifest, manifest.rows.count != objects.count { throw CocoaError(.fileReadCorruptFile) }
    var start = [Placement](), allowed = Set<Int>()
    for (i,o) in objects.enumerated() {
      guard o.index == i else { throw CocoaError(.fileReadCorruptFile) }
      if let manifest {
        let n = manifest.rows[i]
        guard n.index == i, n.kind == o.id, n.x == o.x, n.y == o.y, (0...2).contains(n.layer),
              i == 0 || n.layer >= manifest.rows[i-1].layer else { throw CocoaError(.fileReadCorruptFile) }
      }
      var p = Placement(id:i,source:i,kind:o.id,x:o.x,y:o.y)
      if let t = Self.template(p,assembly[i],manifest), !room.artwork(for:o,key:key).isEmpty {
        p = t
        allowed.insert(i)
      }
      start.append(p)
    }
    self.key = key
    original = start
    editable = allowed
    file = Self.file(key,in:folder)
    baseline = try Self.read(file)
    rows = start
    saved = start
    next = start.count
    if let baseline {
      let plan = try JSONDecoder().decode(Plan.self,from:baseline)
      guard plan.key == key, plan.original == start,
            plan.manifest == nil || plan.manifest == manifest, valid(plan.rows)
      else { throw CocoaError(.fileReadCorruptFile) }
      rows = plan.rows
      saved = rows
      next = max(next,(rows.map(\.id).max() ?? -1)+1)
      if let high = plan.nextID {
        guard high >= next, high < Int.max/2 else { throw CocoaError(.fileReadCorruptFile) }
        next = high
      }
    }
  }

  private func valid(_ list: [Placement]) -> Bool {
    var last = -1
    for p in list {
      guard p.id > last, p.id < Int.max/2, original.indices.contains(p.source),
            p.id >= original.count || p.id == p.source else { return false }
      last = p.id
      let base = original[p.source]
      guard editable.contains(p.source) else {
        if p != base { return false }
        continue
      }
      guard p.kind == base.kind, p.fixedWidth == base.fixedWidth, p.fixedHeight == base.fixedHeight, (p.size == nil) == (base.size == nil),
            (0...15).contains(p.size ?? 0), p.fits else { return false }
    }
    return list.filter { !editable.contains($0.source) } == original.filter { !editable.contains($0.source) }
  }

  @discardableResult private mutating func commit(_ list: [Placement]) -> Bool {
    guard rows != list, valid(list) else { return false }
    past.append(rows)
    if past.count > 100 { past.removeFirst() }
    rows = list
    future.removeAll()
    return true
  }

  mutating func move(_ id: Int, x: Int, y: Int) -> Bool {
    guard let i = rows.firstIndex(where: { $0.id == id }) else { return false }
    var list = rows
    list[i].x = x
    list[i].y = y
    return commit(list)
  }

  mutating func resize(_ id: Int, count: Int) -> Bool {
    guard let i = rows.firstIndex(where: { $0.id == id }), Self.counts.contains(count) else { return false }
    var list = rows
    list[i].size = count == 26 ? 0 : count
    return commit(list)
  }

  mutating func place(_ prototype: Placement, x: Int, y: Int) -> Int? {
    guard original.contains(prototype) || rows.contains(prototype) else { return nil }
    let p = Placement(id:next,source:prototype.source,kind:prototype.kind,x:x,y:y,size:prototype.size,
                      fixedWidth:prototype.fixedWidth,fixedHeight:prototype.fixedHeight)
    guard commit(rows+[p]) else { return nil }
    next += 1
    return p.id
  }

  mutating func remove(_ id: Int) -> Bool { commit(rows.filter { $0.id != id }) }
  mutating func undo() {
    if let old = past.popLast() { future.append(rows); rows = old }
  }
  mutating func redo() {
    if let new = future.popLast() { past.append(rows); rows = new }
  }

  private static func read(_ file: URL) throws -> Data? {
    do { return try Data(contentsOf:file) }
    catch let error as NSError where error.domain == NSCocoaErrorDomain && error.code == NSFileReadNoSuchFileError { return nil }
  }
  mutating func save() throws {
    guard try Self.read(file) == baseline else { throw CocoaError(.fileWriteFileExists) }
    let data = try JSONEncoder().encode(Plan(key:key,original:original,rows:rows,manifest:manifest,nextID:next))
    try FileManager.default.createDirectory(at:file.deletingLastPathComponent(),withIntermediateDirectories:true)
    try data.write(to:file,options:.atomic)
    baseline = data
    saved = rows
  }
}

import SwiftUI
import UIKit

struct TabletRoomBuilder: View {
  let room: TabletLibraryData
  let key: TabletLibraryKey
  var focus: Int? = nil
  var close: (() -> Void)? = nil
  var local: CGImage? = nil
  @State private var savedRoom: UIImage?
  @State private var model: TabletConstruction?
  @State private var stamps = [Int:CGImage]()
  @State private var failed = false

  var body: some View {
    Group {
      if let binding = Binding($model) {
        ConstructionCanvas(room:room,stamps:stamps,model:binding,selected:focus,close:close,
                           savedRoom:savedRoom,local:local)
      } else if failed {
        ContentUnavailableView("Construction unavailable",systemImage:"square.grid.3x3",
          description:Text("Check this room’s traces and local drafts. Existing files were kept."))
      } else { ProgressView("Preparing construction tiles") }
    }
    .navigationTitle(String(format:"Build $%03X",key.id))
    .toolbar {
      if model == nil, let close {
        ToolbarItem(placement:.topBarLeading) { Button("Done",action:close) }
      }
    }
    .task(id:key) {
      guard model?.key != key else { return }
      model = nil
      failed = false
      do {
        let plan = try TabletConstruction(room:room,key:key,folder:TabletConstruction.folder)
        savedRoom = room.image.flatMap { UIImage(data:$0) }
        var images = [Int:CGImage]()
        for object in room.objects ?? [] where plan.editable.contains(object.index) {
          try Task.checkCancellation()
          let paint = try TabletPainting(data:room,key:key,object:object,folder:TabletPainting.folder)
          let row = plan.original[object.index]
          let rect = CGRect(x:0,y:0,width:CGFloat((row.fixedWidth ?? (row.vertical || row.size == nil ? 4 : 2))*8),
                            height:CGFloat((row.fixedHeight ?? (row.vertical ? 2 : 4))*8))
          guard let stamp = paint.image?.cropping(to:rect) else { throw CocoaError(.fileReadCorruptFile) }
          images[row.id] = stamp
          await Task.yield()
        }
        try Task.checkCancellation()
        stamps = images
        model = plan
      } catch is CancellationError { return }
      catch { failed = true }
    }
  }
}

private struct ConstructionCanvas: View {
  @Environment(\.studioPage) private var studioPage
  typealias Row = TabletConstruction.Placement
  let room: TabletLibraryData
  let stamps: [Int:CGImage]
  @Binding var model: TabletConstruction
  @State var selected: Int?
  let close: (() -> Void)?
  let savedRoom: UIImage?
  let local: CGImage?
  @State private var pending: Row?
  @State private var group = Set<Int>()
  @State private var shelf = [TabletConstruction.Stamp]()
  @State private var placing: TabletConstruction.Stamp?
  @State private var notice = ""
  @State private var reference = false
  @Environment(\.dismiss) private var dismiss
  @State private var confirmExit = false
  @State private var drag: StudioTouch?
  @State private var camera = StudioCamera()
  @State private var pan = false
  @State private var focused = false
  @State private var grid = true
  private func reviewRows(_ rows: [Row]) -> [[Int]] {
    rows.map { [$0.id, $0.source, $0.kind, $0.x, $0.y, $0.size ?? -1] }
  }
  private var active: Row? { model.rows.first { $0.id == selected && stamps[$0.source] != nil } }

  private func hits(_ point: CGPoint, _ step: CGFloat) -> [Row] {
    model.stream.reversed().filter { row in
      stamps[row.source] != nil && frame(row,step).contains(point)
    }
  }

  private func frame(_ row: Row, _ step: CGFloat) -> CGRect {
    CGRect(x:CGFloat(row.x)*step,y:CGFloat(row.y)*step,
           width:CGFloat(row.width)*step,height:CGFloat(row.height)*step)
  }

  private func target(_ value: StudioTouch, _ step: CGFloat) -> Row? {
    if var p = pending {
      p.x = Int(floor(value.location.x/step))
      p.y = Int(floor(value.location.y/step))
      return p
    }
    let choices = hits(value.startLocation,step)
    guard var p = choices.first(where:{ $0.id == selected }) ?? choices.first else { return nil }
    p.x += Int((value.translation.width/step).rounded())
    p.y += Int((value.translation.height/step).rounded())
    return p
  }

  private func finish(_ value: StudioTouch, _ step: CGFloat) {
    notice = ""
    if let placing {
      let x = Int(floor(value.location.x/step)), y = Int(floor(value.location.y/step))
      guard let added = model.paste(placing,x:x,y:y) else {
        notice = "Keep the entire stamp in bounds."
        return
      }
      group = added
      selected = added.min()
      self.placing = nil
      return
    }
    if pending == nil && max(abs(value.translation.width),abs(value.translation.height)) < max(step/2, 5 / value.step) {
      let choices = hits(value.startLocation,step)
      if let i = choices.firstIndex(where:{ $0.id == selected }) {
        selected = choices[(i+1) % choices.count].id
      } else { selected = choices.first?.id }
      return
    }
    guard let p = target(value,step) else { return }
    guard p.fits else { notice = "Keep the whole piece inside the room."; return }
    if let pending {
      selected = model.place(pending,x:p.x,y:p.y)
      self.pending = nil
    } else {
      selected = p.id
      if group.contains(p.id), let old = model.rows.first(where: { $0.id == p.id }) {
        if !model.shift(group,dx:p.x-old.x,dy:p.y-old.y) { notice = "Group stays inside the room." }
      } else {
        _ = model.move(p.id,x:p.x,y:p.y)
      }
    }
  }

  private func drawPiece(_ p: Row, step: CGFloat, in context: inout GraphicsContext) {
    guard let stamp = stamps[p.source] else { return }
    let image = Image(decorative:stamp,scale:1).interpolation(.none)
    var rect = frame(p,step)
    rect.size = CGSize(width:CGFloat(stamp.width)*step/8,height:CGFloat(stamp.height)*step/8)
    for _ in 0..<(p.size == nil ? 1 : p.repeats) {
      context.draw(image,in:rect)
      rect = rect.offsetBy(dx:p.vertical ? 0 : rect.width,dy:p.vertical ? rect.height : 0)
    }
  }

  // Only the saved composite is known beneath a moved object. Keep the actual
  // room visible, and mark the old rectangle instead of inventing floor pixels.
  private func vacated(_ box: CGRect, in context: inout GraphicsContext) {
    let path = Path(box)
    context.fill(path,with:.color(.black.opacity(0.75)))
    var stripes = Path()
    for i in stride(from:CGFloat.zero, to:box.width+box.height, by:7) {
      stripes.move(to:CGPoint(x:box.minX + max(0,i-box.height),y:box.minY + min(i,box.height)))
      stripes.addLine(to:CGPoint(x:box.minX + min(i,box.width),y:box.minY + max(0,i-box.width)))
    }
    context.stroke(stripes,with:.color(.orange.opacity(0.75)),lineWidth:1)
  }

  private var board: some View {
    StudioViewport(camera: $camera, size: CGSize(width:64,height:64), label: "Room construction canvas",
                   panOnly: pan || reference, pencilTap: { pan.toggle() }, touch: { value in
      switch value.phase {
      case .began, .moved: drag = value
      case .cancelled: drag = nil
      case .ended:
        drag = nil
        if !reference && !pan { finish(value,1) }
      }
    }) { context, view in
      let bounds = view.bounds, step = view.step, side = bounds.width
      let ghost = drag.flatMap { target($0,1) }
      context.fill(Path(bounds),with:.color(.black))
      if let local, !reference {
        context.draw(Image(decorative:local,scale:1).interpolation(.none),in:bounds)
      } else if let savedRoom {
        context.draw(Image(uiImage:savedRoom).interpolation(.none),in:bounds)
      }
      if reference { return }

      let rows = model.stream
      let current = Dictionary(uniqueKeysWithValues:rows.map { ($0.id,$0) })
      let holes = model.original.filter { current[$0.id] != $0 }.map { frame($0,step) }
      for box in holes { vacated(box,in:&context) }
      for p in rows where stamps[p.source] != nil {
        let box = frame(p,step)
        if savedRoom == nil || !model.original.indices.contains(p.id) || model.original[p.id] != p ||
            holes.contains(where:{ box.intersects($0) }) {
          drawPiece(p,step:step,in:&context)
        }
        if grid {
          context.stroke(Path(box),with:.color(.cyan.opacity(0.65)),lineWidth:1)
        }
      }
      for i in 0...64 where grid && (step >= 9 || i%8 == 0) {
        let t = CGFloat(i)*step
        var lines = Path()
        lines.move(to:CGPoint(x:t,y:0)); lines.addLine(to:CGPoint(x:t,y:side))
        lines.move(to:CGPoint(x:0,y:t)); lines.addLine(to:CGPoint(x:side,y:t))
        context.stroke(lines,with:.color(.white.opacity(i%8 == 0 ? 0.25 : 0.1)),lineWidth:0.75)
      }
      for member in model.rows where group.contains(member.id) {
        context.fill(Path(frame(member,step)),with:.color(.cyan.opacity(0.25)))
        context.stroke(Path(frame(member,step)),with:.color(.cyan),lineWidth:2)
      }
      if let active { context.stroke(Path(frame(active,step)),with:.color(.yellow),lineWidth:2) }
      if let placing, let drag {
        let x = Int(floor(drag.location.x)), y = Int(floor(drag.location.y))
        for p in model.resolve(placing,x:x,y:y) ?? [] {
          drawPiece(p,step:step,in:&context)
          context.stroke(Path(frame(p,step)),with:.color(.green),lineWidth:3)
        }
      } else if let ghost {
        let moving = previewGroup(ghost)
        let color: Color = moving.allSatisfy(\.fits) ? .cyan : .red
        for row in moving {
          drawPiece(row,step:step,in:&context)
          context.fill(Path(frame(row,step)),with:.color(color.opacity(0.22)))
          context.stroke(Path(frame(row,step)),with:.color(color),lineWidth:2)
        }
      }
    }
  }

  private func previewGroup(_ ghost: Row) -> [Row] {
    guard pending == nil, group.contains(ghost.id),
          let origin = model.rows.first(where: { $0.id == ghost.id }) else { return [ghost] }
    return model.rows.filter { group.contains($0.id) }.map { row in
      var copy = row
      copy.x += ghost.x - origin.x
      copy.y += ghost.y - origin.y
      return copy
    }
  }

  private func nudge(_ p: Row, _ dx: Int, _ dy: Int) {
    let ids = group.contains(p.id) ? group : [p.id]
    notice = model.shift(ids, dx:dx, dy:dy) ? "" : "Keep the whole selection inside the room."
  }

  @discardableResult private func save() -> Bool {
    do {
      try model.save()
      notice = "Draft saved on this device."
      confirmExit = false
      return true
    } catch {
      notice = "Save failed. Check for a newer draft."
      return false
    }
  }

  private func resetTools() {
    pending = nil
    placing = nil
    group.removeAll()
    notice = ""
  }

  @ViewBuilder private var selectionTools: some View {
    if let native = model.manifest {
      Text(native.kitName ?? native.profile.replacingOccurrences(of:"_",with:" ").capitalized)
        .font(.caption).foregroundStyle(.secondary)
      if let p = active {
        let record = native.rows[p.source]
        Text("Source #\(record.index) · List \(record.layer) · Raw \(record.size)").font(.caption)
        if let slug = record.slug { Text(slug + " " + (record.parameter ?? "")) }
        Button(group.contains(p.id) ? "Deselect #\(p.id)" : "Add #\(p.id) to selection") {
          if !group.insert(p.id).inserted { group.remove(p.id) }
        }
      }
      if !group.isEmpty {
        Button {
          do {
            let stamp = try model.copy(group)
            shelf.insert(stamp,at:0)
            notice = "Copied to stamps. Open a compatible room to paste."
          } catch { notice = "Couldn’t save this selection." }
        } label: { Label("Copy \(group.count) to stamps",systemImage:"doc.on.doc") }
        .disabled(group.count > 128)
        Button("Clear selection") { group.removeAll() }
      }
      if let placing {
        Text("Tap the top left to paste " + placing.title)
        Button("Cancel paste") { self.placing = nil }
      } else if !shelf.isEmpty {
        DisclosureGroup {
          ForEach(shelf) { item in
            Button {
              resetTools()
              placing = item
            } label: {
              Text(item.title + " · " + String(item.id.uuidString.prefix(4)))
                .frame(maxWidth:.infinity,minHeight:44,alignment:.leading)
            }.disabled(model.resolve(item,x:0,y:0) == nil)
          }
        } label: { Label("Paste stamp",systemImage:"doc.on.clipboard").frame(minHeight:44) }
        Text("Requires the same save, wall kit and matching pieces on each list.").font(.caption)
      }
    } else {
      Text("Refresh the room from Mac for native sizes, layers and stamps.").font(.caption)
    }
  }

  @ViewBuilder private var catalog: some View {
    if let native = model.manifest {
      DisclosureGroup("Custom and expanded (\(native.catalog.count))") {
        ForEach(native.catalog.indices,id:\.self) { i in
          let item = native.catalog[i]
          let code = String(format:"$%03X",item.id)
          VStack(alignment:.leading) {
            Text(item.name + " · " + code)
            Text(item.slug ?? "Subtype \(item.param ?? 0)").font(.caption)
            let matches = model.original.filter { p in
              let r = native.rows[p.source]
              guard stamps[p.id] != nil else { return false }
              return item.family == "expanded" ? r.expanded == item.id : (p.kind == item.id && r.size == item.param)
            }
            if matches.isEmpty {
              Label("No validated placement here",systemImage:"lock").font(.caption)
            }
            ForEach(matches) { p in
              Button("Place " + (native.rows[p.source].parameter ?? item.name)) {
                resetTools()
                pending = p
              }.disabled(reference)
            }
          }
        }
      }
      DisclosureGroup("Protected placements") {
        ForEach(model.original.filter { !model.editable.contains($0.id) }) { p in
          let r = native.rows[p.source]
          Text("#\(p.id) " + (room.objects?[p.source].name ?? "") + " · List \(r.layer) · Raw \(r.size)")
          if let note = r.interaction { Text(note).font(.caption) }
        }
      }
    }
  }

  private var controls: some View {
    ScrollView {
      VStack(alignment:.leading,spacing:12) {
        if !notice.isEmpty { Text(notice).font(.callout).accessibilityIdentifier("studio.message").id("notice") }
        if !model.dirty && model.rows != model.original {
          HStack {
            TabletMacReview(key:model.key,original:reviewRows(model.original),rows:reviewRows(model.rows),message:$notice)
            Spacer(minLength:4)
            if let studioPage {
              StudioMacButton(page:studioPage,target:model.key).labelStyle(StudioMacLabel(compact:true))
            }
          }
        } else if let studioPage { StudioMacButton(page:studioPage,target:model.key) }
        if reference {
          Label("Original room · Editing paused", systemImage:"lock").font(.callout)
        }
        if placing != nil {
          EmptyView()
        } else if let pending {
          Text("Tap to place #\(pending.source) from its top left.")
          Button("Cancel placement") { self.pending = nil }
        } else if let p = active {
          Text("\(room.objects?[p.source].name ?? "Piece") · #\(p.id)")
          Text("Tile (\(p.x), \(p.y)) · \(p.width) × \(p.height)").monospacedDigit()
          HStack {
            Stepper("X \(p.x)", onIncrement: { nudge(p,1,0) }, onDecrement: { nudge(p,-1,0) })
            Stepper("Y \(p.y)", onIncrement: { nudge(p,0,1) }, onDecrement: { nudge(p,0,-1) })
          }.disabled(reference)
          if p.size != nil {
            StudioChoices(title:"Repeats",values:TabletConstruction.counts,
                          selected:Binding(get:{ p.repeats },set:{ n in
              notice = model.resize(p.id,count:n) ? "" : "That length won’t fit here."
            })) { String($0) }.disabled(reference)
          }
          HStack {
            Button("Duplicate") { pending = p; notice = "" }
            Button("Remove",role:.destructive) { _ = model.remove(p.id); group.remove(p.id); selected = nil; notice = "" }
          }.disabled(reference)
        } else { Text("Tap to select or cycle overlaps. Drag to move.") }
        selectionTools.disabled(reference || pending != nil)
        NavigationLink {
          TabletRoomShapes(room:room,key:model.key,placements:model.rows)
        } label: {
          Label("Room shapes",systemImage:"square.on.circle").frame(minHeight:44)
        }.disabled(room.art?.assembly == nil || !room.matches(model.key))
        Text("Cyan outlines mark movable pieces. Stripes mark previous positions until the Mac renders the room.")
          .font(.caption).foregroundStyle(.secondary)
        Divider()
        catalog
        Text("Room pieces").font(.headline)
        ForEach(model.original.filter { stamps[$0.id] != nil }) { p in
          Button {
            resetTools()
            pending = p
          } label: {
            HStack {
              if let stamp = stamps[p.id] {
                Image(decorative:stamp,scale:1).interpolation(.none).resizable()
                  .scaledToFit().frame(width:48,height:48).background(.black)
              }
              Text("\(room.objects?[p.source].name ?? "Piece") #\(p.source) · \(p.width)×\(p.height)")
            }
          }.disabled(reference)
        }
      }.buttonStyle(.bordered).frame(maxWidth:.infinity,alignment:.leading).padding(12)
    }
  }

  private func leave() {
    if let close { close() } else { dismiss() }
  }

  var body: some View {
    VStack(spacing:0) {
      if confirmExit {
        StudioExitBar(save: { if save() { leave() } }, discard: leave, cancel: { confirmExit = false })
      }
      StudioLayout(focused:focused) {
        board
      } tools: {
        StudioToolStrip {
          Button(pan ? "Move" : "Pan", systemImage:pan ? "arrow.up.and.down.and.arrow.left.and.right" : "hand.draw") {
            pan.toggle()
          }.disabled(reference).labelStyle(.iconOnly)
            .foregroundStyle(pan ? Color.studioAccent : .primary)
          StudioZoomTools(camera:$camera,focused:$focused,grid:$grid)
          Button(reference ? "Edit" : "Original", systemImage:"rectangle.on.rectangle") { reference.toggle() }
            .labelStyle(.iconOnly).foregroundStyle(reference ? Color.studioAccent : .primary)
        }
      } inspector: {
        ScrollViewReader { reader in
          controls.onChange(of:model.dirty) { _, changed in
            if !changed && !notice.isEmpty { reader.scrollTo("notice",anchor:.top) }
          }
        }
      }
    }
    .onAppear {
      do { shelf = try model.stamps() }
      catch { notice = "Saved stamps could not be read. Files kept." }
    }
    .onChange(of:pending?.id) { _, value in if value != nil { pan = false } }
    .onChange(of:placing?.id) { _, value in if value != nil { pan = false } }
    .onChange(of:model.dirty) { _, dirty in if !dirty { confirmExit = false } }
    .navigationBarTitleDisplayMode(.inline)
    .navigationBarBackButtonHidden(model.dirty)
    .interactiveDismissDisabled(model.dirty)
    .toolbar {
      if model.dirty || close != nil {
        ToolbarItem(placement:.topBarLeading) {
          Button("Back",systemImage:"chevron.backward") {
            if model.dirty { confirmExit = true } else { leave() }
          }
        }
      }
      StudioHistory(dirty:model.dirty,canUndo:model.canUndo && !reference,canRedo:model.canRedo && !reference,
                    undo:{ model.undo(); resetTools() },redo:{ model.redo(); resetTools() },save:{ save() })
    }
  }
}
