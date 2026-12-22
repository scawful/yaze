import Foundation
import CryptoKit

struct SpriteStudioPacket: Decodable {
  struct Cell: Decodable {
    let x, y, obj, flip, row, piece: Int
    let sheet: Int?
    var tile: Int { obj % 64 }
    func offset(_ u: Int, _ v: Int) -> Int {
      let px = 8 * (tile % 16) + (flip & 1 == 0 ? u : 7-u)
      let py = 8 * (tile / 16) + (flip & 2 == 0 ? v : 7-v)
      return py * 128 + px
    }
  }

  struct Clip: Decodable {
    let state, facing: String
    let first, last, delay: Int
  }

  struct Pose: Decodable {
    struct Palette: Decodable {
      let sheet, row: Int
      let colors: [Int]
      let source: String
      var valid: Bool {
        (0x73..<0xDF).contains(sheet) && (0..<8).contains(row) &&
        colors.count == 8 && colors.first == 0 && colors.allSatisfy { (0...0xffffff).contains($0) } &&
        (1...80).contains(source.utf8.count)
      }
    }
    let label: String
    let frames: [[Cell]]
    let clips: [Clip]
    var palettes: [Palette]? = nil
    var valid: Bool {
      if let palettes {
        guard palettes.count <= 64, palettes.allSatisfy(\.valid),
              Set(palettes.map { $0.sheet * 8 + $0.row }).count == palettes.count else { return false }
      }
      return (1...256).contains(frames.count) && frames.allSatisfy { cells in
        (1...512).contains(cells.count) && cells.allSatisfy {
          (-128...135).contains($0.x) && (-112...151).contains($0.y) &&
          (0..<512).contains($0.obj) && (0..<4).contains($0.flip) && (0..<8).contains($0.row)
          && ($0.sheet == nil || ($0.obj >= 256 && (115..<223).contains($0.sheet!)))
        }
      } && clips.allSatisfy { $0.first >= 0 && $0.first <= $0.last && $0.last < frames.count &&
        (0...255).contains($0.delay) }
    }
  }

  struct Drawing: Decodable {
    let indices: Data
    let colors: [Int]
    let digest: String

    var sheetCount: Int { indices.count / 4096 }

    func valid(asset: String) -> Bool {
      let packed = (asset.hasPrefix("Data/graphics/sprites/") || asset.hasPrefix("Data/graphics/editable/"))
        && asset.hasSuffix("_editable.png")
      guard packed || (asset.hasPrefix("Data/graphics/npcs/") && asset.hasSuffix(".png")),
            !asset.split(separator: "/").contains(".."), !asset.utf8.contains(0),
            [4096, 8192, 12288].contains(indices.count), indices.allSatisfy({ $0 < 16 }),
            colors.count == 16, colors.allSatisfy({ (0...0xffffff).contains($0) }) else { return false }
      var bytes = Data(asset.utf8)
      bytes.append(0)
      bytes.append(indices)
      for rgb in colors {
        bytes.append(UInt8(rgb >> 16))
        bytes.append(UInt8((rgb >> 8) & 255))
        bytes.append(UInt8(rgb & 255))
      }
      return SHA256.hash(data: bytes).map { String(format:"%02x",$0) }.joined() == digest
    }
  }

  struct Candidates: Decodable {
    let slot: Int
    let sheets: [Int]
    var valid: Bool {
      (0..<4).contains(slot) && !sheets.isEmpty && Set(sheets).count == sheets.count &&
        sheets.allSatisfy { (0x73..<0xFF).contains($0) }
    }
    var title: String {
      sheets.count == 1 ? String(format:"Sheet $%02X",sheets[0]) : "\(sheets.count) source sheets"
    }
  }

  struct Entry: Decodable {
    let sprite, subtype: Int
    let name, category, group, asset: String
    let paths: [String]
    let messages: [Int]
    let pose: Pose?
    var thumbnail: Data? = nil
    var drawing: Drawing? = nil
    var candidates: Candidates? = nil
    func location(version: String) -> TabletLibraryKey {
      // Keep aliased characters distinct even when they share a PNG. Reject a
      // stale shortcut if that source has since been replaced.
      let identity = [name,asset,drawing?.digest ?? ""].joined(separator:"\u{0}")
      return TabletLibraryKey(kind:"sprite",id:sprite,variant:subtype,version:version,rosterEntry:identity)
    }

