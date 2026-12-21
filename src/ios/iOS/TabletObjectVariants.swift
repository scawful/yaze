import Foundation
import CryptoKit
import SwiftUI

struct VariantCatalog: Decodable {
  struct Entry: Codable, Equatable, Identifiable {
    let index, object, x, y, size: Int
    let name, origin: String
    let expanded: Bool
    let number, param, flags: Int?
    let slug: String?
    let compiled: Bool?
    var id: Int { index }
    var valid: Bool {
      if expanded {
        guard let number, let param, let flags, let slug else { return false }
        return (1...4095).contains(number) && (0...255).contains(param) &&
          (0...255).contains(flags) && !slug.isEmpty
      }
      return number == nil && param == nil && flags == nil && slug == nil
    }
  }
  struct Definition: Decodable, Identifiable {
    let number: Int
    let slug, name, kind, category: String
    let compiled: Bool
    let tags, options: [String]
    var id: Int { number }
  }
  let entries: [Entry]
  let definitions: [Definition]

  func matches(_ data: TabletLibraryData) -> Bool {
    guard let objects = data.objects, entries.count == objects.count,
          Set(definitions.map(\.id)).count == definitions.count else { return false }
    return entries.enumerated().allSatisfy { i,e in
      let o = objects[i]
      return e.valid && e.index == i && o.index == i && e.object == o.id && e.x == o.x && e.y == o.y
    }
  }
}

struct ObjectVariantSource: Codable, Equatable {
  struct Binding: Codable, Equatable {
    let x, y, layer, flip, row, slot, character, sheet: Int
    let dma: Bool
    let window, hash: String
    let upper: [Int]
  }
  struct Frame: Codable, Equatable {
    let number: Int
    let merge: Int?
    let tiles: [Int]
    let colors: [Int:[Int]]
    let priorities: [Bool?]
  }
  struct Step: Codable, Equatable {
    let frame, milliseconds: Int
  }
  let room: TabletLibraryKey
  let entry: VariantCatalog.Entry
  let bindings: [Binding]
  let frames: [Frame]
  let source: String
  let maskObject, formCondition, customAsset: String?
  let authored: Bool?
  let sequence: [Step]?

  func matches(_ art: TabletPainting) -> Bool {
    let dma = bindings.contains(where: \.dma)
    guard entry.valid, room == art.room, entry.index == art.occurrence,
          source.count == 64, source.allSatisfy(\.isHexDigit),
          !bindings.isEmpty, bindings.count == art.cells.count else { return false }
    if authored == true {
      guard !dma, customAsset != nil, (2...64).contains(frames.count) else { return false }
    } else if frames.count != (dma ? 3 : 1) { return false }
    if let sequence {
      guard (1...256).contains(sequence.count), sequence.allSatisfy({
        frames.indices.contains($0.frame) && (1...60000).contains($0.milliseconds)
      }) else { return false }
    }
    for (n,frame) in frames.enumerated() {
      guard frame.number == n, frame.tiles.count == bindings.count,
            frame.priorities.count == bindings.count,
            frame.colors.values.allSatisfy({ $0.count == 16 && $0.allSatisfy { (0...32767).contains($0) } })
      else { return false }
      for (i,b) in bindings.enumerated() {
        let c = art.cells[i], link = art.bindings[c.page], p = link.page
        let tile = frame.tiles[i]
        guard b.x == c.x, b.y == c.y, b.layer == c.layer, b.flip == c.flip, b.row == p.row,
              b.slot == p.slot, b.window == p.window, b.hash == link.digest, b.sheet == p.sheet,
              b.upper == (p.upper ?? []), b.dma == (p.frame != nil), (0..<64).contains(tile),
              let colors = frame.colors[b.row], colors[0] == p.colors[0] else { return false }
        if n == 0 && (colors != p.colors || tile != c.tile) { return false }
        if b.dma {
          guard p.frame == 0, [6,7].contains(b.slot),
                b.character == (b.slot == 6 ? 432 : 448) + c.tile%16,
                tile == n*16+c.tile%16 else { return false }
        } else {
          guard b.character == b.slot*64+c.tile, !(432..<464).contains(b.slot*64+tile),
                authored == true || tile == c.tile else { return false }
        }
      }
    }
    return true
  }
}

