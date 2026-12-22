import Foundation
import CryptoKit
import SwiftUI

// A resolved palette belongs to one snapshot and entrance. Equal RGB values
// or equal room header references alone do not establish shared ownership.
struct TabletPalette {
  typealias Rows = [Int:[Int]]
  struct Source: Codable, Equatable {
    let key: TabletLibraryKey
    let header: Int?
    let resolved: Int
    let rows: Rows
  }
  private struct Draft: Codable {
    let source: Source
    var alternatives: [Rows]
  }
  struct Slot: Hashable {
    let row, ink: Int
  }
  let source: Source
  let painting: TabletPainting
  let uses: [Slot:Set<Int>]
  private let file: URL
  private var baseline: Data?
  private var draft: Draft
  private var undoStack = [[Rows]]()
  private var redoStack = [[Rows]]()
  var canUndo: Bool { !undoStack.isEmpty }
  var canRedo: Bool { !redoStack.isEmpty }
  func rows(_ alternative: Int) -> Rows { draft.alternatives[alternative] }

  init(room: TabletLibraryData, painting: TabletPainting, folder: URL) throws {
    guard room.matches(painting.room), let art = room.art, art.palette >= 0,
          let assembly = art.assembly, art.pages.count == painting.bindings.count
    else { throw CocoaError(.fileReadCorruptFile) }
    self.painting = painting
    var rows = Rows()
    for page in art.pages {
      guard page.colors.count == 16, page.colors.allSatisfy({ (0...32767).contains($0) }),
            rows[page.row] == nil || rows[page.row] == page.colors,
            page.frame.map({ (0...2).contains($0) }) ?? true
      else { throw CocoaError(.fileReadCorruptFile) }
      rows[page.row] = page.colors
    }
    let origin = Source(key:painting.room,header:room.palette,resolved:art.palette,rows:rows)
    source = origin
    // Count assembled placements before room overdraw. Discard superseded
    // tile writes and resolve source inks through the same 3bpp half mapping.
    var found = [Slot:Set<Int>]()
    for (index, cells) in assembly.enumerated() {
      var seen = Set<Int>()
      for cell in cells.reversed() {
        guard painting.bindings.indices.contains(cell.page), (0..<64).contains(cell.tile),
              (0..<64).contains(cell.x), (0..<64).contains(cell.y),
              (0...3).contains(cell.flip), (0...2).contains(cell.layer)
        else { throw CocoaError(.fileReadCorruptFile) }
        guard seen.insert((cell.layer == 1 ? 4096 : 0)+cell.y*64+cell.x).inserted else { continue }
        let binding = painting.bindings[cell.page]
        let pixels = painting.pixels[binding.key]!
        var mask = 0
        for i in 0..<64 {
          let raw = Int(pixels[cell.offset(i%8,i/8)])
          guard raw <= binding.limit else { throw CocoaError(.fileReadCorruptFile) }
          let ink = binding.color(raw,tile:cell.tile)
          if ink != 0 && mask & (1 << ink) == 0 {
            mask |= 1 << ink
            found[Slot(row:binding.page.row,ink:ink),default:[]].insert(index)
          }
        }
      }
    }
    uses = found
    let digest = SHA256.hash(data:Data(room.version.utf8)).map { String(format:"%02x",$0) }.joined()
    file = folder.appendingPathComponent(digest).appendingPathComponent(painting.room.filename)
    baseline = try Self.read(file)
    if let baseline {
      let saved = try JSONDecoder().decode(Draft.self,from:baseline)
      guard saved.source == origin, saved.alternatives.count == 2,
            saved.alternatives.allSatisfy({ candidate in
              candidate.keys == rows.keys && candidate.allSatisfy { row, colors in
                colors.count == 16 && colors.first == rows[row]?.first &&
                  colors.allSatisfy { (0...32767).contains($0) }
              }
            }) else { throw CocoaError(.fileReadCorruptFile) }
      draft = saved
    } else {
      draft = Draft(source:origin,alternatives:[rows,rows])
    }
  }

  static func word(_ r: Double, _ g: Double, _ b: Double) -> Int {
    func channel(_ v: Double) -> Int { Int((min(1,max(0,v))*31).rounded()) }
    return channel(r) | (channel(g)<<5) | (channel(b)<<10)
  }

  private static func read(_ url: URL) throws -> Data? {
    do { return try Data(contentsOf:url) }
    catch CocoaError.fileReadNoSuchFile { return nil }
  }