    var title: String {
      String(format:"$%02X",sprite) + (subtype < 0 ? "" : String(format:" / $%02X",subtype)) + "  " + name
    }
  }

  struct Art: Decodable {
    let indices: Data
    let colors: [Int]
    let digest, half: String
    let project: Bool

    // One sheet can be drawn through multiple OBJ rows, even in the same
    // frame. A room export already carries its exact row and palette half.
    func resolved(_ pose: Pose, cell: Cell, room: Int?) -> Self {
      guard room == nil, let sheet = cell.sheet,
            let palette = pose.palettes?.first(where: { $0.sheet == sheet && $0.row == cell.row }),
            palette.valid else { return self }
      return Self(indices:indices,colors:palette.colors,digest:digest,
                  half:palette.source,project:project)
    }

    var valid: Bool {
      indices.count == 4096 && indices.allSatisfy { $0 < 8 } && colors.count == 8 &&
        colors.allSatisfy { (0...0xffffff).contains($0) } &&
        SHA256.hash(data:indices).map { String(format:"%02x",$0) }.joined() == digest
    }
  }

  let kind, version: String
  let id, variant: Int
  let spriteArt: Art?
  let directory: [Entry]?

  func matches(_ key: TabletLibraryKey) -> Bool {
    guard kind == key.kind, version == key.version, id == key.id, variant == key.variant,
          version.count == 64, version.allSatisfy({ $0.isHexDigit }) else { return false }
    if kind == "spriteArt" {
      return (115..<223).contains(id) && (-1..<2688).contains(variant) && spriteArt?.valid == true
    }
    return kind == "sprites" && id == 0 && variant == 0 && directory?.allSatisfy {
      (0...255).contains($0.sprite) && (-1...255).contains($0.subtype) && $0.pose?.valid != false &&
        $0.drawing?.valid(asset: $0.asset) != false && $0.candidates?.valid != false
    } == true
  }

  static func key(_ cell: Cell, room: Int?, row: Int?, version: String) -> TabletLibraryKey? {
    guard let sheet = cell.sheet else { return nil }
    return .init(kind:"spriteArt",id:sheet,variant:room.map { 8*$0 + (row ?? cell.row) } ?? -1,version:version)
  }
}

#if os(iOS)
import SwiftUI

struct SpriteStudioSource {
  let client: YazePencilClient
  let page: Int
  let enabled: Bool
  let version: String
  let room: TabletLibraryData?

  @MainActor func load(_ key: TabletLibraryKey, refresh: Bool = false) async throws -> (SpriteStudioPacket, Bool) {
    struct Request: Encodable { let anchor: String; let library: TabletLibraryKey }
    let anchor = try TabletWorldPage.source(page).base
    guard key.version.count == 64, key.version.allSatisfy(\.isHexDigit), key.version == version else {
      throw YazePencilError.stale
    }
    let root = try TabletWorldPage.source(page).file(page).deletingLastPathComponent()
      .appendingPathComponent("Library")
    let file = root.appendingPathComponent(version).appendingPathComponent(key.filename)
    let legacy = root.appendingPathComponent(key.filename)
    func decode(_ data: Data) throws -> SpriteStudioPacket {
      let packet = try JSONDecoder().decode(SpriteStudioPacket.self,from:data)
      guard packet.matches(key) else { throw YazePencilError.stale }
      return packet
    }
    func cached() throws -> SpriteStudioPacket {
      let url = FileManager.default.fileExists(atPath:file.path) ? file : legacy
      return try decode(Data(contentsOf:url))
    }
    if !refresh, let packet = try? cached() { return (packet,true) }
    if enabled {
      do {
        let request = Request(anchor:anchor,library:key)
        let data = try await client.call("world",body:JSONEncoder().encode(request),pageID:page)
        try Task.checkCancellation()
        guard client.offline, client.area == page, try TabletWorldPage.source(page).base == anchor
        else { throw YazePencilError.stale }
        let result = try decode(data)
        try FileManager.default.createDirectory(at:file.deletingLastPathComponent(),withIntermediateDirectories:true)
        try data.write(to:file,options:.atomic)
        return (result,false)
      } catch let error as URLError {
        try Task.checkCancellation()
        if let packet = try? cached() { return (packet,true) }
        throw error
      } catch YazePencilError.unavailable {
        try Task.checkCancellation()
        return (try cached(),true)
      }
    }
    return (try cached(),true)
  }
}