// Immutable native sheets. Local patches are scoped to one frame and either
// one placed cell or all uses of its exact sheet and Tile8 in that frame.
struct ObjectVariantPlan {
  struct Change: Codable, Equatable {
    var pixels: Data?
    var high: Bool?
    var row: Int?
    var hidden = false
    var independent = false
  }
  struct PaintFocus: Codable, Equatable {
    let frame, cell, ink: Int
  }
  struct Draft: Codable, Equatable {
    var frames = [Int:[Int:Change]]()
    var x, y: Int
    var placement = false
    var lastPaint: PaintFocus?
  }
  struct Record: Codable {
    let source: ObjectVariantSource
    let draft: Draft
  }
  let source: ObjectVariantSource
  let art: TabletPainting
  private(set) var draft: Draft
  private let url: URL
  private var baseline: Data?
  private var past = [Draft]()
  private var future = [Draft]()
  var canUndo: Bool { !past.isEmpty }
  var canRedo: Bool { !future.isEmpty }

  init(source: ObjectVariantSource, art: TabletPainting, folder: URL) throws {
    guard source.matches(art) else { throw CocoaError(.fileReadCorruptFile) }
    self.source = source
    self.art = art
    draft = Draft(x:art.left,y:art.top)
    url = folder.appendingPathComponent(art.room.version)
      .appendingPathComponent("\(art.room.id)-\(art.room.variant)-\(art.occurrence).json")
    baseline = try Self.read(url)
    if let baseline {
      let record = try JSONDecoder().decode(Record.self,from:baseline)
      guard record.source == source, valid(record.draft) else { throw CocoaError(.fileReadCorruptFile) }
      draft = record.draft
    }
  }

  private static func read(_ url: URL) throws -> Data? {
    do { return try Data(contentsOf:url) }
    catch CocoaError.fileReadNoSuchFile { return nil }
  }

  func binding(_ i: Int) -> TabletPainting.Binding { art.bindings[art.cells[i].page] }
  func edit(_ frame: Int, _ i: Int) -> Change { draft.frames[frame]?[i] ?? Change() }

  private func valid(_ next: Draft) -> Bool {
    guard (0...(64-art.width/8)).contains(next.x), (0...(64-art.height/8)).contains(next.y)
    else { return false }
    if let focus = next.lastPaint {
      guard source.frames.indices.contains(focus.frame), art.cells.indices.contains(focus.cell),
            (0...binding(focus.cell).limit).contains(focus.ink) else { return false }
    }
    for (frame,changes) in next.frames {
      guard source.frames.indices.contains(frame) else { return false }
      for (i,change) in changes {
        guard art.cells.indices.contains(i) else { return false }
        if let bytes = change.pixels {
          guard bytes.count == 64, bytes.allSatisfy({ $0 <= binding(i).limit }) else { return false }
        }
        if let row = change.row, source.frames[frame].colors[row] == nil { return false }
        if change.high != nil && source.frames[frame].priorities[i] == nil { return false }
      }
    }
    return true
  }

  private mutating func save(_ next: Draft) throws {
    guard valid(next) else { throw CocoaError(.fileWriteInvalidFileName) }
    guard try Self.read(url) == baseline else { throw CocoaError(.fileWriteFileExists) }
    let data = try JSONEncoder().encode(Record(source:source,draft:next))
    try FileManager.default.createDirectory(at:url.deletingLastPathComponent(),withIntermediateDirectories:true)
    try data.write(to:url,options:.atomic)
    baseline = data
    draft = next
  }

  private mutating func commit(_ next: Draft) throws {
    guard draft != next else { return }
    let old = draft
    try save(next)
    past.append(old)
    if past.count > 64 { past.removeFirst() }
    future.removeAll()
  }
  mutating func undo() throws {
    guard let previous = past.last else { return }
    let old = draft
    try save(previous)
    past.removeLast()
    future.append(old)
  }
  mutating func redo() throws {
    guard let next = future.last else { return }
    let old = draft
    try save(next)
    future.removeLast()
    past.append(old)
  }
  mutating func place(x: Int, y: Int) throws {
    var next = draft
    next.x = x
    next.y = y
    next.placement = true
    try commit(next)
  }

  func tile(_ frame: Int, _ i: Int) -> Data {
    if let patch = edit(frame,i).pixels { return patch }
    let tile = source.frames[frame].tiles[i]
    let sheet = art.original[binding(i).key]!
    return Data((0..<64).map { (p: Int) -> UInt8 in
      let line = tile/16*8 + p/8
      return sheet[line*128 + tile%16*8 + p%8]
    })
  }