  private mutating func persist(_ next: [Rows]) throws {
    guard try Self.read(file) == baseline else { throw CocoaError(.fileWriteFileExists) }
    let updated = Draft(source:source,alternatives:next)
    let bytes = try JSONEncoder().encode(updated)
    try FileManager.default.createDirectory(at:file.deletingLastPathComponent(),withIntermediateDirectories:true)
    try bytes.write(to:file,options:.atomic)
    baseline = bytes
    draft = updated
  }

  mutating func change(_ slot: Slot, to word: Int, in alternative: Int) throws {
    var next = draft.alternatives
    guard next.indices.contains(alternative), (1...15).contains(slot.ink),
          (0...32767).contains(word), let old = next[alternative][slot.row]?[slot.ink],
          old != word else { return }
    next[alternative][slot.row]?[slot.ink] = word
    let previous = draft.alternatives
    try persist(next)
    undoStack.append(previous)
    if undoStack.count > 100 { undoStack.removeFirst() }
    redoStack.removeAll()
  }

  mutating func undo() throws {
    guard let previous = undoStack.last else { return }
    let current = draft.alternatives
    try persist(previous)
    redoStack.append(current)
    undoStack.removeLast()
  }

  mutating func redo() throws {
    guard let next = redoStack.last else { return }
    let current = draft.alternatives
    try persist(next)
    undoStack.append(current)
    redoStack.removeLast()
  }

  func roomPixels(_ scene: StudioRoom, rows: Rows) -> [UInt32] {
    var image = scene.original
    func recolor(_ layer: StudioRoom.Layer) -> StudioRoom.Layer {
      let b = painting.bindings[layer.cell.page]
      guard let colors = rows[b.page.row], colors != b.page.colors else { return layer }
      return .init(cell:layer.cell,key:layer.key,colors:(0...b.limit).map {
        colors[b.color($0,tile:layer.cell.tile)]
      },high:layer.high)
    }
    for pair in scene.pairs {
      let edited = StudioRoom.Pair(upper:pair.upper.map(recolor),lower:pair.lower.map(recolor),index:pair.index)
      scene.visit(edited,painting.pixels,nil) { image[$0] = $1 }
    }
    return image
  }
}

struct TabletPaletteStudio: View {
  let room: TabletLibraryData
  let key: TabletLibraryKey
  let object: TabletLibraryData.Object
  var client: YazePencilClient?
  var area = 0
  var enabled = false
  @State private var model: TabletPalette?
  @State private var scene: StudioRoom?
  @State private var inspected: TabletPainting?
  @State private var alternative = 0
  @State private var slot = TabletPalette.Slot(row:0,ink:1)
  @State private var pending: Int?
  @State private var message: String?
  @State private var preview: CGImage?

  private func load() {
    do {
      let painting = try TabletPainting(data:room,key:key,object:object,folder:TabletPainting.folder)
      let palette = try TabletPalette(room:room,painting:painting,
        folder:URL.applicationSupportDirectory.appendingPathComponent("Yaze/PalettePreviews"))
      let used = palette.uses.keys.filter { palette.uses[$0]?.contains(object.index) == true }
      slot = used.min { ($0.row,$0.ink) < ($1.row,$1.ink) } ??
        .init(row:painting.bindings[painting.cells[0].page].page.row,ink:1)
      model = palette
      scene = StudioRoom(room,painting)
      pending = nil
      inspected = nil
      message = nil
    } catch {
      message = "Couldn’t open the palette or saved artwork. \(error.localizedDescription)"
    }
  }

  private func edit(_ action: (inout TabletPalette) throws -> Void) {
    guard var current = model else { return }
    do {
      try action(&current)
      model = current
      message = nil
      pending = nil
    } catch {
      message = "Local draft unchanged. Reload before trying again. \(error.localizedDescription)"
    }
  }

  private func color(_ word: Int) -> Color {
    Color(.sRGB,red:Double(word&31)/31,green:Double((word>>5)&31)/31,blue:Double((word>>10)&31)/31)
  }

