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
    let label: String
    let frames: [[Cell]]
    let clips: [Clip]
    var valid: Bool {
      (1...256).contains(frames.count) && frames.allSatisfy { cells in
        (1...512).contains(cells.count) && cells.allSatisfy {
          (-128...135).contains($0.x) && (-112...151).contains($0.y) &&
          (0..<512).contains($0.obj) && (0..<4).contains($0.flip) && (0..<8).contains($0.row)
          && ($0.sheet == nil || ($0.obj >= 256 && (115..<223).contains($0.sheet!)))
        }
      } && clips.allSatisfy { $0.first >= 0 && $0.first <= $0.last && $0.last < frames.count &&
        (0...255).contains($0.delay) }
    }
  }

  struct Entry: Decodable {
    let sprite, subtype: Int
    let name, category, group, asset: String
    let paths: [String]
    let messages: [Int]
    let pose: Pose?
    var thumbnail: Data? = nil
    var title: String {
      String(format:"$%02X",sprite) + (subtype < 0 ? "" : String(format:" / $%02X",subtype)) + "  " + name
    }
  }

  struct Art: Decodable {
    let indices: Data
    let colors: [Int]
    let digest, half: String
    let project: Bool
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
      (0...255).contains($0.sprite) && (-1...255).contains($0.subtype) && $0.pose?.valid != false
    } == true
  }

  static func key(_ cell: Cell, room: Int?, row: Int?, version: String) -> TabletLibraryKey? {
    guard let sheet = cell.sheet else { return nil }
    return .init(kind:"spriteArt",id:sheet,variant:room.map { 8*$0 + (row ?? cell.row) } ?? -1,version:version)
  }
}

#if os(iOS)
import SwiftUI

private struct SpriteStudioSource {
  let client: YazePencilClient
  let page: Int
  let enabled: Bool
  let version: String
  let room: TabletLibraryData?

  @MainActor func load(_ key: TabletLibraryKey) async throws -> (SpriteStudioPacket, Bool) {
    struct Request: Encodable { let anchor: String; let library: TabletLibraryKey }
    let anchor = try TabletWorldPage.source(page).base
    let file = try TabletWorldPage.source(page).file(page).deletingLastPathComponent()
      .appendingPathComponent("Library").appendingPathComponent(key.filename)
    func decode(_ data: Data) throws -> SpriteStudioPacket {
      let packet = try JSONDecoder().decode(SpriteStudioPacket.self,from:data)
      guard packet.matches(key) else { throw YazePencilError.stale }
      return packet
    }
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
      } catch { try Task.checkCancellation() }
    }
    return (try decode(Data(contentsOf:file)),true)
  }
}

struct TabletSpriteStudio: View {
  let client: YazePencilClient
  let page: Int
  let enabled: Bool
  let version: String
  var room: TabletLibraryData? = nil
  var focus: Int? = nil
  @State private var rows = [SpriteStudioPacket.Entry]()
  @State private var thumbnails = [TabletLibraryKey:SpriteStudioPacket.Art]()
  @State private var area: WorldArea?
  @State private var dialogue: TabletLibraryData?
  @State private var query = ""
  @State private var category = "All"
  @State private var status = "Loading sprite directory…"
  private var source: SpriteStudioSource {
    .init(client:client,page:page,enabled:enabled,version:version,room:room?.version == version ? room : nil)
  }

  private func thumbnail(_ pose: SpriteStudioPacket.Pose) -> [Int:SpriteStudioPacket.Art] {
    var result = [Int:SpriteStudioPacket.Art]()
    for (i,c) in pose.frames[0].enumerated() {
      if let k = SpriteStudioPacket.key(c,room:source.room?.id,row:nil,version:version) {
        result[i] = thumbnails[k]
      }
    }
    return result
  }

  private func load() async {
    rows = []
    thumbnails = [:]
    dialogue = nil
    let cached = try? TabletWorldPage.source(page).cachedArea(page)
    area = cached?.version == version ? cached : nil
    let packet = try? await source.load(.init(kind:"sprites",id:0,variant:0,version:version))
    guard !Task.isCancelled else { return }
    status = packet.map { $0.1 ? "Downloaded directory" : "Mac directory" }
      ?? "Project poses unavailable. Connect to the updated Mac helper."
    let key = TabletLibraryKey(kind:"dialogue",id:0,variant:0,version:version)
    dialogue = try? client.cachedLibrary(key,page:page)
    if enabled, let fresh = try? await client.fetchLibrary(key,page:page) { dialogue = fresh }
    guard !Task.isCancelled else { return }
    var all = packet?.0.directory ?? []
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
    rows = all.sorted { ($0.sprite,$0.subtype) < ($1.sprite,$1.subtype) }
  }

