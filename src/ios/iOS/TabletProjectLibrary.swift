import SwiftUI

// The library carries display data only. Each selection belongs to a particular
// Mac save, room entrance or graphics window.
struct TabletLibraryKey: Codable, Hashable {
  let kind: String
  let id, variant: Int
  let version: String
  // Local navigation only. The directory can contain multiple characters
  // at one sprite/subtype. Network keys never carry a roster discriminator.
  var rosterEntry: String? = nil
  static let catalog = Self(kind:"catalog",id:0,variant:0,version:"")
  var filename: String { "\(kind)-\(id)-\(variant).json" }
}

struct TabletLibraryData: Decodable {
  struct Art: Decodable {
    struct Sheet: Decodable {
      let indices: Data
      let fingerprint: String
      let limit: Int
    }
    struct Cell: Decodable {
      let x, y, page, tile, flip, layer: Int
      func offset(_ px: Int, _ py: Int) -> Int {
        let x = (tile % 16) * 8 + (flip & 1 == 0 ? px : 7 - px)
        let y = (tile / 16) * 8 + (flip & 2 == 0 ? py : 7 - py)
        return y * 128 + x
      }
    }
    let sheets: [Sheet]?
    let assembly: [[Cell]]?
    let finalWords: Data?
    let merge: Int?
    struct Page: Decodable {
      let reserved: Bool?
      let clearance, owner: String?
      let backing: Int?
      let upper: [Int]?
      let slot, sheet, row: Int
      let frame: Int?
      let window: String
      let colors: [Int]
      let image: Data
    }
    struct Use: Decodable {
      let page: Int
      let tiles: [Int]
    }
    let palette: Int
    let pages: [Page]
    let placements: [[Use]]
  }
  let roomBinding: Int?
  var canInspectRoomArt: Bool {
    kind == "room" && roomBinding == 2 && incomplete == false && art != nil
  }
  var art: Art?

  // Keep the trace inside its originating room packet. No secondary lookup
  // by sheet number, which could silently switch worlds or entrances.
  func artwork(for object: Object, key: TabletLibraryKey) -> [(Art.Page, [Int])] {
    guard kind == "room", matches(key), let art, let objects,
          art.placements.count == objects.count, objects.indices.contains(object.index),
          art.pages.count <= 80 else { return [] }
    let stored = objects[object.index]
    guard stored.index == object.index, stored.id == object.id,
          stored.x == object.x, stored.y == object.y else { return [] }
    var entries: [(Art.Page, [Int])] = []
    for use in art.placements[object.index] {
      guard art.pages.indices.contains(use.page), !use.tiles.isEmpty,
            use.tiles.count <= 64, use.tiles.allSatisfy({ (0..<64).contains($0) }),
            Set(use.tiles).count == use.tiles.count else { return [] }
      let page = art.pages[use.page]
      guard (0..<8).contains(page.slot), (0..<8).contains(page.row),
            (0..<256).contains(page.sheet), page.colors.count == 16,
            page.colors.allSatisfy({ (0...32767).contains($0) }),
            !page.image.isEmpty else { return [] }
      entries.append((page, use.tiles))
    }
    return entries
  }

  struct Entry: Decodable, Identifiable {
    let id: Int
    let name, detail: String
  }
  struct Construction: Codable, Equatable {
    struct Record: Codable, Equatable {
      let index, layer, size, kind, x, y, options: Int
      let both, valid: Bool
      let source: String
      let interaction, slug, parameter: String?
      let expanded, flags: Int?
    }
    struct Entry: Codable, Equatable {
      let id: Int
      let family, name: String
      let param, width, height: Int?
      let slug: String?
      let compiled, oriented, passive: Bool?
    }
    let rows: [Record]
    let catalog: [Entry]
    let profile: String
    let kit: Int?
    let kitName: String?
  }
  struct ShapeCheck: Decodable {
    let room, capacity, layout: Int
    let issues: [String]
  }
  let shapeCheck: ShapeCheck?
  let construction: Construction?
  struct Object: Decodable {
    let id, index, x, y: Int
    let name: String
  }
  let kind, version: String
  let id, variant: Int
  let rooms, sheets: [Entry]?
  let image: Data?
  let objects: [Object]?
  let abyssStyle, entranceSource: String?
  let entrances, slots: [Int]?
  let defaultEntrance, blockset, palette, sprites, doors: Int?
  let incomplete: Bool?
  let window, unavailable, sheetDigest: String?
  struct Message: Codable, Identifiable {
    let id:Int
    let bank,text:String
  }
  struct Chest: Decodable, Identifiable {
    let room,index,item:Int
    let name:String
    let message:Int?
    var id:String { "\(room)-\(index)" }
  }
  struct Reference: Decodable, Identifiable {
    let sprite,message:Int
    let name:String
    var id:String { "\(sprite)-\(name)-\(message)" }
  }
  struct Actor: Decodable {
    let sprite,x,y:Int
    let name:String
  }
  struct Door: Codable,Equatable,Identifiable {
    let index,x,y:Int
    let name:String
    var type,position:Int
    var direction:String
    var id:Int { index }
  }
  let doorRows:[Door]?
  let messages:[Message]?
  struct ActorScript: Decodable {
    struct Event: Decodable {
      let line: Int
      let state, kind: String
      let value: Int?
      let target: String?
    }
    let sprite: Int
    let path, digest: String
    let events: [Event]
  }
  let actorScripts: [ActorScript]?
  let spriteLinks:[Reference]?
  let chestLinks:[Chest]?
  let actors:[Actor]?
  #if canImport(UIKit) || MECHANICS_MODEL
  let mechanics: TabletMechanicsSource?
  let systems: TabletRoomInputs?
  #endif
  #if canImport(UIKit)
  let routePackets:[TabletRoutePacket]?
  #endif
  let dialogueRevision:String?
  struct PlanningLocation: Codable, Identifiable {
    struct RoomRef: Codable {
      let roomId, name, floor: String
    }
    let id, kind, name, entrance, entranceRoom, owScreen, theme, boss, dungeonItem, bigChestRoom: String
    let blockset, palette: Int?
    let rooms: [RoomRef]
  }
  struct PlanningEvent: Codable, Identifiable {
    let id, name, flags, locations, scripts, textIds, evidence, verified, notes: String
  }
  struct PlanningClaim: Codable, Identifiable {
    let id, surface, resource, owner, label, mode, start, end: String
  }
  struct PlanningRoomState: Codable, Identifiable {
    let room, mode: String
    let clearTags: [String]
    var id: String { room }
  }
  struct PlanningDungeon: Codable, Identifiable {
    let id, name, entranceRoom: String
    let expectedBlockset, expectedPalette: Int?
    let roomCount: Int
  }
  let locations: [PlanningLocation]?
  let events: [PlanningEvent]?
  let claims: [PlanningClaim]?
  let roomStates: [PlanningRoomState]?
  let dungeons: [PlanningDungeon]?
  let planningRevision: String?
  let sheetChecked: Bool?
  struct Floor: Codable, Equatable {
    let slot, ordinal, basements: Int
    let name: String
    var rooms, shapes: [Int]
    func valid(_ n:Int) -> Bool {
      (0..<14).contains(slot) && (0..<30).contains(ordinal) && (0...15).contains(basements)
        && rooms.count == 25 && shapes.count == 25 && rooms.indices.allSatisfy {
          rooms[$0] == 15 ? shapes[$0] == 255 :
            (0...255).contains(rooms[$0]) && (0..<n).contains(shapes[$0])
        }
    }
  }
  let floors: [Floor]?
  let count: Int?
  let identity: [String:String]?

  func matches(_ key: TabletLibraryKey) -> Bool {
    guard id == key.id, variant == key.variant, kind == key.kind,
          version.count == 64, version.allSatisfy({ $0.isHexDigit }) else { return false }
    if key == .catalog {
      guard let rooms, let sheets, !rooms.isEmpty, !sheets.isEmpty else { return false }
      return Set(rooms.map(\.id)).count == rooms.count && Set(sheets.map(\.id)).count == sheets.count
        && rooms.allSatisfy { (0..<336).contains($0.id) } && sheets.allSatisfy { (0..<255).contains($0.id) }
    }
    if kind=="dialogue" {
      guard version==key.version,let rev=dialogueRevision,rev.count==64,rev.allSatisfy({$0.isHexDigit}),
            let messages,!messages.isEmpty,spriteLinks != nil,chestLinks != nil else { return false }
      return Set(messages.map(\.id)).count==messages.count && messages.allSatisfy { (0...65535).contains($0.id) }
    }
    if kind=="planning" {
      guard version==key.version,let rev=planningRevision,rev.count==64,rev.allSatisfy({$0.isHexDigit}),
            locations != nil,events != nil,claims != nil,roomStates != nil,dungeons != nil else { return false }
      return true
    }
    guard version == key.version, image != nil else { return false }
    if kind == "squares" {
      guard let floors, !floors.isEmpty, let count, [186,256].contains(count),
            let identity, ["project","rom","templates","artwork"].allSatisfy({ identity[$0]?.count == 64 })
      else { return false }
      return floors.allSatisfy { $0.valid(count) } &&
        Set(floors.map { $0.slot*32+$0.ordinal }).count == floors.count
    }
    if kind == "room", variant == -2 { return abyssStyle?.isEmpty == false && art == nil }
    if kind == "room" { return entrances != nil && objects != nil && slots != nil && blockset != nil }
    guard kind == "sheet", (0..<5).contains(variant) else { return false }
    return window == ((0xDF...0xFE).contains(id) ? ["lw","dw","special","dungeon","minish"][variant] : "global")
  }
}