  private func controls(_ palette: TabletPalette, _ rows: TabletPalette.Rows) -> some View {
    let original = palette.source.rows[slot.row]![slot.ink]
    let word = rows[slot.row]![slot.ink]
    return VStack(alignment:.leading,spacing:10) {
      Picker("Local preview",selection:Binding(get:{ alternative },set:{
        pending = nil
        alternative = $0
      })) {
        Text("Source").tag(-1)
        Text("Draft A").tag(0)
        Text("Draft B").tag(1)
      }.pickerStyle(.segmented)
      StudioChoices(title:"Palette row",values:rows.keys.sorted(),selected:Binding(get:{ slot.row },set:{
        pending = nil
        inspected = nil
        slot = .init(row:$0,ink:slot.ink)
      })) { "Row \($0)" }
      LazyVGrid(columns:[GridItem(.adaptive(minimum:48))]) {
        ForEach(0..<16,id:\.self) { ink in
          let value = rows[slot.row]![ink]
          Button {
            pending = nil
            inspected = nil
            slot = .init(row:slot.row,ink:ink)
          } label: {
            VStack(spacing:3) {
              if ink == 0 {
                Image(systemName:"lock.fill").frame(height:30)
              } else {
                RoundedRectangle(cornerRadius:5).fill(color(value)).frame(height:30)
              }
              Text(String(format:"%X",ink)).font(.caption.monospaced())
            }.padding(4).frame(maxWidth:.infinity)
              .overlay(RoundedRectangle(cornerRadius:8).stroke(Color.accentColor,lineWidth:slot.ink == ink ? 3 : 0))
          }.buttonStyle(.plain).disabled(ink == 0)
            .accessibilityLabel(ink == 0 ? "Transparent, locked" : String(format:"Ink %X, BGR555 %04X",ink,value))
            .accessibilityAddTraits(slot.ink == ink ? .isSelected : [])
        }
      }
      Text(String(format:"Ink $%X · $%04X → $%04X (%@) · R%d G%d B%d",slot.ink,original,word,
                  StudioSNESColor.rgbHex(word),
                  word&31,(word>>5)&31,(word>>10)&31)).font(.callout.monospacedDigit())
      if alternative >= 0 {
        StudioSNESColor(word:Binding(get:{ word },set:{ pending = $0 }))
        HStack {
          Button("Keep in \(alternative == 0 ? "A" : "B")") {
            edit { try $0.change(slot,to:word,in:alternative) }
          }.buttonStyle(.borderedProminent).disabled(word == palette.rows(alternative)[slot.row]?[slot.ink])
          Button("Reset ink") { pending = original }.disabled(word == original)
          if pending != nil { Button("Cancel") { pending = nil } }
        }.frame(minHeight:44)
        HStack {
          Button("Undo",systemImage:"arrow.uturn.backward") { edit { try $0.undo() } }
            .disabled(!palette.canUndo)
          Button("Redo",systemImage:"arrow.uturn.forward") { edit { try $0.redo() } }
            .disabled(!palette.canRedo)
        }.disabled(pending != nil).frame(minHeight:44)
        Text("Keep saves on this device. Switching inks, rows or drafts clears unkept colors. Undo spans both drafts.")
          .font(.footnote).foregroundStyle(.secondary)
      }
    }
  }

  private func sources(_ painting: TabletPainting) -> String {
    let labels = painting.cells.compactMap { cell -> String? in
      let page = painting.bindings[cell.page].page
      guard page.row == slot.row else { return nil }
      return String(format:"%@ $%02X · slot %d",page.window,page.sheet,page.slot)
    }
    return Set(labels).sorted().joined(separator:" / ")
  }

  private func review(_ palette: TabletPalette, _ rows: TabletPalette.Rows) -> some View {
    let ids = (palette.uses[slot] ?? []).sorted()
    let current = inspected ?? palette.painting
    return VStack(alignment:.leading,spacing:12) {
      Text("Placement #\(current.occurrence) · Room $\(String(key.id,radix:16).uppercased())")
        .font(.headline)
      HStack {
        if let image = studioImage(current.raster(rows:rows),current.width,current.height) {
          Image(decorative:image,scale:1).resizable().interpolation(.none).scaledToFit()
            .accessibilityLabel("Object with preview colors")
        }
        if let preview {
          Image(decorative:preview,scale:1).resizable().interpolation(.none).scaledToFit()
            .accessibilityLabel("Room with preview colors")
        }
      }.frame(maxHeight:340).background(.quaternary)
      .task(id:rows) {
        guard let scene else { return }
        do { try await Task.sleep(for:.milliseconds(90)) } catch { return }
        preview = studioImage(palette.roomPixels(scene,rows:rows),512,512)
      }
      let labels = sources(current)
      Text(labels.isEmpty ? "This placement has no tiles in row \(slot.row)." : "Row \(slot.row) sheets · \(labels)")
      if let scene {
        Text("Room uses saved sheet pixels and snapshot priorities. \(scene.skipped) unverified tiles retain their snapshot appearance.")
      } else {
        Text("Room preview unavailable for this snapshot.")
      }
      Text("\(ids.count) placements use this ink before room overdraw").font(.headline)
      Text("Only this entrance is checked. Other rooms may share the project palette.")
      LazyVStack(alignment:.leading) {
        ForEach(ids,id:\.self) { index in
          if let objects = room.objects, objects.indices.contains(index) {
            let item = objects[index]
            Button {
              do {
                inspected = try TabletPainting(data:room,key:key,object:item,folder:TabletPainting.folder)
              } catch { message = error.localizedDescription }
            } label: {
              Label("#\(index) · \(item.name)",systemImage:current.occurrence == index ? "checkmark.circle.fill" : "circle")
                .frame(minHeight:44)
            }
          }
        }
      }
    }.font(.footnote)
  }