struct TabletSpriteStudio: View {
  let client: YazePencilClient
  let page: Int
  let enabled: Bool
  let version: String
  var room: TabletLibraryData? = nil
  var focus: Int? = nil
  var initialEntry: TabletLibraryKey? = nil
  @State private var openedEntry = false
  @State private var loaded: String?
  @State private var shared = [String:Int]()
  @State private var rows = [SpriteStudioPacket.Entry]()
  @State private var thumbnails = [TabletLibraryKey:SpriteStudioPacket.Art]()
  @State private var area: WorldArea?
  @State private var dialogue: TabletLibraryData?
  @State private var query = ""
  @State private var category = "All"
  @State private var filter = "All"
  @State private var showingGroups = false
  @State private var status = "Loading sprite directory…"
  private struct Selection: Identifiable {
    let id = UUID()
    let entry: SpriteStudioPacket.Entry
  }
  @State private var selection: Selection?
  @State private var portraits = [String:UIImage]()
  private var source: SpriteStudioSource {
    .init(client:client,page:page,enabled:enabled,version:version,room:room?.version == version ? room : nil)
  }

  private func thumbnail(_ pose: SpriteStudioPacket.Pose) -> [Int:SpriteStudioPacket.Art] {
    var result = [Int:SpriteStudioPacket.Art]()
    for (i,c) in pose.frames[0].enumerated() {
      if let k = SpriteStudioPacket.key(c,room:source.room?.id,row:nil,version:version) {
        result[i] = thumbnails[k]?.resolved(pose,cell:c,room:source.room?.id)
      }
    }
    return result
  }

  private func load(refresh: Bool = false) async {
    if !refresh && loaded == version { return }
    if loaded != version {
      rows = []
      category = room == nil ? "All" : "In room"
    }
    status = "Loading sprite directory…"
    thumbnails = [:]
    dialogue = nil
    let cached = try? TabletWorldPage.source(page).cachedArea(page)
    area = cached?.version == version ? cached : nil
    let packet: (SpriteStudioPacket, Bool)?
    do {
      packet = try await source.load(.init(kind:"sprites",id:0,variant:0,version:version),refresh:refresh)
    } catch YazePencilError.stale {
      status = "The Mac save changed. Refresh the library before opening more artwork."
      return
    } catch { packet = nil }
    guard !Task.isCancelled else { return }
    status = packet.map { $0.1 ? "Downloaded directory" : "Mac directory" }
      ?? "Project poses unavailable. Connect to the updated Mac helper."
    let key = TabletLibraryKey(kind:"dialogue",id:0,variant:0,version:version)
    dialogue = try? client.cachedLibrary(key,page:page)
    guard !Task.isCancelled else { return }
    var all = packet?.0.directory ?? []
    shared = Dictionary(grouping:all.filter { $0.drawing != nil }, by:\.asset).mapValues(\.count)
    let known = Set(all.map(\.sprite))
    let names = area?.spriteNames ?? []
    for id in 0..<256 where !known.contains(id) {
      let local = source.room?.actors?.first { $0.sprite == id }?.name
      let link = dialogue?.spriteLinks?.first { $0.sprite == id }?.name
      let name = names.indices.contains(id) ? names[id] : ""
      all.append(.init(sprite:id,subtype:-1,name:local ?? link ?? (name.isEmpty ? "Unlabelled" : name),
                       category:"Other",group:"Sprite ID",asset:"",paths:[],messages:[],pose:nil))
    }
    // Only reuse locally downloaded pixels here. Scrolling must never issue per-row exports.
    let local = SpriteStudioSource(client:client,page:page,enabled:false,version:version,room:source.room)
    let cells = all.flatMap { $0.pose?.frames.first ?? [] }
    let keys = Set(cells.compactMap { SpriteStudioPacket.key($0,room:source.room?.id,row:nil,version:version) })
    for k in keys {
      guard !Task.isCancelled else { return }
      thumbnails[k] = (try? await local.load(k))?.0.spriteArt
    }
    // Leave every ID searchable, but put entries with actual art at the front.
    func priority(_ entry: SpriteStudioPacket.Entry) -> (Int, Int, Int) {
      let rank = entry.drawing != nil || entry.pose != nil ? 0 : entry.candidates != nil ? 1 : entry.name == "Unlabelled" ? 3 : 2
      return (rank, entry.sprite, entry.subtype)
    }
    var images = [String:UIImage]()
    for row in all where images[row.asset] == nil {
      if let drawing = row.drawing,
         let image = StudioPixelBoard.image(drawing.indices,map:.portrait(drawing.indices),
                                           palettes:[drawing.colors.map(StudioPose.rgba)]) {
        images[row.asset] = UIImage(cgImage:image)
      } else if let data = row.thumbnail {
        images[row.asset] = UIImage(data:data)
      }
    }
    portraits = images
    rows = all.sorted { priority($0) < priority($1) }
    loaded = version
    if !openedEntry, let key = initialEntry {
      openedEntry = true
      if key.version == version, key.kind == "sprite",
         let item = rows.first(where:{ $0.location(version:version) == key }) {
        selection = Selection(entry:item)
      } else {
        status = "The saved sprite changed. Choose a character again."
      }
    }
    if enabled, (dialogue == nil || refresh), let fresh = try? await client.fetchLibrary(key,page:page),
       !Task.isCancelled { dialogue = fresh }
  }