private enum LibraryError: Error { case unstaged }

extension YazePencilClient {
  private func libraryFile(_ key: TabletLibraryKey, page: Int, legacy: Bool = false) throws -> URL {
    var folder = try TabletWorldPage.source(page).file(page).deletingLastPathComponent()
      .appendingPathComponent("Library")
    if !legacy && (key.kind == "room" || key.kind == "sheet") {
      guard key.version.count == 64, key.version.allSatisfy({ $0.isHexDigit }) else {
        throw YazePencilError.stale
      }
      folder.appendPathComponent(key.version)
    }
    return folder.appendingPathComponent(key.filename)
  }

  private func decodeLibrary(_ data: Data, key: TabletLibraryKey) throws -> TabletLibraryData {
    var result = try JSONDecoder().decode(TabletLibraryData.self,from:data)
    // Old room packets can misidentify an override as Global even with no missing cells.
    if key.kind == "room", !result.canInspectRoomArt {
      result.art = nil
    }
    if key.kind == "room", result.kind == key.kind, result.id == key.id,
       result.variant == key.variant, result.version == key.version, result.unavailable == "unstaged" {
      throw LibraryError.unstaged
    }
    guard result.matches(key) else { throw YazePencilError.stale }
    if key != .catalog && key.kind != "dialogue" && key.kind != "planning" {
      let room = key.kind == "room"
      let map = key.kind == "squares"
      guard let png = result.image, let image = UIImage(data:png)?.cgImage,
            image.width == (map ? 256 : room ? 512 : 128),
            image.height == (map ? ((result.count ?? 0)+15)/16*16 : room ? 512 : 32)
      else { throw YazePencilError.invalid }
    }
    return result
  }

  private func previewIndex(_ page: Int) throws -> URL {
    try libraryFile(.catalog,page:page).deletingLastPathComponent().appendingPathComponent("saved.json")
  }

  private func savedRevisions(_ page: Int) -> [String:String] {
    guard let bytes = try? Data(contentsOf:previewIndex(page)) else { return [:] }
    return (try? JSONDecoder().decode([String:String].self,from:bytes)) ?? [:]
  }

  func downloaded(page: Int, version: String) -> Set<String> {
    var names = Set(savedRevisions(page).filter { $0.value == version }.keys)
    let key = TabletLibraryKey(kind:"room",id:0,variant:0,version:version)
    if let folder = try? libraryFile(key,page:page).deletingLastPathComponent(),
       let files = try? FileManager.default.contentsOfDirectory(atPath:folder.path) {
      names.formUnion(files.filter { $0.hasSuffix(".json") })
    }
    return names
  }

  func cachedLibrary(_ key: TabletLibraryKey, page: Int) throws -> TabletLibraryData {
    do {
      return try decodeLibrary(Data(contentsOf:libraryFile(key,page:page)),key:key)
    } catch let error as NSError where error.domain == NSCocoaErrorDomain &&
        error.code == NSFileReadNoSuchFileError && (key.kind == "room" || key.kind == "sheet") {
      return try decodeLibrary(Data(contentsOf:libraryFile(key,page:page,legacy:true)),key:key)
    }
  }

  func fetchLibrary(_ key: TabletLibraryKey, page: Int) async throws -> TabletLibraryData {
    struct Request: Encodable { let anchor: String; let library: TabletLibraryKey; let roomBinding = 2 }
    let anchor = try TabletWorldPage.source(page).base
    let catalogPath = try libraryFile(.catalog,page:page)
    let previous = try? Data(contentsOf:catalogPath)
    let request = Request(anchor:anchor,library:key)
    let data = try await call("world",body:JSONEncoder().encode(request),pageID:page)
    try Task.checkCancellation()
    guard offline, area == page, try TabletWorldPage.source(page).base == anchor else {
      throw YazePencilError.stale
    }
    // A later catalog refresh may have completed while this request was in flight.
    guard previous == (try? Data(contentsOf:catalogPath)) else { throw YazePencilError.stale }
    let result = try decodeLibrary(data,key:key)
    let path = try libraryFile(key,page:page)
    try FileManager.default.createDirectory(at:path.deletingLastPathComponent(),withIntermediateDirectories:true)
    try data.write(to:path,options:.atomic)
    if key != .catalog && key.kind != "room" && key.kind != "sheet" {
      var index = savedRevisions(page)
      index[key.filename] = key.version
      try JSONEncoder().encode(index).write(to:previewIndex(page),options:.atomic)
    }
    return result
  }
}

enum TabletDomain: String, Identifiable, CaseIterable {
  case room = "Dungeon", sheet = "Graphics"
  var id: String { rawValue }
}

enum TabletLibraryIntent: String, CaseIterable {
  case browse, palette = "Room palette", palettes = "Palettes", dialogue = "Dialogue", plan = "Plan Art"
  case sprites = "Sprites", squares = "Map squares", reference = "Reference"
  func title(_ domain:TabletDomain) -> String { self == .browse ? domain.rawValue : rawValue }
  static func route(_ name:String) -> (TabletDomain,Self)? {
    if let domain = TabletDomain(rawValue:name) { return (domain,.browse) }
    guard let intent = Self(rawValue:name), intent != .browse else { return nil }
    return (.room,intent)
  }
}

struct TabletProjectLibrary: View {
  let client: YazePencilClient
  let page: Int
  @AppStorage("Yaze.World.sync") private var enabled = true
  @State var domain: TabletDomain
  var intent: TabletLibraryIntent = .browse
  var resumeKey:TabletLibraryKey? = nil
  var openWorld: (() -> Void)? = nil
  var startMinish = false
  @State private var sheetScope = 0
  @State private var filtersVisible = false
  @Environment(\.horizontalSizeClass) private var sizeClass
  @State private var selecting = false
  @State private var batch = Set<TabletLibraryKey>()
  @State private var downloading = false
  @State private var downloadID = 0
  @State private var status = ""
  @State private var openedIntent = false
  @Environment(\.dismiss) private var dismiss
  @State private var catalog: TabletLibraryData?
  @State private var query = ""
  @State private var window = 0
  @State private var attempt = 0
  @State private var notice = ""
  @State private var loading = false
  @State private var saved = Set<String>()
  @State private var savedOnly = false
  @State private var selection: TabletLibraryKey?

  private func items(_ list: TabletLibraryData) -> [TabletBrowserItem] {
    let room = domain == .room
    let entries = (room ? list.rooms : list.sheets) ?? []
    return entries.compactMap { entry -> TabletBrowserItem? in
      let name = entry.name.isEmpty ? (room ? "Room" : "Sheet") : entry.name
      let windowed = (0xDF...0xFE).contains(entry.id)
      let request = TabletLibraryKey(kind:room ? "room" : "sheet",id:entry.id,
                                     variant:room ? -1 : (windowed ? window : 0),version:list.version)
      if !room && sheetScope == 1 && !(115..<223).contains(entry.id) { return nil }
      if !room && sheetScope == 2 && !windowed { return nil }
      let available = saved.contains(request.filename)
      if savedOnly && !available { return nil }
      let detail = room ? entry.detail : (windowed ? "Windowed sheet" : "Global sheet")

      return TabletBrowserItem(id:room ? .room(entry.id) : .sheet(entry.id),name:name,detail:detail)
    }
  }

  private func choose(_ key: TabletBrowserItem.Key, from list: TabletLibraryData) {
    guard list.version == catalog?.version else { return }
    guard let target = request(key, version: list.version) else { return }
    if selecting {
      if !batch.insert(target).inserted { batch.remove(target) }
    } else { selection = target }
  }

  private func request(_ key: TabletBrowserItem.Key, version: String) -> TabletLibraryKey? {
    switch key {
    case .room(let id) where domain == .room:
      return TabletLibraryKey(kind:"room", id:id, variant:-1, version:version)
    case .sheet(let id) where domain == .sheet:
      return TabletLibraryKey(kind:"sheet", id:id, variant:(0xDF...0xFE).contains(id) ? window : 0, version:version)
    default: return nil
    }
  }

  private func download() async {
    guard downloading, catalog != nil else { return }
    let generation = downloadID
    defer { if generation == downloadID { downloading = false } }
    let todo = batch.sorted { $0.filename < $1.filename }
    var failed = 0
    for (i, key) in todo.enumerated() {
      guard enabled, downloading, generation == downloadID, key.version == self.catalog?.version,
            !Task.isCancelled else { return }
      status = "Downloading \(i+1) of \(todo.count)…"
      do {
        _ = try await client.fetchLibrary(key, page:page)
        guard generation == downloadID, enabled, !Task.isCancelled else { return }
        batch.remove(key)
        saved.insert(key.filename)
      } catch YazePencilError.stale {
        guard generation == downloadID, !Task.isCancelled else { return }
        status = "The Mac save changed. Refresh before downloading more."
        return
      } catch {
        if Task.isCancelled { return }
        failed += 1
      }
    }
    status = failed == 0 ? "\(todo.count) ready offline" : "\(failed) unavailable. Retry the remaining selection."
    selecting = !batch.isEmpty
  }