  func linked(_ frame: Int, _ i: Int) -> [Int] {
    let tiles = source.frames[frame].tiles
    return art.cells.indices.filter {
      $0 == i || (!edit(frame,$0).independent && tiles[$0] == tiles[i] && binding($0).key == binding(i).key)
    }
  }

  mutating func change(_ frame: Int, _ i: Int, _ transform: (inout Change) -> Void) throws {
    guard source.frames.indices.contains(frame), art.cells.indices.contains(i) else {
      throw CocoaError(.fileReadCorruptFile)
    }
    var next = draft
    var value = edit(frame,i)
    transform(&value)
    if value.independent != edit(frame,i).independent {
      if value.independent { value.pixels = tile(frame,i) }
      else {
        let other = linked(frame,i).first { $0 != i }
        value.pixels = other.flatMap { edit(frame,$0).pixels }
      }
    }
    next.frames[frame,default:[:]][i] = value
    try commit(next)
  }

  mutating func paint(_ frame: Int, _ i: Int, pixel: Int, ink: Int) throws {
    guard source.frames.indices.contains(frame), art.cells.indices.contains(i),
          (0..<64).contains(pixel), (0...binding(i).limit).contains(ink)
    else { throw CocoaError(.fileReadCorruptFile) }
    var next = draft
    // Keep the tapped occurrence, even when a linked tile is mirrored elsewhere.
    next.lastPaint = PaintFocus(frame:frame,cell:i,ink:ink)
    for at in edit(frame,i).independent ? [i] : linked(frame,i) {
      var change = edit(frame,at), bytes = tile(frame,at)
      bytes[pixel] = UInt8(ink)
      change.pixels = bytes
      next.frames[frame,default:[:]][at] = change
    }
    try commit(next)
  }

  func color(_ frame: Int, _ i: Int, _ ink: Int) -> UInt32 {
    guard ink != 0 else { return 0 }
    let f = source.frames[frame], b = binding(i)
    let row = edit(frame,i).row ?? b.page.row
    return TabletPainting.rgba(f.colors[row]![b.color(ink,tile:f.tiles[i])])
  }

  // Object-local composition. Priority is shown separately when the native
  // final tile cannot be attributed, never recovered from a covering write.
  func raster(_ frame: Int, layers: Int = 3) -> [UInt32] {
    var pixels = [UInt32](repeating:0,count:art.width*art.height)
    var lower = [Int:Int]()
    for (i,c) in art.cells.enumerated() where c.layer == 1 { lower[c.y*64+c.x] = i }
    for i in art.cells.indices.reversed() {
      let c = art.cells[i]
      guard layers & (c.layer == 1 ? 2 : 1) != 0, !edit(frame,i).hidden else { continue }
      let bytes = tile(frame,i)
      let sample = source.frames[frame]
      var behind = false
      if c.layer != 1, let j = lower[c.y*64+c.x], let mode = sample.merge,
         let a = edit(frame,i).high ?? sample.priorities[i],
         let b = edit(frame,j).high ?? sample.priorities[j] {
        behind = mode&1 == 0 && (a == b ? mode&2 != 0 : b)
      }
      for y in 0..<8 {
        for x in 0..<8 {
          let at = (c.flip & 2 == 0 ? y : 7-y)*8 + (c.flip & 1 == 0 ? x : 7-x)
          let ink = Int(bytes[at])
          if ink > 0 {
            let pos = ((c.y-art.top)*8+y)*art.width+(c.x-art.left)*8+x
            if !behind || pixels[pos] == 0 { pixels[pos] = color(frame,i,ink) }
          }
        }
      }
    }
    return pixels
  }
}

// MARK: - Catalog
struct TabletObjectVariants: View {
  let client: YazePencilClient
  let page: Int
  let enabled: Bool
  let room: TabletLibraryData
  let key: TabletLibraryKey
  let focus: Int?
  @State private var catalog: VariantCatalog?
  @State private var selected: VariantCatalog.Entry?
  @State private var search = ""
  @State private var error: String?

  private func request(_ index: Int?) async throws -> Data {
    struct Query: Encodable { let room: TabletLibraryKey; let index: Int? }
    struct Request: Encodable { let anchor: String; let objectVariants: Query }
    guard enabled, client.offline, client.area == page, room.matches(key) else {
      throw CocoaError(.fileReadNoPermission)
    }
    let request = Request(anchor:try TabletWorldPage.source(page).base,objectVariants:.init(room:key,index:index))
    return try await client.call("world",body:JSONEncoder().encode(request),pageID:page)
  }