  var body: some View {
    ScrollView {
      VStack(alignment:.leading,spacing:14) {
        if let message {
          Text(message)
          Button("Reload",action:load)
        }
        if let model {
          let header = model.source.header.map { String(format:"$%02X",$0) } ?? "unknown"
          Text("Local preview only · Project colors stay unchanged").font(.headline)
          Text("Entrance \(key.variant) · Header \(header) · Resolved \(String(format:"$%02X",model.source.resolved)) · \(key.version.prefix(10))")
            .font(.caption.monospaced())
          let rows = previewRows(model)
          if let client {
            NavigationLink {
              TabletPaletteBrowser(client:client,area:area,enabled:enabled,query:.dungeon(key),
                                   draft:model,alternative:alternative)
            } label: {
              Label("Project rows and Mac review",systemImage:"paintpalette")
            }.disabled(!enabled || pending != nil)
          }
          controls(model,rows)
          review(model,rows)
        } else if message == nil {
          ProgressView("Resolving palette uses…")
        }
      }.padding()
    }.navigationTitle("Palette").task { if model == nil { load() } }
  }

  private func previewRows(_ palette: TabletPalette) -> TabletPalette.Rows {
    guard alternative >= 0 else { return palette.source.rows }
    var rows = palette.rows(alternative)
    if let pending { rows[slot.row]?[slot.ink] = pending }
    return rows
  }
}

// MARK: - Project references
struct TabletPaletteQuery: Codable, Equatable {
  let kind: String
  var page = 0
  var variant: Int?
  var version: String?
  var key, sourceHash: String?
  static func playable(_ page: Int) -> Self { .init(kind:"playable",page:page) }
  static func dungeon(_ key: TabletLibraryKey) -> Self {
    .init(kind:"dungeon",page:key.id,variant:key.variant,version:key.version)
  }
  static func bound(_ key: String, version: String, sourceHash: String) -> Self {
    .init(kind:"bound",version:version,key:key,sourceHash:sourceHash)
  }
}

struct TabletPaletteReference: Codable, Equatable {
  struct Target: Codable, Equatable {
    let kind, key, world, detail, source_sha256: String
    let page, source: Int
    let background, weather: Bool
  }
  struct Row: Codable, Equatable, Identifiable {
    let id: Int
    let colors: [Int]
    let addresses: [String]
  }
  struct Change: Codable, Equatable {
    let fingerprint, sourceHash: String
    let row, ink, before, after: Int
  }
  let version, fingerprint: String
  let target: Target
  let rows: [Row]
  let uses: [String]
  let variant, header: Int?
  let indices: String?

  func matches(_ q: TabletPaletteQuery) -> Bool {
    switch q.kind {
    case "playable": return target.kind == "playable" && target.page == q.page
    case "dungeon": return target.kind == "dungeon" && target.page == q.page &&
        version == q.version && variant == q.variant
    case "bound": return target.key == q.key && target.kind != "dungeon" && target.kind != "playable" &&
        version == q.version && target.source_sha256 == q.sourceHash
    default: return false
    }
  }

  var valid: Bool {
    let t = target
    guard [version,fingerprint,t.source_sha256].allSatisfy({ $0.count == 64 && $0.allSatisfy(\.isHexDigit) }),
          !rows.isEmpty, Set(rows.map(\.id)).count == rows.count,
          rows.allSatisfy({ (0..<16).contains($0.id) && $0.addresses.count == 16 &&
            $0.colors.count == 16 && $0.colors.allSatisfy { (0...32767).contains($0) } })
    else { return false }
    switch t.kind {
    case "playable":
      return (0..<192).contains(t.page) && t.source == t.page && t.key == "playable-\(t.page)" &&
        !t.background && !t.weather
    case "legacy","relocated","minish":
      let suffix = (t.weather ? "weather" : "normal") + (t.background ? "-background" : "")
      guard t.key == "\(t.kind)-\(t.page)-\(t.source)-\(suffix)" else { return false }
      if t.kind == "minish" { return (192...207).contains(t.page) && t.source == t.page && suffix == "normal" }
      return (0..<192).contains(t.page) && t.source >= 0
    case "dungeon":
      guard let variant, header != nil, indices?.count == 64 else { return false }
      return t.key == "room-\(t.page)-\(variant)" && (0..<336).contains(t.page)
    case "oracle","sprite": return t.key.hasPrefix(t.kind + "-")
    default: return false
    }
  }
}