  private func refresh() async {
    let generation = attempt
    loading = true
    defer {
      if generation == attempt {
        loading = false
        if let catalog { saved = client.downloaded(page:page,version:catalog.version) }
      }
    }
    if catalog == nil { catalog = try? client.cachedLibrary(.catalog,page:page) }
    if let catalog { saved = client.downloaded(page:page,version:catalog.version) }
    guard enabled else { notice = "Sync paused · Downloaded items are available."; return }
    do {
      let refreshed = try await client.fetchLibrary(.catalog,page:page)
      guard selection == nil, generation == attempt, !Task.isCancelled else { return }
      if catalog?.version != refreshed.version { batch.removeAll() }
      catalog = refreshed
      notice = "Mac save · Open an item to keep it offline"
    } catch {
      if !Task.isCancelled { notice = "Mac unavailable. Showing the last downloaded library." }
    }
  }

  private var filters: some View {
    VStack(alignment:.leading, spacing:10) {
      Toggle("Downloaded only", isOn:$savedOnly)
      if domain == .sheet {
        Picker("Show", selection:$sheetScope) {
          Text("All sheets").tag(0)
          Text("Sprites").tag(1)
          Text("World").tag(2)
        }.pickerStyle(.segmented)
        Text("Graphics window").font(.caption).foregroundStyle(.secondary)
        StudioToolStrip {
          ForEach(Array(["Light","Dark","Special","Dungeon","Minish"].enumerated()), id:\.offset) { i,name in
            Button { window = i } label: {
              Text(name).font(.subheadline.weight(.medium)).padding(.horizontal,7)
                .frame(minHeight:40).background(window == i ? Color.studioAccent.opacity(0.15) : .clear,
                                              in:RoundedRectangle(cornerRadius:9))
            }.accessibilityAddTraits(window == i ? .isSelected : [])
          }
        }
      }
    }.disabled(downloading).padding(.horizontal,14).padding(.vertical,8)
  }

  private var filter: some View {
    Button { filtersVisible.toggle() } label: {
      Label(savedOnly ? "Offline" : "Filters",
            systemImage:filtersVisible || savedOnly || domain == .sheet && sheetScope != 0
              ? "line.3.horizontal.decrease.circle.fill" : "line.3.horizontal.decrease.circle")
    }.accessibilityValue(filtersVisible ? "Expanded" : "Collapsed").disabled(downloading)
  }

  private func browser(_ catalog: TabletLibraryData) -> some View {
    let choices = items(catalog).filter { $0.matches(query) }
    return ScrollView {
      if filtersVisible { filters }
      if choices.isEmpty {
        ContentUnavailableView("No matches", systemImage: "magnifyingglass",
          description: Text("Try another name, $ID or filter."))
      } else {
        LazyVGrid(columns: [GridItem(.adaptive(minimum: domain == .room ? 146 : 162), spacing: 12)],
                  alignment: .leading, spacing: 12) {
          ForEach(choices) { item in
            if let target = request(item.id, version: catalog.version) {
              Button { choose(item.id, from: catalog) } label: {
                StudioLibraryCell(client:client, page:page, item:item, key:target, downloaded:saved.contains(target.filename),
                                  selecting:selecting, selected:batch.contains(target))
              }.buttonStyle(.plain).disabled(downloading)
            }
          }
        }.padding(12)
      }
    }.scrollDismissesKeyboard(.immediately)
     .id("\(domain)-\(window)-\(catalog.version)-\(sheetScope)")
  }

  @ViewBuilder private func shortcuts(_ catalog: TabletLibraryData) -> some View {
    StudioToolStrip(spacing: sizeClass == .compact ? 8 : 18) {
      filter.labelStyle(.titleAndIcon)
      if !selecting {
        Button("Select", systemImage:"checkmark.circle") { selecting = true }
          .disabled(!enabled || loading)
        Divider().frame(height: 20)
        NavigationLink {
          TabletSpriteStudio(client:client,page:page,enabled:enabled,version:catalog.version)
        } label: { Label("Sprites", systemImage:"figure.walk.motion") }
        if domain == .sheet {
          NavigationLink { StudioGallery() } label: { Label("My drawings",systemImage:"pencil.and.scribble") }
        } else {
          NavigationLink {
            TabletSquares(client:client,page:page,enabled:enabled,
              key:.init(kind:"squares",id:0,variant:0,version:catalog.version))
          } label: { Label("Floor map", systemImage:"square.grid.3x3") }
          NavigationLink {
            TabletDialogue(client:client,page:page,enabled:enabled,version:catalog.version,room:nil)
          } label: { Label("Dialogue", systemImage:"text.bubble") }
        }
        if let openWorld, TabletWorldPage.installed {
          Button("Overworld",systemImage:"globe.americas", action:openWorld)
        }
      } else {
        Button(downloading ? "Stop" : "Download \(batch.count)", systemImage:"arrow.down.to.line") {
          downloading.toggle()
          if !downloading { status = "Stopped. Downloaded items kept." }
          downloadID += 1
        }.disabled(!downloading && (batch.isEmpty || !enabled))
        Button("Cancel") { batch.removeAll(); selecting = false; status = "" }.disabled(downloading)
      }
    }.font(.subheadline.weight(.medium))
      .labelStyle(StudioMacLabel(compact:sizeClass == .compact && !selecting))
      .padding(.horizontal, 6)
      .foregroundStyle(Color.studioAccent)
  }

  // Resolve the requested tool as the root. Pushing a second searchable
  // browser during presentation causes a layout cycle on compact screens.
  @ViewBuilder private func standalone(_ catalog: TabletLibraryData) -> some View {
    switch intent {
    case .sprites: TabletSpriteStudio(client:client,page:page,enabled:enabled,version:catalog.version,
                                      initialEntry:resumeKey)
    case .squares: TabletSquares(client:client,page:page,enabled:enabled,
      key:.init(kind:"squares",id:0,variant:0,version:catalog.version))
    case .palettes: TabletPaletteHub(client:client,page:page,enabled:enabled,catalog:catalog)
    case .reference: TabletOracleReference(client:client,page:page,enabled:enabled,version:catalog.version,catalog:catalog)
    default: TabletDialogue(client:client,page:page,enabled:enabled,version:catalog.version,room:nil)
    }
  }

  private var searchBox: some View {
    HStack(spacing:8) {
      Image(systemName:"magnifyingglass").foregroundStyle(.secondary)
      TextField(domain == .room ? "Room, group or $ID" : "Sheet name or $ID", text:$query)
        .textInputAutocapitalization(.never).autocorrectionDisabled()
      if !query.isEmpty {
        Button("Clear search",systemImage:"xmark.circle.fill") { query = "" }.labelStyle(.iconOnly)
          .frame(width:44,height:44)
      }
    }.padding(.horizontal,12).frame(minHeight:44)
      .background(Color(uiColor:.tertiarySystemFill),in:RoundedRectangle(cornerRadius:12))
      .padding(.horizontal,12).padding(.bottom,8)
  }

  private var library: some View {
      VStack(spacing: 0) {
        searchBox
        Picker("Editor",selection:$domain) {
          ForEach(TabletDomain.allCases) { Text($0.rawValue).tag($0) }
        }.pickerStyle(.segmented).padding(.horizontal,12).disabled(downloading)
        if domain == .room && (intent == .palette || intent == .plan) {
          Text(intent == .palette ? "Choose a room, tap an object and open Palette."
                                  : "Choose a room, tap an object and open Paint → Plan an idea.")
            .font(.callout).padding(.horizontal)
        }
        if let catalog {
          shortcuts(catalog)
          if !status.isEmpty || !notice.isEmpty {
            Text(status.isEmpty ? notice : status).font(.caption).foregroundStyle(.secondary)
              .frame(maxWidth:.infinity,alignment:.leading).padding(.horizontal, 14).padding(.bottom, 6)
          }
          if loading { ProgressView().progressViewStyle(.linear) }
          browser(catalog)
        } else if loading {
          Spacer(); ProgressView("Reading Mac library…"); Spacer()
        } else {
          ContentUnavailableView {
            Label("Library unavailable",systemImage:"externaldrive.badge.questionmark")
          } description: {
            Text(enabled ? "Connect to the paired Mac and refresh. Local drawings are kept." :
                           "Enable sync to download the project library.")
          } actions: {
            if !enabled { Button("Enable sync") { enabled = true } }
            else { Button("Try again") { attempt += 1 } }
          }
        }
      }
      .background(Color(uiColor:.systemGroupedBackground))
      .navigationTitle(domain.rawValue)
      .navigationBarTitleDisplayMode(.inline)
      .onChange(of:selection) { _,next in
        if next == nil, let catalog { saved = client.downloaded(page:page,version:catalog.version) }
      }
      .onChange(of:domain) { _,next in
        query = ""
        TabletResume.record(page,next.rawValue)
      }
      .onChange(of:enabled) { _, _ in
        downloading = false
        downloadID += 1
        attempt += 1
        status = ""
      }
      .task(id:downloadID) { await download() }
      .toolbar {
        ToolbarItem(placement:.topBarLeading) {
          Button(openWorld == nil ? "Map" : "Home",systemImage:openWorld == nil ? "map" : "house") { dismiss() }
        }
        ToolbarItemGroup(placement:.topBarTrailing) {
          StudioMacButton(page:page).labelStyle(.iconOnly)
            .disabled(downloading)
          Button("Refresh",systemImage:"arrow.clockwise") { status = ""; attempt += 1 }
            .disabled(!enabled || loading || downloading)
        }
      }
      .navigationDestination(item:$selection) { key in
        TabletLibraryPreview(client:client,page:page,enabled:enabled,key:key,remember:true)
      }
  }