  private func load() async {
    struct Response: Decodable { let room: TabletLibraryKey; let catalog: VariantCatalog }
    do {
      let data = try await request(nil)
      let reply = try JSONDecoder().decode(Response.self,from:data)
      guard reply.room == key, reply.catalog.matches(room) else { throw CocoaError(.fileReadCorruptFile) }
      catalog = reply.catalog
      if let focus { selected = reply.catalog.entries.first { $0.index == focus } }
      error = nil
    } catch { self.error = "Object catalog unavailable. Refresh this room with its paired Mac." }
  }

  private func plan(_ entry: VariantCatalog.Entry) async throws -> ObjectVariantPlan {
    struct Response: Decodable { let descriptor: ObjectVariantSource }
    let data = try await request(entry.index)
    let source = try JSONDecoder().decode(Response.self,from:data).descriptor
    guard source.entry == entry, source.room == key, let objects = room.objects,
          objects.indices.contains(entry.index) else { throw CocoaError(.fileReadCorruptFile) }
    let art = try TabletPainting(data:room,key:key,object:objects[entry.index],folder:TabletPainting.folder)
    return try ObjectVariantPlan(source:source,art:art,
      folder:URL.applicationSupportDirectory.appendingPathComponent("Yaze/ObjectVariants"))
  }

  private func matches(_ text: String) -> Bool {
    search.isEmpty || text.localizedCaseInsensitiveContains(search)
  }

  var body: some View {
    Group {
      if let catalog {
        List {
          Section("Room placements") {
            ForEach(catalog.entries) { e in
              if matches("\(e.name) \(e.slug ?? "") \(e.origin) #\(e.index)") {
                Button { selected = e } label: {
                  VStack(alignment:.leading) {
                    Text("#\(e.index) · \(e.name)")
                    Text(e.slug ?? e.origin).font(.caption)
                  }.frame(minHeight:44)
                }
              }
            }
          }
          Section("Oracle expanded catalog") {
            if catalog.definitions.isEmpty { Text("Expanded definitions unavailable.") }
            ForEach(catalog.definitions) { d in
              if matches(([d.name,d.slug,d.category] + d.tags).joined(separator:" ")) {
                DisclosureGroup(d.name) {
                  Text("\(d.slug) · \(d.kind) · \(d.compiled ? "Compiled" : "Catalog only")")
                  Text(([d.category] + d.tags + d.options).joined(separator:" · "))
                  let uses = catalog.entries.filter { $0.number == d.number && $0.slug == d.slug }
                  if uses.isEmpty { Text("No traced placement in this room.") }
                  ForEach(uses) { e in Button("Open placement #\(e.index)") { selected = e } }
                }
              }
            }
          }
        }.searchable(text:$search,prompt:"Object, slug, tag or placement")
      } else if let error {
        VStack { Text(error); Button("Retry") { Task { await load() } } }
      } else { ProgressView("Reading dungeon objects…") }
    }.navigationTitle("Object variants").task { if catalog == nil { await load() } }
      .sheet(item:$selected) { entry in
        NavigationStack {
          VariantDetail(entry:entry,room:room,load:{ try await plan(entry) })
            .toolbar { Button("Done") { selected = nil } }
        }
      }
  }
}

private struct VariantDetail: View {
  let entry: VariantCatalog.Entry
  let room: TabletLibraryData
  let load: () async throws -> ObjectVariantPlan
  @State private var model: ObjectVariantPlan?
  @State private var problem: String?
  @State private var frame = 0
  @State private var cell = 0
  @State private var layers = 3
  @State private var ink = 1
  @State private var playing = false

  private func edit(_ change: (inout ObjectVariantPlan) throws -> Void) {
    guard var next = model else { return }
    do {
      try change(&next)
      model = next
      problem = nil
    } catch { problem = "Draft unchanged. Check placement bounds or reopen the current source." }
  }

  private func playback() async {
    guard playing, let steps = model?.source.sequence else { return }
    while !Task.isCancelled {
      for step in steps {
        guard !Task.isCancelled else { return }
        frame = step.frame
        do { try await Task.sleep(for:.milliseconds(step.milliseconds)) } catch { return }
      }
    }
  }