// A row assignment changes lookup only. Replacements always address an explicit
// source row and ink, never all occurrences of an equal RGB value.
struct TabletPalettePlan {
  typealias Reference = TabletPaletteReference
  struct Edits: Codable, Equatable {
    var mapping = [Int:Int]()
    var colors = [Int:Int]()
  }
  private struct File: Codable {
    let reference: Reference
    let edits: Edits
  }
  let reference: Reference
  private(set) var edits = Edits()
  private var history = [Edits]()
  private var future = [Edits]()
  private let url: URL
  private var baseline: Data?
  var canUndo: Bool { !history.isEmpty }
  var canRedo: Bool { !future.isEmpty }

  init(_ source: Reference, folder: URL) throws {
    guard source.valid else { throw CocoaError(.fileReadCorruptFile) }
    reference = source
    let digest = SHA256.hash(data:Data(source.target.key.utf8)).map { String(format:"%02x",$0) }.joined()
    url = folder.appendingPathComponent(source.version).appendingPathComponent(digest + ".json")
    baseline = try Self.read(url)
    if let baseline {
      let saved = try JSONDecoder().decode(File.self,from:baseline)
      let ids = Set(source.rows.map(\.id))
      guard saved.reference == source else { throw CocoaError(.fileWriteFileExists) }
      guard saved.edits.mapping.allSatisfy({ ids.contains($0.key) && ids.contains($0.value) }),
            saved.edits.colors.allSatisfy({ ids.contains($0.key/16) && (1...15).contains($0.key%16) &&
              (0...32767).contains($0.value) }) else { throw CocoaError(.fileReadCorruptFile) }
      edits = saved.edits
    }
  }

  private static func read(_ url: URL) throws -> Data? {
    do { return try Data(contentsOf:url) }
    catch CocoaError.fileReadNoSuchFile { return nil }
  }

  func row(_ id: Int) -> Reference.Row? { reference.rows.first { $0.id == id } }
  func preview(_ id: Int) -> [Int]? {
    guard let original = row(id), let source = row(edits.mapping[id] ?? id) else { return nil }
    return (0..<16).map { ink in
      ink == 0 ? original.colors[0] : edits.colors[source.id*16+ink] ?? source.colors[ink]
    }
  }

  mutating func assign(_ id: Int, to source: Int) throws {
    guard row(id) != nil, row(source) != nil else { throw CocoaError(.fileReadCorruptFile) }
    var next = edits
    next.mapping[id] = source == id ? nil : source
    try commit(next)
  }

  mutating func replace(_ id: Int, inks: Set<Int>, with word: Int) throws {
    guard let source = row(id), !inks.isEmpty, inks.allSatisfy({ (1...15).contains($0) }),
          (0...32767).contains(word) else { throw CocoaError(.fileReadCorruptFile) }
    var next = edits
    for ink in inks { next.colors[id*16+ink] = word == source.colors[ink] ? nil : word }
    try commit(next)
  }

  func proposal(_ id: Int, ink: Int) -> Reference.Change? {
    guard reference.target.kind == "dungeon", (2...7).contains(id), (1...15).contains(ink),
          edits.mapping[id] == nil, let source = row(id), let after = edits.colors[id*16+ink],
          source.addresses[ink] == "dungeon_main/\(reference.target.source)/\((id-2)*15+ink-1)"
    else { return nil }
    return .init(fingerprint:reference.fingerprint,sourceHash:reference.target.source_sha256,
                 row:id,ink:ink,before:source.colors[ink],after:after)
  }