  var body: some View {
    NavigationStack {
      Group {
        if [.sprites, .dialogue, .squares, .palettes, .reference].contains(intent), let catalog {
          standalone(catalog)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
              ToolbarItem(placement:.topBarLeading) {
                Button("Home",systemImage:"house") { dismiss() }
              }
              ToolbarItem(placement:.topBarTrailing) { StudioMacButton(page:page).labelStyle(.iconOnly) }
            }
        } else { library }
      }
      .task(id:attempt) {
        if openedIntent && catalog != nil && attempt == 0 { return }
        if !openedIntent && startMinish { window = 4 }
        if !openedIntent, attempt == 0, [.sprites, .dialogue, .squares, .palettes, .reference].contains(intent),
           let list = try? client.cachedLibrary(.catalog, page:page) {
          catalog = list
          saved = client.downloaded(page:page, version:list.version)
          openedIntent = true
          return
        }
        if !openedIntent, let key = resumeKey, key.kind != "sprite",
           let list = try? client.cachedLibrary(.catalog,page:page),
           list.version == key.version, (try? client.cachedLibrary(key,page:page)) != nil {
          catalog = list
          saved = client.downloaded(page:page,version:list.version)
          openedIntent = true
          selection = key
          return
        }
        await refresh()
        guard !Task.isCancelled, !openedIntent, let catalog else { return }
        openedIntent = true
        if let key = resumeKey, key.kind != "sprite" {
          if key.version == catalog.version { selection = key }
          else { notice = "Mac revision changed. Select a preview again. Local drafts are retained." }
        }
      }
    }
    .environment(\.studioPage, page)
  }
}

// A traced tile can be far from an object's origin. Cycle entries by stream
// identity, falling back to proximity only when no placement covers the tile.
enum TabletRoomPicking {
  static func pick(_ objects: [Object], assembly: [[TabletLibraryData.Art.Cell]]?,
                   point: CGPoint, step: CGFloat, current: Int?) -> Int? {
    guard step.isFinite, step > 0, (0..<64).contains(point.x), (0..<64).contains(point.y) else { return nil }
    if let assembly, assembly.count == objects.count {
      let x = Int(point.x), y = Int(point.y)
      let matches = objects.reversed().filter { item in
        assembly.indices.contains(item.index) &&
          assembly[item.index].contains { $0.x == x && $0.y == y }
      }
      if let i = matches.firstIndex(where: { $0.index == current }) {
        return matches[(i+1) % matches.count].index
      }
      if let top = matches.first { return top.index }
    }
    return pick(objects, at: CGPoint(x: point.x*step, y: point.y*step), side: 64*step, current: current)
  }

  typealias Object = TabletLibraryData.Object

  static func center(_ item: Object, side: CGFloat) -> CGPoint {
    CGPoint(x: (CGFloat(item.x) + 0.5) * side / 64,
            y: (CGFloat(item.y) + 0.5) * side / 64)
  }

  static func pick(_ objects: [Object], at point: CGPoint, side: CGFloat,
                   current: Int?) -> Int? {
    guard side.isFinite, side > 0, (0..<side).contains(point.x),
          (0..<side).contains(point.y) else { return nil }
    var nearest: Object?
    var best: CGFloat = 22 * 22
    for item in objects where (0..<64).contains(item.x) && (0..<64).contains(item.y) {
      let origin = center(item, side: side)
      let dx = point.x - origin.x, dy = point.y - origin.y
      let distance = dx * dx + dy * dy
      if distance < best || (distance == best && nearest == nil) {
        nearest = item
        best = distance
      }
    }
    guard let nearest else { return nil }
    let stack = objects.filter { $0.x == nearest.x && $0.y == nearest.y }
    guard let index = stack.firstIndex(where: { $0.index == current }) else {
      return nearest.index
    }
    return stack[(index + 1) % stack.count].index
  }
}

struct TabletPlacementArt: View {
  let client: YazePencilClient
  let area: Int
  let enabled: Bool
  let binding: TabletLibraryKey
  let object: TabletLibraryData.Object
  let room: TabletLibraryData
  let entries: [(TabletLibraryData.Art.Page, [Int])]
  @State private var group = 0
  @State private var local:TabletPainting?
  @State private var ink: Int?

  private var entrance: String {
    let value = room.variant >= 0 ? room.variant : (room.defaultEntrance ?? -1)
    return value >= 0 ? String(format:"Graphics from $%02X",value) : "Automatic graphics"
  }

  private func swatches(_ page: TabletLibraryData.Art.Page) -> some View {
    VStack(alignment:.leading) {
      Text("Palette row \(page.row)").font(.headline)
      LazyVGrid(columns:[GridItem(.adaptive(minimum:50))]) {
        ForEach(0..<16,id:\.self) { index in
          let word = page.colors[index]
          let color = Color(red:Double(word & 31)/31,green:Double((word >> 5) & 31)/31,
                            blue:Double((word >> 10) & 31)/31)
          Button { ink = index } label: {
            VStack(spacing:3) {
              RoundedRectangle(cornerRadius:6).fill(index == 0 ? Color.clear : color)
                .overlay { if index == 0 { Image(systemName:"nosign") } }
                .overlay(RoundedRectangle(cornerRadius:6).stroke(ink == index ? Color.accentColor : .secondary,
                                                                  lineWidth:ink == index ? 3 : 1))
                .frame(height:36)
              Text(String(format:"%X",index)).font(.caption.monospaced())
            }
          }
          .accessibilityLabel(index == 0 ? "Transparent" : String(format:"Ink %X, $%04X",index,word))
          .accessibilityAddTraits(ink == index ? .isSelected : [])
        }
      }
      if let ink {
        Text(ink == 0 ? "Index zero is transparent" :
              String(format:"Ink $%X · BGR555 $%04X",ink,page.colors[ink])).monospacedDigit()
      } else {
        Text("Tap a color to inspect its value.").foregroundStyle(.secondary)
      }
    }
  }

  private func pagePreview(_ page: TabletLibraryData.Art.Page, tiles: [Int]) -> some View {
    VStack(alignment:.leading,spacing:12) {
      Text(String(format:"Sheet $%02X · %@ · Slot %d",page.sheet,page.window == "Global" ? "Room render · ROM table" : page.window,page.slot)).font(.headline)
      if let frame = page.frame {
        Text("Animated source · Frame \(frame)").font(.subheadline)
      } else if page.slot == 6 || page.slot == 7 {
        Text("The row replaced by animation is blank.").font(.caption)
      }
      let backing=local?.bindings.first { $0.page.backing==page.backing && $0.page.row==page.row && $0.page.slot==page.slot }
      let edited=backing.flatMap { b in
        local?.changed.contains(b.key)==true ? local?.sheetImage(b,assembled:true) : nil
      }
      if edited != nil { Text("Saved iPad sheet · Local edits").font(.caption.bold()) }
      if let cg = edited ?? UIImage(data:page.image)?.cgImage, cg.width == 128, cg.height == 32 {
        Image(decorative:cg,scale:1).resizable().interpolation(.none).aspectRatio(4,contentMode:.fit)
          .background(.quaternary)
          .overlay {
            GeometryReader { proxy in
              let step = proxy.size.width / 16
              ForEach(tiles,id:\.self) { tile in
                Rectangle().strokeBorder(.black,lineWidth:3)
                  .overlay(Rectangle().strokeBorder(.white,lineWidth:1))
                  .frame(width:step,height:step)
                  .position(x:(CGFloat(tile % 16)+0.5)*step,y:(CGFloat(tile / 16)+0.5)*step)
              }
            }
          }
        Text("Tiles drawn by this placement").font(.subheadline.bold())
        LazyVGrid(columns:[GridItem(.adaptive(minimum:58))]) {
          ForEach(tiles,id:\.self) { tile in
            if let crop = cg.cropping(to:CGRect(x:tile%16*8,y:tile/16*8,width:8,height:8)) {
              VStack {
                Image(decorative:crop,scale:1).resizable().interpolation(.none)
                  .frame(width:48,height:48).background(.quaternary)
                Text(String(format:"$%02X",tile)).font(.caption.monospaced())
              }.accessibilityElement(children:.combine)
            }
          }
        }
      } else {
        Text("Sheet preview unavailable.")
      }
      swatches(page)
    }
  }