  private func swatch(_ word: UInt32) -> Color {
    Color(.sRGB,red:Double(word&255)/255,green:Double((word>>8)&255)/255,
          blue:Double((word>>16)&255)/255,opacity:word == 0 ? 0 : 1)
  }

  private func preview(_ m: ObjectVariantPlan) -> some View {
    let art = m.art, source = m.source
    return VStack(alignment:.leading,spacing:10) {
      Text("#\(entry.index) · \(entry.slug ?? entry.origin)").font(.headline)
      if entry.expanded {
        Text("Expanded · parameter \(entry.param ?? 0) · flags \(entry.flags ?? 0)")
        if entry.compiled != true { Text("Compilation unconfirmed. Proposal only.") }
      }
      if let asset = source.customAsset { Text("Custom asset · \(asset)") }
      Text("Mask object · \(source.maskObject ?? "Unspecified")")
      Text("Required form · \(source.formCondition ?? "Unspecified")")
      Picker("Visible layers",selection:$layers) {
        Text("Both").tag(3); Text("BG1").tag(1); Text("BG2").tag(2)
      }.pickerStyle(.segmented)
      if source.frames.count > 1 {
        Stepper("Frame \(frame + 1) of \(source.frames.count)",value:$frame,in:0...(source.frames.count-1))
          .disabled(playing)
        if source.sequence != nil {
          Button(playing ? "Pause" : "Play supplied sequence") { playing.toggle() }
        } else { Text("Scrub only. No timing or playback order supplied.") }
      } else { Text("Static trace · one frame") }
      if let cg = studioImage(m.raster(frame,layers:layers),art.width,art.height) {
        Image(decorative:cg,scale:1).resizable().interpolation(.none).scaledToFit()
          .overlay {
            GeometryReader { proxy in
              let w = proxy.size.width/CGFloat(art.width/8), h = proxy.size.height/CGFloat(art.height/8)
              let c = art.cells[cell]
              Rectangle().stroke(Color.orange,lineWidth:2).frame(width:w,height:h)
                .position(x:(CGFloat(c.x-art.left)+0.5)*w,y:(CGFloat(c.y-art.top)+0.5)*h)
              Color.clear.contentShape(Rectangle()).onTapGesture { point in
                guard w > 0, h > 0 else { return }
                let hits = art.cells.indices.filter { i in
                  let target = art.cells[i]
                  return target.x == art.left+Int(point.x/w) && target.y == art.top+Int(point.y/h)
                    && layers & (target.layer == 1 ? 2 : 1) != 0
                }
                if let first = hits.first {
                  cell = hits.first { $0 > cell } ?? first
                  ink = min(ink,m.binding(cell).limit)
                }
              }
            }
          }.frame(maxWidth:.infinity,maxHeight:300).background(.quaternary)
          .accessibilityLabel("Selected object. Tap overlapping cells to cycle layers.")
      }
      Text("Isolated object preview. Room color math and later writes are excluded.").font(.footnote)
    }
  }