  var body: some View {
    List {
      Section {
        Text(status + " · " + version.prefix(10)).font(.caption)
        Picker("Group",selection:$category) {
          ForEach(["All","In room","On map","NPCs","Enemies","Bosses","Items","Followers","Custom","Other"],id:\.self) {
            Text($0)
          }
        }
      }
      ForEach(rows.indices,id:\.self) { i in
        let row = rows[i]
        let pins = (area?.pins ?? []).filter { $0.kind == "Sprite" && $0.code == row.sprite }
        let here = source.room?.actors?.contains { $0.sprite == row.sprite } == true
        if (focus == nil || focus == row.sprite) &&
            (category == "All" || category == row.category || (category == "In room" && here)
              || (category == "On map" && !pins.isEmpty)) &&
            (query.isEmpty || (row.title + " " + row.paths.joined()).localizedCaseInsensitiveContains(query)) {
          NavigationLink {
            SpriteStudioDetail(source:source,entry:row,pins:pins,dialogue:dialogue).id(i)
          } label: {
            HStack {
              if let data = row.thumbnail, let image = UIImage(data:data) {
                Image(uiImage:image).resizable().interpolation(.none).scaledToFit()
                  .frame(width:52,height:52).accessibilityLabel("Source artwork")
              } else if let pose = row.pose {
                SpriteStudioCanvas(pose:pose,frame:0,art:thumbnail(pose),selection:nil).frame(width:52,height:52)
              } else {
                Image(systemName:"questionmark.square.dashed").frame(width:52,height:52)
              }
              VStack(alignment:.leading) {
                Text(row.title)
                Text(row.category + " · " + (row.pose.map { "\($0.frames.count) frames" } ?? "Pose unknown"))
                  .font(.caption).foregroundStyle(.secondary)
              }
            }
          }
        }
      }
    }.navigationTitle("Sprites & Animation").searchable(text:$query,prompt:"Name, $ID or source")
      .task(id:version) { await load() }
  }
}

private struct SpriteStudioCanvas: View {
  typealias Packet = SpriteStudioPacket
  let pose: Packet.Pose
  let frame: Int
  let art: [Int:Packet.Art]
  let selection: Int?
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
          for v in 0..<8 {
            for u in 0..<8 {
              let ink = Int(image.indices[c.offset(u,v)])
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
        if let i = boxes.firstIndex(where:{ $0.contains(point) }) { select?(i) }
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
  @State private var clip = -1
  @State private var frame = 0
  @State private var selected = 0
  @State private var override = -1
  @State private var playing = false
  @State private var sheets = [TabletLibraryKey:Packet.Art]()
  @State private var status = ""
  @State private var downloaded = Set<TabletLibraryKey>()

  private func key(_ c: Packet.Cell) -> TabletLibraryKey? {
    Packet.key(c,room:source.room?.id,row:override < 0 ? nil : override,version:source.version)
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
    status = keys.isEmpty ? "Geometry only" : keys.contains(where:{ sheets[$0] == nil }) ? "Some sheets unavailable" :
      (!keys.isDisjoint(with:downloaded) || !source.enabled ? "Downloaded art" : "Saved snapshot")
  }

  @ViewBuilder private func inspector(_ pose: Packet.Pose) -> some View {
    let cells = pose.frames[frame]
    let sequence = pose.clips.indices.contains(clip) ? pose.clips[clip] : nil
    let first = sequence?.first ?? 0, last = sequence?.last ?? pose.frames.count-1
    let art = cells.indices.reduce(into:[Int:Packet.Art]()) { result,i in
      if let k = key(cells[i]) { result[i] = sheets[k] }
    }
    Section("Draw table · " + pose.label) {
      SpriteStudioCanvas(pose:pose,frame:frame,art:art,selection:playing ? nil : selected) {
        playing = false
        selected = $0
      }.frame(height:230).background(.quaternary,in:RoundedRectangle(cornerRadius:12))
      Text(status + (source.room == nil ? " · Grayscale indices" : " · Room palette preview"))
      Text("Outlines mark unresolved tiles. Sheet requirements describe expected art. Runtime uploads may differ.")
        .font(.caption).foregroundStyle(.secondary)
      Picker("Pose and facing",selection:Binding(get:{ clip },set:{ value in
        playing = false
        clip = value
        frame = value < 0 ? 0 : pose.clips[value].first
        selected = 0
      })) {
        Text("All frames · Facing unknown").tag(-1)
        ForEach(pose.clips.indices,id:\.self) { i in
          let c = pose.clips[i]
          Text("\(c.state) · \(c.facing) · \(c.first)–\(c.last)").tag(i)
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
        Text("Frame \(frame)").monospacedDigit()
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
      Picker("Tile",selection:$selected) {
        ForEach(cells.indices,id:\.self) { i in
          let c = cells[i]
          Text(String(format:"#%d OBJ $%03X (%d,%d)",i,c.obj,c.x,c.y)).tag(i)
        }
      }.disabled(playing)
      if cells.indices.contains(selected) {
        let c = cells[selected]
        Text("Piece \(c.piece) · OBJ palette \(c.row) · Flip " + ["none","X","Y","XY"][c.flip])
        if source.room != nil {
          Picker("Preview palette",selection:$override) {
            Text("Authored row").tag(-1)
            ForEach(0..<8,id:\.self) { Text("Row \($0)").tag($0) }
          }
        }
        if let sheet = c.sheet, let image = art[selected] {
          NavigationLink {
            TabletLibraryPreview(client:source.client,page:source.page,enabled:source.enabled,
              key:.init(kind:"sheet",id:sheet,variant:0,version:source.version),spriteDigest:image.digest,tile:c.tile)
          } label: {
            Label(String(format:"Sheet Studio · Global $%02X · Tile8 $%02X",sheet,c.tile),systemImage:"square.grid.3x3")
          }.disabled(playing)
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

  var body: some View {
    List {
      if let pose = entry.pose { inspector(pose) }
      else { Text("Pose unknown. No unambiguous draw table for this entry.") }
      references
    }.navigationTitle(entry.title).onDisappear { playing = false }
  }
}
#endif