  var body: some View {
    Group {
      ScrollView {
        VStack(alignment:.leading,spacing:14) {
          Text(String(format:"Room $%03X · %@ · Placement #%d",room.id,entrance,object.index))
            .font(.subheadline)
          if let palette = room.art?.palette, palette >= 0 {
            Text(String(format:"Resolved dungeon palette $%02X",palette))
          }
          if let assembly = room.art?.assembly, assembly.indices.contains(object.index),
             !assembly[object.index].isEmpty {
            NavigationLink {
              TabletPaletteStudio(room:room, key:binding, object:object, client:client, area:area, enabled:enabled)
            } label: {
              Label("Try palette colors",systemImage:"paintpalette")
                .frame(maxWidth:.infinity,minHeight:44)
            }.buttonStyle(.bordered)
            if let image=local?.image {
              Image(decorative:image,scale:1).resizable().interpolation(.none)
                .scaledToFit().frame(maxWidth:.infinity).frame(height:170).background(.quaternary)
                .accessibilityLabel("Assembled object")
            }
            NavigationLink {
              TabletObjectStudio(client:client,area:area,enabled:enabled,key:binding,room:room,object:object)
            } label: {
              Label("Paint full object",systemImage:"paintbrush.pointed.fill")
                .frame(maxWidth:.infinity,minHeight:44)
            }.buttonStyle(.borderedProminent)
          }
          if entries.count > 1 {
            StudioChoices(title:"Sheet and row",values:Array(entries.indices),selected:$group) { i in
              let page = entries[i].0
              return String(format:"Slot %d · $%02X · Row %d%@",page.slot,page.sheet,page.row,
                            page.frame == nil ? "" : " · Animated")
            }.onChange(of:group) { _,_ in ink = nil }
          }
          pagePreview(entries[group].0,tiles:entries[group].1)
          Text("The sheet uses the selected row. Later objects can cover these tiles in the room.")
            .font(.caption).foregroundStyle(.secondary)
        }.padding()
      }
      .onAppear {
        local=try? TabletPainting(data:room,key:binding,object:object,folder:TabletPainting.folder)
      }
      .navigationTitle(object.name)
      .navigationBarTitleDisplayMode(.inline)
    }
  }
}

struct TabletLibraryPreview: View {
  let client: YazePencilClient
  let page: Int
  let enabled: Bool
  @State var key: TabletLibraryKey
  var focus: Int? = nil
  var spriteDigest: String? = nil
  var remember = false
  @State private var preview: TabletLibraryData?
  @State private var previewImage: UIImage?
  @State private var problem: String?
  var pose: StudioPose? = nil
  @State var tile = 0
  var closeSheet: (() -> Void)? = nil
  @State private var attempt = 0
  private var isRoom: Bool { key.kind == "room" }

  private func show(_ data: TabletLibraryData) {
    guard let png = data.image, let image = UIImage(data: png) else {
      problem = "The preview is missing its image. Reconnect to refresh this item."
      return
    }
    // Give destinations a stable identity throughout push and pop animations.
    previewImage = image
    preview = data
  }

  private func load(_ request: TabletLibraryKey) async {
    // Returning from a tool keeps the document and its camera.
    if preview?.matches(request) == true { return }
    preview = nil
    problem = nil
    let cached = request.variant == -2 ? nil : try? client.cachedLibrary(request,page:page)
    if let cached, !enabled || (attempt == 0 && (request.kind == "room" ? cached.art?.finalWords != nil && cached.construction != nil && cached.mechanics != nil && cached.entranceSource != nil && cached.systems != nil && cached.shapeCheck != nil && cached.routePackets != nil
                                      : request.kind != "sheet" || cached.sheetChecked == true)) {
      show(cached)
      return
    }
    guard enabled else { problem = "Open this preview with Sync enabled to save it on this device."; return }
    do {
      let result = try await client.fetchLibrary(request,page:page)
      guard key == request, !Task.isCancelled else { return }
      show(result)
    } catch {
      guard key == request, !Task.isCancelled else { return }
      if let cached, (error is URLError || (error as? YazePencilError) == .unavailable) {
        show(cached)
        return
      }
      if request.variant == -2 {
        problem = "GBC preview unavailable. Check that this room has a generated Eon Abyss style and the paired project includes its current artwork."
      } else if case LibraryError.unstaged = error {
        problem = "This expanded room has no saved layout yet."
      } else if case YazePencilError.stale = error {
        problem = "The Mac save changed. Go back and refresh the library."
      } else {
        problem = "No preview available for this selection. Check the Mac connection or try another binding."
      }
    }
  }

  @ViewBuilder private func detail(_ data: TabletLibraryData, image: UIImage) -> some View {
    if isRoom, let style = data.abyssStyle {
      VStack {
        Text("Eon Abyss · " + style + " · Preview").font(.headline)
        Image(uiImage:image).resizable().interpolation(.none).aspectRatio(1,contentMode:.fit)
        if data.incomplete == true { Text("Some project objects lack render data.").foregroundStyle(.orange) }
        Button("Return to room default") {
          key = TabletLibraryKey(kind:"room",id:key.id,variant:-1,version:key.version)
        }.frame(minHeight:44)
      }
    } else if isRoom {
      StudioRoomWorkspace(client: client, page: page, room: data, image: image, key: $key, selection: focus,
                          refresh: { preview = nil; attempt += 1 }).id(key)
    } else if let spriteDigest, data.sheetDigest != spriteDigest || data.window != "global" {
      Text("The sprite source changed. Reopen Sprites before editing this tile.")
    } else if data.art?.sheets != nil {
      TabletSheetDestination(packet: data, tile: tile, sprite: pose, closeSheet: closeSheet) { current in
        TabletWhereUsed(client:client,area:page,enabled:enabled,sheet:data,tile:current)
      }.id(key)
    } else {
      VStack {
        Image(uiImage:image).resizable().interpolation(.none).aspectRatio(4,contentMode:.fit)
        Text("Preview only. Reconnect to load indexed artwork.").font(.callout)
        if enabled { Button("Refresh") { preview = nil; attempt += 1 } }
      }.padding()
    }
  }

  var body: some View {
    Group {
      if let data = preview, data.matches(key), let image = previewImage {
        detail(data, image: image)
      } else if let problem {
        ContentUnavailableView {
          Label("Preview unavailable", systemImage: "exclamationmark.triangle")
        } description: { Text(problem) } actions: {
          if enabled { Button("Retry") { attempt += 1 } }
          if key.variant != -1 && isRoom {
            Button("Use automatic entrance") {
              key = TabletLibraryKey(kind:"room",id:key.id,variant:-1,version:key.version)
            }
          }
          StudioMacButton(page:page,target:key)
        }
      } else { ProgressView("Preparing preview…") }
    }
    .navigationTitle(String(format:isRoom ? "Room $%03X" : "Sheet $%02X",key.id))
    .navigationBarTitleDisplayMode(.inline)
    .toolbar {
      if let closeSheet, isRoom || preview?.art?.sheets == nil {
        ToolbarItem(placement: .cancellationAction) { Button("Done", action: closeSheet) }
      }
    }
    .task(id:"\(key.filename)-\(key.version)-\(attempt)") {
      let requested = key
      await load(requested)
      if remember, !Task.isCancelled, key == requested, preview?.matches(requested) == true {
        TabletResume.record(page,isRoom ? "Dungeon" : "Graphics",requested)
      }
    }
  }
}

private struct TabletMapDraft: Codable {
  let version: String
  let identity: [String:String]
  let original: [TabletLibraryData.Floor]
  var edited: [TabletLibraryData.Floor]

  func matches(_ packet:TabletLibraryData) -> Bool {
    guard let count=packet.count, version==packet.version, identity==packet.identity,
          original==packet.floors, original.count==edited.count else { return false }
    return zip(original,edited).allSatisfy { a,b in
      a.slot==b.slot && a.ordinal==b.ordinal && a.basements==b.basements &&
        a.name==b.name && b.valid(count)
    }
  }
}

private struct TabletSquares: View {
  let client:YazePencilClient
  let page:Int
  let enabled:Bool
  let key:TabletLibraryKey
  @State private var draft:TabletMapDraft?
  @State private var atlas:CGImage?
  @State private var count=0
  @State private var floor=0
  @State private var cell=0
  @State private var room=0
  @State private var shape=0
  @State private var message="Loading map squares…"
  @State private var baseline:Data?
  @State private var history=[TabletMapDraft]()

  private var file:URL {
    URL.applicationSupportDirectory.appendingPathComponent("Yaze/MapSquares/\(key.version).json")
  }

  private func read() throws -> Data? {
    FileManager.default.fileExists(atPath:file.path) ? try Data(contentsOf:file) : nil
  }

  private func load() async {
    do {
      var cached=try? client.cachedLibrary(key,page:page)
      if cached==nil && enabled { cached=try await client.fetchLibrary(key,page:page) }
      guard let data=cached, data.matches(key), let floors=data.floors, let n=data.count,
            let identity=data.identity, let png=data.image, let image=UIImage(data:png)?.cgImage,
            image.width==256, image.height==(n+15)/16*16 else {
        message="Connect to the updated Mac helper to download map squares."; return
      }
      baseline=try read()
      let saved=try baseline.map { try JSONDecoder().decode(TabletMapDraft.self,from:$0) }
      guard saved?.matches(data) != false else { message="Map source changed. Prior draft retained."; return }
      atlas=image; count=n
      draft=saved ?? TabletMapDraft(version:key.version,identity:identity,original:floors,edited:floors)
      select(0)
      message=saved==nil ? "Select a square and its artwork." : "Opened iPad draft."
    } catch { message="Could not open this map revision. Any saved draft is retained." }
  }

  private func store(_ next:TabletMapDraft, undo:Bool=false) {
    do {
      guard try read()==baseline else { message="Another edit was saved. Reopen the map."; return }
      let bytes=try JSONEncoder().encode(next)
      try FileManager.default.createDirectory(at:file.deletingLastPathComponent(),withIntermediateDirectories:true)
      try bytes.write(to:file,options:.atomic)
      if undo { history.removeLast() }
      else if let draft { history=Array(history.suffix(31))+[draft] }
      baseline=bytes; draft=next; message="Saved on this iPad. Mac map save pending."
    } catch { message="Could not save. Square unchanged." }
  }