  private func editor(_ m: ObjectVariantPlan) -> some View {
    let b = m.binding(cell), sample = m.source.frames[frame]
    let current = m.edit(frame,cell), tile = m.tile(frame,cell)
    let source = m.source.bindings[cell]
    return VStack(alignment:.leading,spacing:12) {
      Stepper("Cell \(cell+1) of \(m.art.cells.count)",value:Binding(get:{ cell },set:{
        cell = $0
        ink = min(ink,m.binding(cell).limit)
      }),in:0...(m.art.cells.count-1))
      Text(String(format:"%@ · sheet $%02X · slot %d · Tile8 $%02X · BG%d",source.window,
                  source.sheet,source.slot,sample.tiles[cell],source.layer == 1 ? 2 : 1))
      if source.dma { Text("Animation source \(source.slot == 6 ? 8 : 9)") }
      Picker("Palette row",selection:Binding(get:{ current.row ?? source.row },set:{ row in
        edit { try $0.change(frame,cell) { $0.row = row } }
      })) {
        ForEach(sample.colors.keys.sorted(),id:\.self) { row in Text("Row \(row)").tag(row) }
      }
      if let high = current.high ?? sample.priorities[cell] {
        Toggle("High priority",isOn:Binding(get:{ high },set:{ value in
          edit { try $0.change(frame,cell) { $0.high = value } }
        }))
      } else { Text("Priority unavailable for this write.") }
      Toggle("Mask this cell on its layer",isOn:Binding(get:{ current.hidden },set:{ value in
        edit { try $0.change(frame,cell) { $0.hidden = value } }
      }))
      Toggle("Independent Tile8 copy",isOn:Binding(get:{ current.independent },set:{ value in
        edit { try $0.change(frame,cell) { $0.independent = value } }
      }))
      Text(current.independent ? "Only this cell. Relinking discards its independent pixels." :
             "Linked to \(m.linked(frame,cell).count) cells in this frame.")
      LazyVGrid(columns:[GridItem(.adaptive(minimum:46))]) {
        ForEach(0...b.limit,id:\.self) { n in
          Button { ink = n } label: {
            VStack {
              RoundedRectangle(cornerRadius:5).fill(swatch(m.color(frame,cell,n))).frame(height:26)
              Text(n == 0 ? "Erase" : String(n))
            }.padding(3).overlay(RoundedRectangle(cornerRadius:6).stroke(Color.accentColor,lineWidth:ink == n ? 3 : 0))
          }.buttonStyle(.plain)
        }
      }
      Text("Source pixels · before placement flips")
      LazyVGrid(columns:Array(repeating:GridItem(.flexible(),spacing:2),count:8),spacing:2) {
        ForEach(0..<64,id:\.self) { p in
          Button { edit { try $0.paint(frame,cell,pixel:p,ink:ink) } } label: {
            Rectangle().fill(swatch(m.color(frame,cell,Int(tile[p])))).aspectRatio(1,contentMode:.fit)
              .background(.quaternary).overlay(Rectangle().stroke(.secondary,lineWidth:0.4))
          }.buttonStyle(.plain).accessibilityLabel("Pixel \(p%8), \(p/8), ink \(tile[p])")
        }
      }.frame(maxWidth:420)
    }
  }

  private func placement(_ m: ObjectVariantPlan) -> some View {
    VStack(alignment:.leading,spacing:8) {
      Text("Placement draft · \(m.draft.x), \(m.draft.y)").font(.headline)
      Text("Tap a destination for the top-left tile. The original remains in the snapshot.")
      #if canImport(UIKit)
      if let bytes = room.image, let base = UIImage(data:bytes),
         let cg = studioImage(m.raster(frame,layers:layers),m.art.width,m.art.height) {
        Image(uiImage:base).resizable().interpolation(.none).aspectRatio(1,contentMode:.fit)
          .overlay {
            GeometryReader { proxy in
              let unit = proxy.size.width/64
              Image(decorative:cg,scale:1).resizable().interpolation(.none)
                .frame(width:unit*CGFloat(m.art.width/8),height:unit*CGFloat(m.art.height/8))
                .overlay(Rectangle().stroke(.orange,lineWidth:2))
                .offset(x:unit*CGFloat(m.draft.x),y:unit*CGFloat(m.draft.y))
              Color.clear.contentShape(Rectangle()).onTapGesture { point in
                guard unit > 0 else { return }
                edit { try $0.place(x:Int(point.x/unit),y:Int(point.y/unit)) }
              }
            }
          }
      }
      #endif
      Button(m.draft.placement ? "Placement saved locally" : "Save at current position") {
        edit { try $0.place(x:m.draft.x,y:m.draft.y) }
      }.disabled(m.draft.placement)
    }
  }

  var body: some View {
    ScrollView {
      VStack(alignment:.leading,spacing:16) {
        if let problem { Text(problem).foregroundStyle(.secondary) }
        if let model {
          Text("Local proposal · Original sheets and room stay unchanged.").font(.footnote.bold())
          preview(model)
          Group {
            HStack {
              Button("Undo") { edit { try $0.undo() } }.disabled(!model.canUndo)
              Button("Redo") { edit { try $0.redo() } }.disabled(!model.canRedo)
            }.buttonStyle(.bordered)
            editor(model)
            placement(model)
          }.disabled(playing)
        } else if problem == nil { ProgressView("Resolving native frames…") }
      }.padding()
    }.navigationTitle(entry.name).task(id:playing) { await playback() }
      .task {
        guard model == nil else { return }
        do {
          let loaded = try await load()
          if let focus = loaded.draft.lastPaint {
            frame = focus.frame
            cell = focus.cell
            ink = focus.ink
          }
          model = loaded
        }
        catch { problem = "Missing or changed frame, artwork or descriptor. Reopen the source room. Existing drafts are preserved." }
      }
  }
}