  private mutating func commit(_ next: Edits) throws {
    guard next != edits else { return }
    try save(next)
    if history.count > 100 { history.removeFirst() }
    future.removeAll()
  }
  private mutating func save(_ next: Edits) throws {
    guard try Self.read(url) == baseline else { throw CocoaError(.fileWriteFileExists) }
    let bytes = try JSONEncoder().encode(File(reference:reference,edits:next))
    try FileManager.default.createDirectory(at:url.deletingLastPathComponent(),withIntermediateDirectories:true)
    try bytes.write(to:url,options:.atomic)
    baseline = bytes
    history.append(edits)
    edits = next
  }
  mutating func undo() throws {
    guard let previous = history.last else { return }
    let current = edits
    try save(previous)
    history.removeLast(2)
    future.append(current)
  }
  mutating func redo() throws {
    guard let next = future.last else { return }
    try save(next)
    future.removeLast()
  }
}

// MARK: - Project palette navigation
struct TabletPaletteBrowser: View {
  let client: YazePencilClient
  let area: Int
  let enabled: Bool
  let query: TabletPaletteQuery
  var draft: TabletPalette?
  var alternative = 0
  @State private var reference: TabletPaletteReference?
  @State private var errorText: String?

  private func request(_ change: TabletPaletteReference.Change?) async throws -> Data {
    struct Request: Encodable { let anchor: String; let palette: Body }
    struct Body: Encodable { let query: TabletPaletteQuery; let change: TabletPaletteReference.Change? }
    guard enabled, client.offline, client.area == area else { throw CocoaError(.fileReadNoPermission) }
    let message = Request(anchor:try TabletWorldPage.source(area).base,palette:.init(query:query,change:change))
    return try await client.call("world",body:JSONEncoder().encode(message),pageID:area)
  }

  private func load() async {
    struct Reply: Decodable { let reference: TabletPaletteReference }
    do {
      let result = try await request(nil)
      let packet = try JSONDecoder().decode(Reply.self,from:result).reference
      guard packet.valid, packet.matches(query) else { throw CocoaError(.fileReadCorruptFile) }
      if let draft {
        guard packet.header == draft.source.header, packet.target.source == draft.source.resolved,
              packet.rows.allSatisfy({ draft.source.rows[$0.id] == $0.colors })
        else { throw CocoaError(.fileReadCorruptFile) }
      }
      reference = packet
    } catch { errorText = "No matching palette reference. Reconnect to the paired Mac or refresh this target." }
  }

  var body: some View {
    Group {
      if let reference {
        TabletPaletteReferenceView(reference:reference,draft:draft,alternative:alternative) { change in
          struct Receipt: Decodable { let outcome, receipt: String; let staged: Int }
          let response = try await request(change)
          let receipt = try JSONDecoder().decode(Receipt.self,from:response)
          guard receipt.outcome == "review", receipt.staged == 1 else { throw CocoaError(.fileReadCorruptFile) }
          return receipt.receipt
        }.id(reference.fingerprint)
      } else if let errorText {
        VStack { Text(errorText); Button("Retry") { Task { await load() } } }
      } else { ProgressView("Checking palette sources…") }
    }.task(id:query) { reference = nil; errorText = nil; await load() }
  }
}

struct TabletPaletteReferenceView: View {
  let reference: TabletPaletteReference
  var draft: TabletPalette?
  var alternative = 0
  var stage: ((TabletPaletteReference.Change) async throws -> String)?
  @State private var plan: TabletPalettePlan?
  @State private var row = 0
  @State private var ink = 1
  @State private var word = 0
  @State private var message: String?
  @State private var busy = false
  @State private var matching = false
  @State private var compare = false
  @State private var confirm = false

  private func apply(_ operation: (inout TabletPalettePlan) throws -> Void) {
    guard var next = plan else { return }
    do {
      try operation(&next)
      plan = next
      word = next.preview(row)?[ink] ?? 0
      message = "Preview saved locally."
    } catch { message = "Draft changed or unavailable. Reopen this target." }
  }

  private func color(_ value: Int) -> Color {
    Color(.sRGB,red:Double(value&31)/31,green:Double((value>>5)&31)/31,blue:Double(value>>10)/31)
  }