  // Filter once before constructing rows. A conditional NavigationLink inside
  // every list slot made SwiftUI instantiate hundreds of detail workspaces.
  private var visible: [Int] {
    let local = Set((room?.actors ?? []).map(\.sprite))
    let onMap = Set((area?.pins ?? []).filter { $0.kind == "Sprite" }.map(\.code))
    return rows.indices.filter { i in
      let row = rows[i]
      if let focus, focus != row.sprite { return false }
      if filter == "On map" {
        if !onMap.contains(row.sprite) { return false }
      } else if filter != "All" && filter != row.category { return false }
      if category == "In room" && !local.contains(row.sprite) { return false }
      if category == "Artwork" && row.drawing == nil && row.candidates == nil { return false }
      if category == "Poses" && row.pose == nil { return false }
      return query.isEmpty || ([row.title, row.asset] + row.paths).joined(separator:" ").localizedCaseInsensitiveContains(query)
    }
  }

  private var filters: some View {
    Section {
      Picker("Show sprites", selection: $category) {
        ForEach(["All", "Artwork", "Poses"] + (room == nil ? [] : ["In room"]), id: \.self) {
          Text($0)
        }
      }.pickerStyle(.segmented)
      HStack {
        Text(status).font(.caption).foregroundStyle(.secondary)
        Spacer()
        Button(filter == "All" ? "Group" : filter, systemImage: "line.3.horizontal.decrease") {
          showingGroups.toggle()
        }.buttonStyle(StudioButtonStyle()).foregroundStyle(Color.studioAccent)
      }
      if showingGroups {
        StudioToolStrip {
          ForEach(["All","On map","NPCs","Enemies","Bosses","Items","Followers","Custom","Other"], id: \.self) { name in
            Button { filter = name; showingGroups = false } label: {
              Text(name).padding(.horizontal,8)
            }.foregroundStyle(filter == name ? Color.studioAccent : .primary)
          }
        }
      }
    }
  }

  private func cell(_ row: SpriteStudioPacket.Entry) -> some View {
    Button { selection = Selection(entry:row) } label: {
      HStack {
        if let image = portraits[row.asset] {
          Image(uiImage:image).resizable().interpolation(.none).scaledToFit()
            .frame(width:52,height:52).accessibilityLabel("Source artwork")
        } else if let pose = row.pose {
          SpriteStudioCanvas(pose:pose,frame:0,art:thumbnail(pose),selection:nil)
            .frame(width:52,height:52).allowsHitTesting(false)
        } else if row.candidates != nil {
          Image(systemName:"square.grid.4x3.fill").font(.title2).foregroundStyle(Color.studioAccent)
            .frame(width:52,height:52)
        } else {
          Image(systemName:"questionmark.square.dashed").frame(width:52,height:52)
        }
        VStack(alignment:.leading) {
          Text(row.title).multilineTextAlignment(.leading)
          Text(row.category + " · " + (row.pose.map { "\($0.frames.count) frames" }
            ?? (row.drawing != nil ? "Edit artwork" : row.candidates?.title ?? "References")))
            .font(.caption).foregroundStyle(.secondary)
        }
        Spacer()
        Image(systemName:"chevron.forward").font(.caption.bold()).foregroundStyle(.tertiary)
      }.contentShape(Rectangle())
    }.buttonStyle(.plain).accessibilityIdentifier("studio.sprite.\(row.sprite).\(row.subtype)")
  }