  private func select(_ i:Int) {
    cell=i
    guard let f=draft?.edited[floor], f.rooms[i] != 15 else { return }
    room=f.rooms[i]; shape=f.shapes[i]
  }

  private func stamp(_ empty:Bool) {
    guard var next=draft, empty || room != 15 else { return }
    next.edited[floor].rooms[cell]=empty ? 15 : room
    next.edited[floor].shapes[cell]=empty ? 255 : shape
    if next.edited != draft?.edited { store(next) }
  }

  @ViewBuilder private func icon(_ i:Int) -> some View {
    if let crop=atlas?.cropping(to:CGRect(x:i%16*16,y:i/16*16,width:16,height:16)) {
      Image(decorative:crop,scale:1).resizable().interpolation(.none).scaledToFit()
    }
  }

  var body:some View {
    ScrollView {
      VStack(spacing:12) {
        Text(message).font(.callout)
        if let draft {
          Picker("Floor",selection:$floor) {
            ForEach(draft.edited.indices,id:\.self) { i in
              let f=draft.edited[i]
              Text("Slot \(f.slot) · \(f.name)").tag(i)
            }
          }.onChange(of:floor) { _,_ in select(0) }
          let f=draft.edited[floor]
          LazyVGrid(columns:Array(repeating:GridItem(.flexible()),count:5)) {
            ForEach(0..<25,id:\.self) { i in
              Button { select(i) } label: {
                VStack {
                  if f.rooms[i]==15 { Image(systemName:"plus").frame(height:44); Text("Empty") }
                  else { icon(f.shapes[i]).frame(height:44); Text(String(format:"$%02X",f.rooms[i])) }
                }.frame(maxWidth:.infinity).padding(3)
                  .background(i==cell ? Color.accentColor.opacity(0.25) : Color.secondary.opacity(0.08))
              }
            }
          }.frame(maxWidth:480)
          Stepper(String(format:"Room byte $%02X · Shape $%02X",room,shape),value:$room,in:0...255)
            .frame(maxWidth:480)
          HStack {
            Button("Stamp square") { stamp(false) }.disabled(room==15)
            Button("Clear") { stamp(true) }
            Button("Undo") { if let previous=history.last { store(previous,undo:true) } }.disabled(history.isEmpty)
          }.buttonStyle(.bordered)
          Text("Grayscale templates · $0F is empty. Map edits do not move rooms or change their art.").font(.caption)
          LazyVGrid(columns:[GridItem(.adaptive(minimum:54))]) {
            ForEach(0..<count,id:\.self) { i in
              Button { shape=i } label: {
                VStack { icon(i).frame(height:44); Text(String(format:"%02X",i)).font(.caption) }
                  .padding(3).border(i==shape ? Color.accentColor : Color.clear,width:2)
              }
            }
          }
        }
      }.padding()
    }.navigationTitle("Dungeon map squares").task { await load() }
  }
}

struct TabletDoors:View {
  typealias Door=TabletLibraryData.Door
  struct Plan:Codable {
    let revision:String
    let room:Int
    let original,edited:[Door]
  }
  let room:TabletLibraryData
  @State private var doors=[Door]()
  @State private var selected:Int?
  @State private var direction="North"
  @State private var position=0
  @State private var type=0
  @State private var notice="Changes are local proposals. Check both sides on Mac before applying."
  @State private var ready=false
  private let kinds=[0:"Normal",2:"Lower",10:"Fancy exit",14:"Cave exit",24:"Double shutter",
                     26:"Eye",28:"Small key",30:"Big key",54:"Bottom shutter"]
  private var file:URL {
    URL.applicationSupportDirectory.appendingPathComponent("Yaze/Doors/\(room.version)-\(room.id).json")
  }
  private func save(_ rows:[Door]) {
    guard ready else { return }
    let plan=Plan(revision:room.version,room:room.id,original:room.doorRows ?? [],edited:rows)
    do {
      try FileManager.default.createDirectory(at:file.deletingLastPathComponent(),withIntermediateDirectories:true)
      try JSONEncoder().encode(plan).write(to:file,options:.atomic)
      doors=rows;selected=nil;type=0
      notice="Door proposal saved locally. Room image still shows the Mac save."
    } catch { notice="Could not save this door change." }
  }

  private func apply() {
    guard !doors.contains(where:{$0.id != selected && $0.direction==direction && $0.position==position})
    else { notice="This wall slot already has a door."; return }
    var rows=doors
    if let index=rows.firstIndex(where:{$0.id==selected}) {
      rows[index].direction=direction;rows[index].position=position;rows[index].type=type
    } else {
      let next=max(room.doorRows?.count ?? 0,(rows.map(\.index).max() ?? -1)+1)
      rows.append(Door(index:next,x:-1,y:-1,name:kinds[type] ?? "Door",type:type,position:position,direction:direction))
    }
    save(rows)
  }

  var body:some View {
    Form {
      Section("Room doors") {
        ForEach(doors) { door in
          Button {
            selected=door.id;direction=door.direction;position=door.position;type=door.type
          } label: {
            Text("\(door.direction) · slot \(door.position) · \(kinds[door.type] ?? door.name)" +
                 String(format:" $%02X",door.type))
          }.disabled(door.type>=128 || door.position>11)
        }
        Button("New door") { selected=nil;type=0 }
      }
      Section(selected==nil ? "Add a door" : "Edit selected door") {
        Picker("Wall",selection:$direction) {
          ForEach(["North","South","West","East"],id:\.self) { Text($0) }
        }
        Stepper("Position \(position)",value:$position,in:0...11)
        Picker("Type",selection:$type) {
          ForEach(kinds.keys.sorted(),id:\.self) { Text(kinds[$0] ?? "").tag($0) }
          if kinds[type]==nil { Text(String(format:"Keep $%02X",type)).tag(type) }
        }
        Button("Save door draft") { apply() }
        if let selected {
          Button("Remove from draft",role:.destructive) { save(doors.filter { $0.id != selected }) }
        }
      }.disabled(!ready)
      Text(notice)
      if ready,doors != room.doorRows {
        ShareLink("Share door proposal",item:file)
        Button("Restore saved room doors") { save(room.doorRows ?? []) }
      }
      Text("Expanded doors are read-only. Minish arches use separate scripted warps.").font(.caption)
    }.navigationTitle("Doors").onAppear {
      doors=room.doorRows ?? []
      if FileManager.default.fileExists(atPath:file.path) {
        guard let plan=try? JSONDecoder().decode(Plan.self,from:Data(contentsOf:file)),
              plan.original==doors,plan.revision==room.version,plan.room==room.id else {
          notice="Existing draft differs from this room. Preserved for review.";ready=false;return
        }
        doors=plan.edited
      }
      ready=true
    }
  }
}

/// Pure Swift mirror of desktop `ValidateMessageLineWidths` (`kMaxLineWidth = 32`)
/// with separate reporting for unresolved `[D:xx]` dictionary tokens.
enum TabletDialogueLint {
  struct Line: Equatable {
    let number: Int
    let text: String
    let visibleChars: Int
    let dictionaryTokens: Int
    let breaker: String
    let whitespaceOnly: Bool
    var exceedsLimit: Bool { visibleChars > 32 && !whitespaceOnly }
  }

  static func lines(in message: String) -> [Line] {
    var result: [Line] = []
    var current = ""
    var visible = 0
    var dictTokens = 0
    var allSpaces = true
    var i = message.startIndex
    var lineNum = 1
    while i < message.endIndex {
      let ch = message[i]
      if ch == "[" {
        guard let close = message[i...].firstIndex(of: "]") else { break }
        let token = String(message[i...close])
        i = message.index(after: close)
        if ["[1]", "[2]", "[3]", "[V]", "[K]"].contains(token) {
          result.append(Line(number: lineNum, text: current, visibleChars: visible,
                             dictionaryTokens: dictTokens, breaker: token,
                             whitespaceOnly: allSpaces))
          lineNum += 1
          current = ""
          visible = 0
          dictTokens = 0
          allSpaces = true
        } else {
          if token.hasPrefix("[D:") { dictTokens += 1 }
          current += token
        }
        continue
      }
      if ch != " " { allSpaces = false }
      visible += 1
      current.append(ch)
      i = message.index(after: i)
    }
    if !current.isEmpty || result.isEmpty {
      result.append(Line(number: lineNum, text: current, visibleChars: visible,
                         dictionaryTokens: dictTokens, breaker: "",
                         whitespaceOnly: allSpaces))
    }
    return result
  }

  static func warnings(in message: String) -> [String] {
    lines(in: message).compactMap { line in
      guard line.exceedsLimit else { return nil }
      return "Line \(line.number): \(line.visibleChars) visible characters (max 32)"
    }
  }
}

enum TabletDialogueDraftStore {
  struct Revision: Codable {
    let version, source: String
    let before: TabletLibraryData.Message
    let after: String
  }

  static func folder(version: String, revision: String) -> URL {
    URL.applicationSupportDirectory.appendingPathComponent("Yaze/Dialogue/\(version)/\(revision)")
  }

  static func file(version: String, revision: String, id: Int) -> URL {
    folder(version: version, revision: revision).appendingPathComponent("\(id).json")
  }