  private func editor(_ model: TabletPalettePlan, _ original: TabletPaletteReference.Row,
                      _ preview: [Int]) -> some View {
    let assigned = model.edits.mapping[row] ?? row
    let values = compare ? original.colors : preview
    let address = model.row(assigned)?.addresses[ink] ?? ""
    let inks = Set((1...15).filter { $0 == ink || (matching && preview[$0] == preview[ink]) })
    return Section {
      StudioChoices(title:"Display row",values:reference.rows.map(\.id),selected:Binding(get:{ row },set:{ next in
        row = next
        word = model.preview(next)?[ink] ?? 0
        matching = false
      })) { "Row \($0)" }
      StudioChoices(title:"Use colors from",values:reference.rows.map(\.id),selected:Binding(get:{ assigned },set:{ next in
        apply { try $0.assign(row,to:next) }
      })) { "Row \($0)" }.disabled(compare)
      Toggle("Compare original",isOn:$compare)
      LazyVGrid(columns:[GridItem(.adaptive(minimum:48))]) {
        ForEach(1..<16,id:\.self) { n in
          Button {
            ink = n
            word = preview[n]
          } label: {
            VStack {
              RoundedRectangle(cornerRadius:5).fill(color(values[n])).frame(height:30)
              Text(String(format:"%X",n))
            }.padding(4).overlay(RoundedRectangle(cornerRadius:6).stroke(Color.accentColor,lineWidth:ink == n ? 3 : 0))
          }.buttonStyle(.plain).accessibilityLabel(String(format:"Ink %X, %04X",n,values[n]))
        }
      }
      if let painting = draft?.painting {
        let display = Dictionary(uniqueKeysWithValues:reference.rows.map { item in
          (item.id,compare ? item.colors : model.preview(item.id) ?? item.colors)
        })
        if let cg = studioImage(painting.raster(rows:display),painting.width,painting.height) {
          Image(decorative:cg,scale:1).resizable().interpolation(.none).scaledToFit()
            .frame(maxHeight:180).accessibilityLabel("Placement with preview row assignments")
        }
      }
      Text(compare ? "Source row \(row)" : (address.isEmpty ? "Unmapped display color · preview only" : "Model reference · \(address)"))
      if assigned != row { Text("Row assignment is a local preview. Select the source row to edit it.") }
      if !compare && assigned == row {
        Text(String(format:"$%04X → $%04X (%@)",preview[ink],word,StudioSNESColor.rgbHex(word)))
          .font(.callout.monospaced())
        StudioSNESColor(word:$word)
        if let draft, (0...1).contains(alternative), let value = draft.rows(alternative)[row]?[ink] {
          Button(String(format:"Use draft %@ · $%04X",alternative == 0 ? "A" : "B",value)) { word = value }
        }
        Toggle("Include matching inks in this row",isOn:$matching)
        Button("Replace \(inks.count) in local preview") { apply { try $0.replace(row,inks:inks,with:word) } }
          .disabled(preview[ink] == word)
      }
      HStack {
        Button("Undo") { apply { try $0.undo() } }.disabled(!model.canUndo)
        Spacer()
        Button("Redo") { apply { try $0.redo() } }.disabled(!model.canRedo)
      }.buttonStyle(.borderless)
      if let change = model.proposal(row,ink:ink), let stage, !compare {
        if confirm {
          VStack(alignment:.leading,spacing:8) {
            Text("Send this shared color for review? Other changes stay local.")
            HStack {
            Button(String(format:"Row %d · ink %X · $%04X → $%04X",row,ink,change.before,change.after)) {
              confirm = false
              busy = true
              Task {
                defer { busy = false }
                do {
                  let id = try await stage(change)
                  message = "Mac review \(id.prefix(10)) saved. Project unchanged."
                } catch { message = "Review unconfirmed. Refresh the source before retrying." }
              }
            }
              Button("Cancel",role:.cancel) { confirm = false }
            }.buttonStyle(.bordered)
          }
        } else {
          Button("Review selected ink on Mac") { confirm = true }
        }
      }
    }
  }

  var body: some View {
    Form {
      Section("Palette source") {
        Text(reference.target.key).font(.headline)
        Text("\(reference.target.world) · \(reference.target.detail)")
        Text("Host \(reference.target.page) · Source \(reference.target.source) · \(reference.target.source_sha256.prefix(10))")
        Text("Row assignments and replacements are previews. Transparent ink 0 is locked.")
        if let message { Text(message).bold() }
      }
      if let plan, let original = plan.row(row), let preview = plan.preview(row) {
        editor(plan,original,preview)
      }
      Section("Known references · partial usage") {
        if reference.uses.isEmpty { Text("No usage list supplied.") }
        ForEach(reference.uses.indices,id:\.self) { i in Text(reference.uses[i]) }
      }
    }.navigationTitle("Palettes").disabled(busy).task(id:reference.fingerprint) {
      do {
        let loaded = try TabletPalettePlan(reference,folder:URL.applicationSupportDirectory.appendingPathComponent("Yaze/PaletteReferences"))
        row = reference.rows[0].id
        word = loaded.preview(row)?[ink] ?? 0
        plan = loaded
      } catch { plan = nil; message = "Source changed or draft unavailable. Existing draft preserved." }
    }
  }
}