  var body: some View {
    let indices = visible
    List {
      filters
      if indices.isEmpty && loaded != nil {
        ContentUnavailableView("No matching sprites",systemImage:"magnifyingglass",
          description:Text("Try another name, ID or group."))
      }
      ForEach(indices,id:\.self) { i in cell(rows[i]) }
    }.navigationTitle("Sprites & Animation").searchable(text:$query,prompt:"Name, $ID or source")
      .fullScreenCover(item:$selection) { picked in
        let row = picked.entry
        let pins = (area?.pins ?? []).filter { $0.kind == "Sprite" && $0.code == row.sprite }
        StudioPage {
          SpriteStudioDetail(source:source,entry:row,pins:pins,dialogue:dialogue,shared:shared[row.asset] ?? 1)
        }.environment(\.studioPage,page)
      }
      .onChange(of:selection?.id) { _, id in
        guard id != nil, let row = selection?.entry, room == nil else { return }
        TabletResume.record(page,"Sprites",row.location(version:version))
      }
      .task(id:version) { await load() }
      .refreshable { if enabled { await load(refresh:true) } }
      .toolbar {
        ToolbarItem(placement:.topBarTrailing) {
          Button("Refresh artwork",systemImage:"arrow.clockwise") {
            Task { await load(refresh:true) }
          }.disabled(!enabled)
        }
      }
  }
}

private struct SpriteStudioCanvas: View {
  typealias Packet = SpriteStudioPacket
  let pose: Packet.Pose
  let frame: Int
  let art: [Int:Packet.Art]
  let selection: Int?
  var draft = [Int:Data]()
  var select: ((Int) -> Void)?

  static func color(_ rgb: Int) -> Color {
    Color(red:Double(rgb >> 16)/255,green:Double(rgb >> 8 & 255)/255,blue:Double(rgb & 255)/255)
  }

  var body: some View {
    let all = pose.frames.flatMap { $0 }
    let x = all.map(\.x).min() ?? 0, y = all.map(\.y).min() ?? 0
    let width = CGFloat((all.map(\.x).max() ?? 0) - x + 10)
    let height = CGFloat((all.map(\.y).max() ?? 0) - y + 10)
    let cells = pose.frames[frame]
    GeometryReader { proxy in
      let scale = min(proxy.size.width/width,proxy.size.height/height)
      let left = (proxy.size.width-width*scale)/2, top = (proxy.size.height-height*scale)/2
      let boxes = cells.map { c in
        CGRect(x:left+CGFloat(c.x-x+1)*scale,y:top+CGFloat(c.y-y+1)*scale,width:8*scale,height:8*scale)
      }
      Canvas { context,_ in
        for i in cells.indices.reversed() {
          let box = boxes[i], c = cells[i]
          guard let image = art[i] else {
            context.stroke(Path(box),with:.color(.secondary),lineWidth:1)
            continue
          }
          let bytes = draft[i] ?? image.indices
          for v in 0..<8 {
            for u in 0..<8 {
              let ink = Int(bytes[c.offset(u,v)])
              if ink == 0 { continue }
              let pixel = CGRect(x:box.minX+CGFloat(u)*scale,y:box.minY+CGFloat(v)*scale,width:scale,height:scale)
              context.fill(Path(pixel),with:.color(Self.color(image.colors[ink])),style:FillStyle(antialiased:false))
            }
          }
        }
        if let i = selection, boxes.indices.contains(i) {
          context.stroke(Path(boxes[i]),with:.color(.mint),lineWidth:2)
        }
      }.contentShape(Rectangle()).onTapGesture { point in
        let candidates = boxes.indices.filter { boxes[$0].contains(point) }
        let visible = candidates.first { i in
          guard let bytes = draft[i] ?? art[i]?.indices, scale > 0 else { return false }
          let u = min(7,max(0,Int((point.x - boxes[i].minX)/scale)))
          let v = min(7,max(0,Int((point.y - boxes[i].minY)/scale)))
          return bytes[cells[i].offset(u,v)] != 0
        }
        if let i = visible ?? candidates.first { select?(i) }
      }
    }
  }
}

private struct SpriteStudioDetail: View {
  typealias Packet = SpriteStudioPacket
  let source: SpriteStudioSource
  let entry: Packet.Entry
  let pins: [WorldPin]
  let dialogue: TabletLibraryData?
  let shared: Int
  @State private var local = [Int:Data]()
  @State private var labels = [Int:String]()
  @State private var original = false
  @State private var clip = -1
  @State private var frame = 0
  @State private var selected = 0
  @State private var override = -1
  @State private var playing = false
  @State private var sheets = [TabletLibraryKey:Packet.Art]()
  @State private var status = ""
  @State private var downloaded = Set<TabletLibraryKey>()
  @State private var chosenWindow = -1