  static func loadAll(version: String, revision: String) -> [Int: Revision] {
    let dir = folder(version: version, revision: revision)
    guard let files = try? FileManager.default.contentsOfDirectory(at: dir, includingPropertiesForKeys: nil)
    else { return [:] }
    var result: [Int: Revision] = [:]
    for url in files where url.pathExtension == "json" {
      guard let bytes = try? Data(contentsOf: url),
            let rev = try? JSONDecoder().decode(Revision.self, from: bytes),
            rev.version == version, rev.source == revision else { continue }
      result[rev.before.id] = rev
    }
    return result
  }

  static func exportURL(version: String, revision: String, drafts: [Revision]) throws -> URL {
    struct Bundle: Codable {
      let schema, version, dialogueRevision: String
      let drafts: [Revision]
    }
    let url = FileManager.default.temporaryDirectory
      .appendingPathComponent("yaze-dialogue-drafts-\(version.prefix(8)).json")
    let bundle = Bundle(schema: "yaze.ipad.dialogue_drafts.v1", version: version,
                        dialogueRevision: revision, drafts: drafts.sorted { $0.before.id < $1.before.id })
    try JSONEncoder().encode(bundle).write(to: url, options: .atomic)
    return url
  }
}

struct TabletDialogue:View {
  let client:YazePencilClient
  let page:Int
  let enabled:Bool
  let version:String
  let room:TabletLibraryData?
  @State private var library:TabletLibraryData?
  @State private var query=""
  @State private var section=0
  @State private var scope=0 // 0 All, 1 ROM, 2 Expanded, 3 Drafts, 4 Linked
  @State private var status="Loading dialogue…"
  @State private var drafts:[Int:TabletDialogueDraftStore.Revision]=[:]
  @State private var sending=false
  @State private var reviewMessage=""
  @State private var exportFile:URL?
  private var key:TabletLibraryKey { .init(kind:"dialogue",id:0,variant:0,version:version) }

  private func reloadDrafts() {
    guard let data=library, let rev=data.dialogueRevision else { drafts=[:]; exportFile=nil; return }
    let loaded=TabletDialogueDraftStore.loadAll(version:data.version,revision:rev)
    drafts=loaded
    let changed=loaded.values.filter { $0.after != $0.before.text }
    exportFile=changed.isEmpty ? nil : (try? TabletDialogueDraftStore.exportURL(
      version:data.version,revision:rev,drafts:Array(changed)))
  }

  private func load() async {
    library=try? client.cachedLibrary(key,page:page)
    reloadDrafts()
    if enabled {
      do {
        library=try await client.fetchLibrary(key,page:page)
        status="Paired Mac snapshot"
        reloadDrafts()
        return
      } catch { if Task.isCancelled { return } }
    }
    status=library==nil ? "Connect to the updated Mac helper to download dialogue." : "Last downloaded dialogue"
  }

  private func sendBatchReview(_ data:TabletLibraryData) async {
    guard let rev=data.dialogueRevision else { return }
    let changed=drafts.values.filter { $0.after != $0.before.text }.sorted { $0.before.id < $1.before.id }
    guard !changed.isEmpty else { reviewMessage="No changed drafts to send."; return }
    struct Entry:Encodable { let id:Int; let bank,before,after:String }
    struct Body:Encodable { let version,dialogueRevision:String; let drafts:[Entry] }
    struct Request:Encodable { let anchor:String; let dialogueReview:Body }
    struct Reply:Decodable { let receipt:String; let staged:Int; let area:Int }
    sending=true
    defer { sending=false }
    do {
      let anchor=try TabletWorldPage.source(page).base
      let body=Body(version:data.version,dialogueRevision:rev,drafts:changed.prefix(64).map {
        Entry(id:$0.before.id,bank:$0.before.bank,before:$0.before.text,after:$0.after)
      })
      let response=try await YazePencilClient().call("world",body:JSONEncoder().encode(Request(anchor:anchor,dialogueReview:body)),pageID:page)
      let reply=try JSONDecoder().decode(Reply.self,from:response)
      guard reply.staged>=1,reply.area==page,reply.receipt.count==64,reply.receipt.allSatisfy(\.isHexDigit)
      else { throw YazePencilError.invalid }
      try? StudioDelivery(id:reply.receipt,title:"Dialogue · \(reply.staged) msgs",date:Date()).record(area:page)
      reviewMessage="Mac review \(reply.receipt.prefix(10)) staged (\(reply.staged)). Source unchanged."
    } catch YazePencilError.stale {
      reviewMessage="Mac dialogue changed. Refresh before sending. Drafts kept."
    } catch {
      reviewMessage="Review unconfirmed. Check Wi-Fi and updated Mac helper. Drafts kept."
    }
  }

  @ViewBuilder func link(_ data:TabletLibraryData,_ id:Int?,_ title:String) -> some View {
    if let id,let row=data.messages?.first(where:{$0.id==id}) {
      let draft=drafts[id]
      let modified=draft != nil && draft?.after != row.text
      let conflict=draft != nil && draft?.before.text != row.text
      NavigationLink {
        TabletMessage(data:data,row:row,page:page,enabled:enabled,onSaved:reloadDrafts)
      } label: {
        VStack(alignment:.leading,spacing:3) {
          HStack(spacing:6) {
            Text(title).font(.caption.weight(.semibold))
            if conflict {
              Text("Conflict").font(.caption2.weight(.bold)).foregroundStyle(.orange)
            } else if modified {
              Text("Draft").font(.caption2.weight(.bold)).foregroundStyle(Color.studioAccent)
            }
          }
          Text(String(format:"$%03X · ",id)+(row.text.isEmpty ? "Empty message" : (modified ? (draft?.after ?? row.text) : row.text)))
            .font(.caption).foregroundStyle(.secondary).lineLimit(2)
        }
      }
    } else {
      Text(title+" · No verified message").foregroundStyle(.secondary)
    }
  }

  private func found(_ text:String) -> Bool { query.isEmpty || text.localizedCaseInsensitiveContains(query) }

  private func matchesScope(_ data:TabletLibraryData,_ row:TabletLibraryData.Message) -> Bool {
    switch scope {
    case 1: return row.bank == "ROM"
    case 2: return row.bank != "ROM"
    case 3: return drafts[row.id] != nil && drafts[row.id]?.after != row.text
    case 4:
      return (data.spriteLinks ?? []).contains { $0.message == row.id }
        || (data.chestLinks ?? []).contains { $0.message == row.id }
    default: return true
    }
  }

  var body:some View {
    let draftCount=drafts.values.filter { $0.after != $0.before.text }.count
    List {
      Section {
        Text(status).font(.caption).foregroundStyle(.secondary)
        if draftCount > 0 {
          HStack(spacing:10) {
            Text("\(draftCount) local draft\(draftCount == 1 ? "" : "s")")
              .font(.caption.weight(.semibold)).foregroundStyle(Color.studioAccent)
            Spacer()
            if let exportFile {
              ShareLink("Export",item:exportFile).font(.caption.weight(.semibold))
            }
            if let data=library, enabled {
              Button(sending ? "Sending…" : "Send review") {
                Task { await sendBatchReview(data) }
              }.font(.caption.weight(.semibold)).disabled(sending)
                .accessibilityIdentifier("dialogue.sendReview")
            }
          }
        }
        if !reviewMessage.isEmpty {
          Text(reviewMessage).font(.caption).foregroundStyle(.secondary)
        }
      }
      if let data=library {
        Picker("Show",selection:$section) {
          Text("Messages").tag(0)
          Text("Sprites").tag(1)
          Text("Items & chests").tag(2)
        }.pickerStyle(.segmented)
        if section==0 {
          ScrollView(.horizontal) {
            HStack(spacing:8) {
              ForEach(Array(["All","ROM","Expanded","Drafts","Linked"].enumerated()),id:\.offset) { idx, title in
                Button(title) { scope = idx }
                  .font(.caption.weight(.semibold))
                  .padding(.horizontal,12).frame(minHeight:34)
                  .background(scope == idx ? Color.studioAccent.opacity(0.18) : Color(uiColor:.tertiarySystemFill),
                              in:Capsule())
                  .foregroundStyle(scope == idx ? Color.studioAccent : .primary)
                  .accessibilityAddTraits(scope == idx ? .isSelected : [])
                  .accessibilityIdentifier("dialogue.scope.\(idx)")
              }
            }.padding(.vertical,2)
          }.scrollIndicators(.hidden)
            .accessibilityIdentifier("dialogue.scope")
          ForEach(data.messages ?? []) { row in
            if matchesScope(data,row) && found(String(format:"$%03X ",row.id)+row.text+(drafts[row.id]?.after ?? "")) {
              link(data,row.id,row.bank)
            }
          }
        } else if section==1 {
          Text("Literal sprite script references. Conditional dialogue can vary.").font(.caption)
          if let room {
            ForEach(Array((room.actors ?? []).enumerated()),id:\.offset) { _,actor in
              let matches=(data.spriteLinks ?? []).filter { $0.sprite==actor.sprite }
              let title=String(format:"$%02X · %@ (%d,%d)",actor.sprite,actor.name,actor.x,actor.y)
              if found(title) {
                if matches.isEmpty { link(data,nil,title) }
                ForEach(matches) { ref in link(data,ref.message,title+" · "+ref.name) }
              }
            }
          } else {
            ForEach(data.spriteLinks ?? []) { ref in
              let title=String(format:"$%02X · %@",ref.sprite,ref.name)
              if found(title) { link(data,ref.message,title) }
            }
          }
        } else {
          Text("Native item receipt entries. Scripts can override these messages.").font(.caption)
          ForEach(data.chestLinks ?? []) { c in
            let title=String(format:"$%03X · Chest %d · %@ ($%02X)",c.room,c.index+1,c.name,c.item)
            if (room==nil || room?.id==c.room) && found(title) { link(data,c.message,title) }
          }
        }
      }
    }.navigationTitle("Dialogue").searchable(text:$query,prompt:"Name, text or $ID")
      .onChange(of:section) { _,_ in query="" }
      .onAppear { reloadDrafts() }
      .refreshable { await load() }
      .task { if library==nil { section=room==nil ? 0 : 2;await load() } }
  }
}