/// Direct palette entry point for Overworld area palettes, Dungeon room
/// palettes (without having to pick an object first), and on-device drafts.
struct TabletPaletteHub: View {
  let client: YazePencilClient
  let page: Int
  let enabled: Bool
  let catalog: TabletLibraryData
  @State private var overworldArea: Int
  @State private var query = ""
  @State private var previewDrafts: [String] = []
  @State private var referenceDrafts: [String] = []

  init(client: YazePencilClient, page: Int, enabled: Bool, catalog: TabletLibraryData) {
    self.client = client
    self.page = page
    self.enabled = enabled
    self.catalog = catalog
    _overworldArea = State(initialValue: min(max(page, 0), 191))
  }

  private var matchingRooms: [TabletLibraryData.Entry] {
    let all = catalog.rooms ?? []
    let trimmed = query.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !trimmed.isEmpty else { return Array(all.prefix(40)) }
    return all.filter { entry in
      TabletBrowserItem(id: .room(entry.id), name: entry.name, detail: entry.detail).matches(trimmed)
    }
  }

  private func worldName(_ area: Int) -> String {
    switch area {
    case 0..<64: return "Light World"
    case 64..<128: return "Dark World"
    case 128..<160: return "Special World"
    default: return "Expanded"
    }
  }

  private func scanDrafts(_ subdir: String) -> [String] {
    let root = URL.applicationSupportDirectory.appendingPathComponent("Yaze/\(subdir)")
    guard let en = FileManager.default.enumerator(at: root, includingPropertiesForKeys: nil) else { return [] }
    var names: [String] = []
    for case let url as URL in en where url.pathExtension == "json" {
      names.append(url.deletingPathExtension().lastPathComponent)
    }
    return names.sorted()
  }

  var body: some View {
    List {
      Section("Overworld map palette") {
        Stepper(value: $overworldArea, in: 0...191) {
          HStack(spacing: 8) {
            Text(String(format: "$%02X", overworldArea))
              .font(.headline.monospaced()).foregroundStyle(Color.studioAccent)
            Text(worldName(overworldArea)).font(.subheadline).foregroundStyle(.secondary)
          }
        }
        NavigationLink {
          TabletPaletteBrowser(client: client, area: page, enabled: enabled,
                               query: .playable(overworldArea))
        } label: {
          Label(String(format: "Inspect map $%02X palette", overworldArea), systemImage: "paintpalette")
        }
        .accessibilityIdentifier("palettes.openOverworld")
        .disabled(!enabled)
        if !enabled {
          Text("Enable Sync in Mac & Sync to fetch live palette references.")
            .font(.caption).foregroundStyle(.secondary)
        } else {
          Text("Uses helper-916+ to inspect any Overworld map $00–$BF without switching anchor.")
            .font(.caption).foregroundStyle(.secondary)
        }
      }
      if !previewDrafts.isEmpty || !referenceDrafts.isEmpty {
        Section("Saved palette drafts on this device") {
          if !previewDrafts.isEmpty {
            LabeledContent("Room Draft A/B files", value: "\(previewDrafts.count)")
          }
          if !referenceDrafts.isEmpty {
            LabeledContent("Reference edit files", value: "\(referenceDrafts.count)")
          }
        }
      }
      Section("Dungeon room palettes") {
        ForEach(matchingRooms) { entry in
          let key = TabletLibraryKey(kind: "room", id: entry.id, variant: -1, version: catalog.version)
          NavigationLink {
            TabletPaletteBrowser(client: client, area: page, enabled: enabled, query: .dungeon(key))
          } label: {
            HStack(spacing: 10) {
              Text(String(format: "$%03X", entry.id))
                .font(.subheadline.monospaced().weight(.semibold)).foregroundStyle(Color.studioAccent)
              VStack(alignment: .leading, spacing: 2) {
                Text(entry.name.isEmpty ? "Room" : entry.name).font(.subheadline)
                if !entry.detail.isEmpty {
                  Text(entry.detail).font(.caption).foregroundStyle(.secondary).lineLimit(1)
                }
              }
            }
          }
          .disabled(!enabled)
        }
      }
    }
    .navigationTitle("Palettes")
    .searchable(text: $query, prompt: "Room name or $ID")
    .onAppear {
      previewDrafts = scanDrafts("PalettePreviews")
      referenceDrafts = scanDrafts("PaletteReferences")
    }
  }
}