  private func key(_ c: Packet.Cell) -> TabletLibraryKey? {
    Packet.key(c,room:source.room?.id,row:override < 0 ? nil : override,version:source.version)
  }

  private var artwork: StudioNPC? {
    entry.drawing.map { StudioNPC(entry:entry,drawing:$0,version:source.version,shared:shared) }
  }

  private func reloadDrafts() {
    var values = [Int:Data](), titles = [Int:String]()
    if let artwork, let model = try? artwork.open(), let (pixels,label) = try? StudioDrawingChoice.preview(model) {
      values[-1] = pixels
      titles[-1] = label
    }
    for (key,image) in sheets where values[key.id] == nil {
      let request = TabletLibraryKey(kind:"sheet",id:key.id,variant:0,version:key.version)
      guard let packet = try? source.client.cachedLibrary(request,page:source.page),
            packet.sheetDigest == image.digest, packet.window == "global",
            let model = try? TabletPainting(sheet:packet,folder:TabletPainting.folder),
            let (pixels,label) = try? StudioDrawingChoice.preview(model) else { continue }
      values[key.id] = pixels
      titles[key.id] = label
    }
    local = values
    labels = titles
  }

  private func load(_ pose: Packet.Pose) async {
    let keys = Set(pose.frames.flatMap { $0 }.compactMap(key))
    for request in keys where sheets[request] == nil {
      status = "Loading indexed sheets…"
      let packet = try? await source.load(request)
      guard !Task.isCancelled else { return }
      if packet?.1 == true { downloaded.insert(request) }
      sheets[request] = packet?.0.spriteArt
    }
    reloadDrafts()
    status = keys.isEmpty ? "Geometry only" : keys.contains(where:{ sheets[$0] == nil }) ? "Some sheets unavailable" :
      (!keys.isDisjoint(with:downloaded) || !source.enabled ? "Downloaded art" : "Saved snapshot")
  }