struct TabletMessage:View {
  typealias Revision = TabletDialogueDraftStore.Revision
  let data:TabletLibraryData
  let row:TabletLibraryData.Message
  var page:Int = TabletResume.lastArea
  var enabled:Bool = false
  var onSaved: (() -> Void)? = nil
  @State private var text=""
  @State private var status=""
  @State private var ready=false
  @State private var saved:String?
  @State private var sending=false
  private var file:URL {
    TabletDialogueDraftStore.file(version:data.version,revision:data.dialogueRevision ?? "",id:row.id)
  }
  private static let tokens = ["[2]", "[3]", "[K]", "[V]", "[CH2I]", "[L]"]

  private func saveDraft() {
    do {
      let draft=Revision(version:data.version,source:data.dialogueRevision ?? "",before:row,after:text)
      try FileManager.default.createDirectory(at:file.deletingLastPathComponent(),withIntermediateDirectories:true)
      try JSONEncoder().encode(draft).write(to:file,options:.atomic)
      saved=text;status="Saved locally. All linked uses share this message."
      onSaved?()
    } catch { status="Could not save this draft." }
  }

  private func sendReview() async {
    guard let rev=data.dialogueRevision, text != row.text else { return }
    struct Entry:Encodable { let id:Int; let bank,before,after:String }
    struct Body:Encodable { let version,dialogueRevision:String; let drafts:[Entry] }
    struct Request:Encodable { let anchor:String; let dialogueReview:Body }
    struct Reply:Decodable { let receipt:String; let staged:Int; let area:Int }
    sending=true
    defer { sending=false }
    do {
      let anchor=try TabletWorldPage.source(page).base
      let body=Body(version:data.version,dialogueRevision:rev,drafts:[Entry(id:row.id,bank:row.bank,before:row.text,after:text)])
      let response=try await YazePencilClient().call("world",body:JSONEncoder().encode(Request(anchor:anchor,dialogueReview:body)),pageID:page)
      let reply=try JSONDecoder().decode(Reply.self,from:response)
      guard reply.staged==1,reply.area==page,reply.receipt.count==64,reply.receipt.allSatisfy(\.isHexDigit)
      else { throw YazePencilError.invalid }
      try? StudioDelivery(id:reply.receipt,title:String(format:"Dialogue $%03X",row.id),date:Date()).record(area:page)
      status="Mac review \(reply.receipt.prefix(10)) staged. Project unchanged."
    } catch YazePencilError.stale {
      status="Mac dialogue changed. Refresh library. Local draft kept."
    } catch {
      status="Review unconfirmed. Check Wi-Fi and updated Mac helper. Local draft kept."
    }
  }

  var body:some View {
    let lines=TabletDialogueLint.lines(in:text)
    let warnings=TabletDialogueLint.warnings(in:text)
    Form {
      Section(row.bank) {
        Text(row.text.isEmpty ? "Empty message" : row.text).textSelection(.enabled)
      }
      Section("Draft on this iPad") {
        TextEditor(text:$text).font(.body.monospaced()).frame(minHeight:150)
          .accessibilityIdentifier("dialogue.editor")
        ScrollView(.horizontal) {
          HStack(spacing:8) {
            ForEach(Self.tokens,id:\.self) { token in
              Button(token) { text += token }
                .font(.caption.monospaced().weight(.semibold))
                .buttonStyle(.bordered).controlSize(.small)
            }
          }
        }.scrollIndicators(.hidden)
        Text("Keep control codes in brackets. Check encoding and line breaks on Mac.").font(.caption)
        HStack(spacing:16) {
          Button("Save draft") { saveDraft() }.disabled(!ready || saved==text)
          if ready && text != row.text {
            Button("Reset") { text=row.text }
          }
          if ready && enabled && saved==text && text != row.text {
            Button(sending ? "Sending…" : "Send to Mac") { Task { await sendReview() } }
              .disabled(sending)
          }
        }
        if !status.isEmpty { Text(status).font(.caption) }
        if saved==text { ShareLink("Share dialogue draft",item:file) }
      }
      Section("Textbox check (max 32 chars/line)") {
        ForEach(lines,id:\.number) { line in
          VStack(alignment:.leading,spacing:2) {
            HStack {
              Text("L\(line.number)").font(.caption2.monospaced().weight(.bold))
                .foregroundStyle(line.exceedsLimit ? .orange : .secondary)
              Text("\(line.visibleChars)/32" + (line.dictionaryTokens > 0 ? " + \(line.dictionaryTokens) [D:]" : ""))
                .font(.caption2.monospaced())
                .foregroundStyle(line.exceedsLimit ? .orange : .secondary)
              Spacer()
              if !line.breaker.isEmpty {
                Text(line.breaker).font(.caption2.monospaced()).foregroundStyle(Color.studioAccent)
              }
            }
            Text(line.text.isEmpty ? " " : line.text)
              .font(.caption.monospaced())
              .foregroundStyle(line.exceedsLimit ? .orange : .primary)
          }
        }
        if !warnings.isEmpty {
          Label(warnings.joined(separator:" · "),systemImage:"exclamationmark.triangle")
            .font(.caption).foregroundStyle(.orange)
        }
      }
      Section("Linked uses") {
        ForEach((data.spriteLinks ?? []).filter { $0.message==row.id }) { ref in
          Text(String(format:"Sprite $%02X · %@",ref.sprite,ref.name))
        }
        ForEach((data.chestLinks ?? []).filter { $0.message==row.id }) { c in
          Text(String(format:"Room $%03X · Chest %d · %@",c.room,c.index+1,c.name))
        }
      }
    }.navigationTitle(String(format:"Message $%03X",row.id)).onAppear {
      guard !ready else { return }
      text=row.text
      if FileManager.default.fileExists(atPath:file.path) {
        guard let draft=try? JSONDecoder().decode(Revision.self,from:Data(contentsOf:file)),
              draft.before.text==row.text,draft.before.id==row.id,draft.version==data.version,
              draft.source==data.dialogueRevision else { status="Saved draft conflicts with source.";return }
        text=draft.after;saved=text
      }
      ready=true
    }
  }
}

// A saved library draft travels over the same paired connection as terrain.
// The Mac reopens its own source before acknowledging a review copy.
struct TabletMacReview: View {
  let key: TabletLibraryKey
  var original: [[Int]]? = nil
  var rows: [[Int]]? = nil
  var study: String? = nil
  var fingerprint: String? = nil
  var pixels: Data? = nil
  @Binding var message: String
  @Environment(\.studioPage) private var studioPage
  @State private var sending = false
  @AppStorage("Yaze.World.sync") private var sync = true

  private struct Draft: Encodable {
    let key: TabletLibraryKey
    let original, rows: [[Int]]?
    let study, fingerprint: String?
    let pixels: Data?
  }
  private struct Request: Encodable {
    let anchor: String
    let editorReview: Draft
  }
  private struct Reply: Decodable {
    let key: TabletLibraryKey
    let area: Int
    let receipt: String
    let staged: Int
  }

  var body: some View {
    Button(sending ? "Sending…" : "Send to Mac for review", systemImage: "desktopcomputer") {
      sending = true
      Task { @MainActor in
        defer { sending = false }
        do {
          let area = studioPage ?? TabletResume.lastArea
          let draft = Draft(key:key,original:original,rows:rows,study:study,fingerprint:fingerprint,pixels:pixels)
          let anchor = try TabletWorldPage.source(area).base
          let body = try JSONEncoder().encode(Request(anchor:anchor,editorReview:draft))
          guard body.count <= 32768 else {
            message = "Too large for one review. Saved on this device."
            return
          }
          let result = try await YazePencilClient().call("world",body:body,pageID:area)
          let reply = try JSONDecoder().decode(Reply.self,from:result)
          guard reply.key == key, reply.staged == 1, reply.area == area,
                try TabletWorldPage.source(area).base == anchor,
                reply.receipt.count == 64, reply.receipt.allSatisfy(\.isHexDigit) else { throw YazePencilError.invalid }
          let title = String(format: key.kind == "room" ? "Room $%03X" : "Sheet $%02X", key.id) +
            (study.map { " · " + $0 } ?? "")
          do { try StudioDelivery(id: reply.receipt, title: title, date: Date()).record(area: area) }
          catch { message = "Mac received this review. Couldn’t save a local receipt."; return }
          message = "Mac review \(reply.receipt.prefix(10)) saved. Project unchanged."
        } catch YazePencilError.stale {
          message = "Mac source changed. Refresh the library. Local draft kept."
        } catch {
          message = "Review unconfirmed. Check Wi-Fi and the updated Mac helper. Local draft kept."
        }
      }
    }.disabled(sending || !sync).frame(minHeight:44)
  }
}