  @ViewBuilder private func inspector(_ pose: Packet.Pose) -> some View {
    let cells = pose.frames[frame]
    let sequence = pose.clips.indices.contains(clip) ? pose.clips[clip] : nil
    let first = sequence?.first ?? 0, last = sequence?.last ?? pose.frames.count-1
    let art = cells.indices.reduce(into:[Int:Packet.Art]()) { result,i in
      if let k = key(cells[i]) {
        result[i] = sheets[k]?.resolved(pose,cell:cells[i],room:source.room?.id)
      }
    }
    let drafts = cells.indices.reduce(into:[Int:Data]()) { result,i in
      if !original, let sheet = cells[i].sheet, art[i] != nil { result[i] = local[sheet] }
    }
    Section("Animation · " + pose.label) {
      SpriteStudioCanvas(pose:pose,frame:frame,art:art,selection:playing ? nil : selected,draft:drafts) {
        playing = false
        selected = $0
      }.frame(height:230).background(.quaternary,in:RoundedRectangle(cornerRadius:12))
      if cells.indices.contains(selected), let sheet = cells[selected].sheet, let image = art[selected] {
        let edit = StudioPose(entry:entry,version:source.version,frame:frame,clip:clip,sheet:sheet,
                              room:source.room?.id,override:override < 0 ? nil : override,art:sheets)
        let poseReady = edit?.map(frame:frame,bytes:image.indices) != nil
        NavigationLink {
          TabletLibraryPreview(client:source.client,page:source.page,enabled:source.enabled,
            key:.init(kind:"sheet",id:sheet,variant:0,version:source.version),
            spriteDigest:image.digest,pose:poseReady ? edit : nil,tile:cells[selected].tile)
        } label: {
          Label(poseReady ? "Edit pose" : "Edit sprite sheet",systemImage:"pencil.tip").frame(minHeight:44)
        }.disabled(playing)
        if let label = labels[sheet], label != "Source" {
          Toggle("Compare \(label) with source",isOn:$original)
        }
      }
      let palette = source.room == nil ? art[selected]?.half ?? art[0]?.half : "Room palette preview"
      Text(status + (palette.map { " · " + $0 } ?? ""))
      Text("Outlines mark unresolved tiles. Sheet requirements describe expected art. Runtime uploads may differ.")
        .font(.caption).foregroundStyle(.secondary)
      if !pose.clips.isEmpty {
        StudioChoices(title:"Pose and facing",values:[-1]+Array(pose.clips.indices),
                      selected:Binding(get:{ clip },set:{ value in
          playing = false
          clip = value
          frame = value < 0 ? 0 : pose.clips[value].first
          selected = 0
        })) { i in
          guard i >= 0 else { return "All frames" }
          let c = pose.clips[i]
          return "\(c.state) · \(c.facing) · \(c.first+1)–\(c.last+1)"
        }
      }
      if let sequence {
        Text("PlayAnimation · delay \(sequence.delay) · Preview at 6 fps").font(.caption)
      } else {
        Text("Choose a declared sequence to play. Unsequenced frames are scrub only.").font(.caption)
      }
      HStack {
        Button { playing.toggle() } label: {
          Label(playing ? "Pause" : "Play",systemImage:playing ? "pause.fill" : "play.fill").frame(minHeight:44)
        }.disabled(sequence == nil || last == first).buttonStyle(.bordered)
        if first < last {
          Slider(value:Binding(get:{ Double(frame) },set:{
            playing = false
            frame = Int($0)
            selected = 0
          }),in:Double(first)...Double(last),step:1).accessibilityLabel("Frame")
        }
        Text("Frame \(frame+1)").monospacedDigit()
      }
      .task(id:playing) {
        while playing && !Task.isCancelled {
          do { try await Task.sleep(for:.milliseconds(167)) } catch { return }
          guard playing && !Task.isCancelled else { return }
          selected = 0
          frame = frame >= last ? first : frame + 1
        }
      }
    }.task(id:override) { await load(pose) }
    Section("Tile8 · Source") {
      StudioChoices(title:"Tile",values:Array(cells.indices),selected:$selected) { i in
        let c = cells[i]
        return String(format:"#%d OBJ $%03X (%d,%d)",i,c.obj,c.x,c.y)
      }.disabled(playing)
      if cells.indices.contains(selected) {
        let c = cells[selected]
        Text("Piece \(c.piece) · OBJ palette \(c.row) · Flip " + ["none","X","Y","XY"][c.flip])
        if source.room != nil {
          StudioChoices(title:"Preview palette",values:Array(-1..<8),selected:$override) {
            $0 < 0 ? "Authored row" : "Row \($0)"
          }
        }
        if let sheet = c.sheet, let image = art[selected] {
          Text(String(format:"Global sheet $%02X · Tile $%02X",sheet,c.tile))
          Group {
            Text((image.project ? "Project source · " : "Export · ") + image.digest.prefix(12))
            Text(image.half + " · Ink 0 transparent")
            if let room = source.room, override < 0 {
              let facing = sequence?.facing ?? "Unknown"
              let scope = "sprite-\(entry.sprite)-\(entry.subtype)-room-\(room.id)-\(room.variant)-frame-\(frame)-\(facing)-sheet-\(sheet)-\(c.row)-\(image.digest)"
              NavigationLink("Palette Studio · Check bound reference") {
                TabletPaletteBrowser(client:source.client,area:source.page,enabled:source.enabled,query:.bound(scope,version:source.version,sourceHash:image.digest))
              }.disabled(playing)
            }
            HStack(spacing:2) {
              ForEach(0..<8,id:\.self) { ink in
                Rectangle().fill(SpriteStudioCanvas.color(image.colors[ink])).frame(height:36)
                  .accessibilityLabel(String(format:"Ink %d #%06X",ink,image.colors[ink]))
              }
            }
          }
        } else { Text(c.sheet == nil ? "No unique global sheet for this tile." : "Indexed source unavailable.") }
      }
    }
  }

  @ViewBuilder private var references: some View {
    Section("Placements · Sprite ID matches") {
      if let room = source.room {
        let actors = (room.actors ?? []).filter { $0.sprite == entry.sprite }
        ForEach(actors.indices,id:\.self) { i in
          Text(String(format:"Room $%03X · (%d,%d)",room.id,actors[i].x,actors[i].y))
        }
        NavigationLink("Room mechanics") {
          TabletRoomMechanics(client:source.client,page:source.page,enabled:source.enabled,room:room)
        }
      }
      ForEach(pins.indices,id:\.self) { i in
        let p = pins[i]
        Text(String(format:"Map $%02X · (%d,%d) · ",p.page,p.x,p.y) + p.title)
      }
      Text("Current room and downloaded map only. Subtypes unverified.").font(.caption)
    }
    Section("Dialogue · Roster and script leads") {
      if let dialogue {
        NavigationLink {
          TabletActorActions(data:dialogue,sprite:entry.sprite,subtype:entry.subtype)
        } label: { Label("Dialogue & Behavior",systemImage:"arrow.triangle.branch").frame(minHeight:44) }
        let links = (dialogue.spriteLinks ?? []).filter { $0.sprite == entry.sprite }
        let ids = Set(entry.messages + links.map(\.message)).sorted()
        if ids.isEmpty { Text("No literal references") }
        ForEach(ids,id:\.self) { id in
          if let row = dialogue.messages?.first(where:{ $0.id == id }) {
            NavigationLink {
              TabletMessage(data:dialogue,row:row)
            } label: {
              Text(String(format:"$%03X  ",id) + row.text).lineLimit(2)
            }
          } else { Text(String(format:"Missing $%03X",id)) }
        }
      } else { Text("Dialogue snapshot unavailable") }
    }
    Section("Sources") {
      Text(entry.group)
      if entry.pose != nil { Text("Data/qa/sprite_requirements.json · Static sheet candidates").font(.caption) }
      ForEach(entry.paths,id:\.self) { Text($0).textSelection(.enabled) }
      if !entry.asset.isEmpty { Text(entry.asset).textSelection(.enabled) }
      if entry.paths.isEmpty && entry.asset.isEmpty { Text("Source unknown") }
    }
  }

  /// A requirement can point to multiple allowed sheets without saying
  /// which was loaded. Let the user inspect each one in Graphics. A choice
  /// here never changes the pose's tile map or the game's sprite assignment.
  @ViewBuilder private func sourceSheets(_ choices: Packet.Candidates) -> some View {
    Section("Graphics · slot \(choices.slot)") {
      if choices.sheets.contains(where:{ $0 >= 0xDF }) {
        StudioChoices(title:"Choose the graphics window",values:Array(0..<5),selected:$chosenWindow) {
          ["Light","Dark","Special","Dungeon","Minish"][$0]
        }
      }
      ForEach(choices.sheets,id:\.self) { id in
        if id < 0xDF || chosenWindow >= 0 {
          let sheet = TabletLibraryKey(kind:"sheet",id:id,variant:id < 0xDF ? 0 : chosenWindow,
                                       version:source.version)
          NavigationLink {
            TabletLibraryPreview(client:source.client,page:source.page,enabled:source.enabled,key:sheet,
                                 remember:true)
          } label: {
            Label(String(format:"Open sheet $%02X",id),systemImage:"square.grid.4x3.fill")
              .frame(minHeight:44)
          }.accessibilityIdentifier("sprite.sheet.\(id)")
        } else {
          Text(String(format:"$%02X needs a window",id)).font(.subheadline)
        }
      }
      Text("These are the allowed source sheets for this slot. Check the artwork before editing. Other sprites can share it.")
        .font(.caption).foregroundStyle(.secondary)
    }
  }

  var body: some View {
    List {
      if let artwork {
        Section("Sprite artwork") {
          let bytes = original ? artwork.drawing.indices : local[-1] ?? artwork.drawing.indices
          let map = StudioPixelMap(width:128,height:32 * artwork.drawing.sheetCount)
          if let image = StudioPixelBoard.image(bytes,map:map,palettes:[artwork.drawing.colors.map(StudioPose.rgba)]) {
            Image(decorative:image,scale:1).resizable().interpolation(.none).aspectRatio(4 / CGFloat(artwork.drawing.sheetCount),contentMode:.fit)
              .background(.quaternary).accessibilityLabel("Sprite pack preview")
          }
          NavigationLink { StudioNPCDestination(artwork:artwork) } label: {
            Label("Edit artwork",systemImage:"pencil.tip").frame(minHeight:44)
          }
          if let label = labels[-1], label != "Source" {
            Toggle("Compare \(label) with source",isOn:$original)
          }
          Text(artwork.sharing).font(.caption)
          Text("Frame previews use a grid. This character has no verified animation table.").font(.caption)
        }
      } else if let pose = entry.pose { inspector(pose) }
      else if entry.candidates == nil {
        Text("No verified art binding. Refresh Sprites to check the latest Mac sources.")
      }
      if let choices = entry.candidates { sourceSheets(choices) }
      references
    }.navigationTitle(entry.title).navigationBarTitleDisplayMode(.inline)
      .onAppear { reloadDrafts() }
      .onDisappear { playing = false }
  }
}
#endif
