import Foundation
import CryptoKit

// A host is a physical page, even when it is a child of a larger area.
// Only the Mac renderer can resolve an overlay or a graphics window.
struct TabletWorldTarget: Codable, Hashable {
  enum Kind: String, Codable { case playable, relocated, legacy, minish }
  enum World: String, Codable { case light, dark, special, minish }
  let kind: Kind
  let page, source: Int
  let background, weather: Bool
  let key, source_sha256: String

  var layer: String {
    switch kind {
    case .playable, .minish: return "Terrain"
    default: return (background ? "Background" : "Foreground") + (weather ? " · Weather" : "")
    }
  }
  var valid: Bool {
    guard source_sha256.utf8.count == 64, source_sha256.allSatisfy({ $0.isHexDigit }),
          key == "\(kind.rawValue)-\(page)-\(source)-" + (weather ? "weather" : "normal")
            + (background ? "-background" : "") else { return false }
    switch kind {
    case .playable: return (0..<192).contains(page) && source == page && !background && !weather
    case .minish: return (192...207).contains(page) && source == page && !background && !weather
    case .legacy: return (0..<192).contains(page) && (0..<192).contains(source) && !weather
    case .relocated: return (0..<192).contains(page) && (0..<65535).contains(source)
    }
  }
}

struct TabletWorldMarker: Codable, Equatable {
  enum Kind: String, Codable, CaseIterable { case entrance, exit, hole, item, warp }
  let kind: Kind
  let code, x, y: Int // local pixels, including original sub-tile offsets
  let arrival: TabletWorldTarget?
  var valid: Bool {
    (0..<512).contains(x) && (0..<512).contains(y) &&
    (0...(kind == .item ? 255 : 65535)).contains(code) &&
    (arrival?.valid ?? true) && (kind != .warp || arrival != nil) && (kind != .item || arrival == nil)
  }
}

struct TabletWorldSource: Codable, Equatable {
  let project, revision: String
  let target: TabletWorldTarget
  let parent: Int
  let world: TabletWorldTarget.World? // nil means the tablet has terrain only
  let phase: Int?
  let count: Int
  let tiles: [Int]
  let collision: [Int]? // resolved by Tile16, never inferred from its image
  let markers: [TabletWorldMarker]
  let sheets: [Int]?
  let palette: Int?
  let atlas: Data?
  var valid: Bool {
    guard target.valid, !project.isEmpty, !revision.isEmpty,
          (1...65536).contains(count), tiles.count == 1024,
          tiles.allSatisfy({ (0..<count).contains($0) }),
          markers.allSatisfy(\.valid), markers.isEmpty || target.kind == .playable,
          phase.map({ (0...2).contains($0) }) ?? true,
          sheets?.allSatisfy({ (0...65535).contains($0) }) ?? true,
          palette.map({ (0...65535).contains($0) }) ?? true else { return false }
    if let collision, collision.count != count || collision.contains(where: { !(0...255).contains($0) }) {
      return false
    }
    if target.kind == .minish { return parent == target.page && world == .minish }
    return (0...target.page).contains(parent) && parent/64 == target.page/64 &&
      (0...1).contains(target.page%8-parent%8) && (0...1).contains(target.page/8-parent/8) &&
      (target.kind == .playable || world != nil)
  }

  var title: String {
    let region: String
    switch target.page {
    case 0..<64: region = "Light"
    case 64..<128: region = "Dark"
    case 128..<160: region = "Special"
    case 160..<192: region = "Expanded"
    default: region = "Minish"
    }
    return String(format:"%@ $%02X · %@ $%02X · %@", region, target.page,
                  target.kind.rawValue, target.source, target.layer)
  }
}

enum TabletWorldStudio: String, CaseIterable, Hashable {
  case graphics = "Graphics", palette = "Palette", catalog = "Catalog", planArt = "Plan Art"
}
struct TabletWorldContext {
  let source: TabletWorldSource
  let cells, values: [Int]
  let sheet, slot: Int?
  let quadrant, selectedCell: Int
  let canvasPhase: Int?
}
enum TabletWorldRoute {
  case map(Int)
  case studio(TabletWorldStudio, TabletWorldContext)
}

struct TabletWorldDraft: Codable, Equatable {
  enum Edit: Codable, Equatable {
    case assign(Int, Int)
    case compose(Int, [Int])
    case collision(Int, Int)
    case marker(Int, TabletWorldMarker?)
    case idea(UUID, Int?, Int) // local Tile16 mockup, never a Mac catalog path
  }
  struct State: Equatable {
    var tiles: [Int]
    var collision: [Int:Int] = [:] // proposals apply only to the selected occurrence
    var markers: [TabletWorldMarker]
    struct Idea: Equatable, Identifiable {
      let id: UUID
      let cell, tile: Int
    }
    var ideas: [Idea] = []
  }
  enum Issue: Error { case invalid, stale }
  let source: TabletWorldSource
  private(set) var past: [Edit] = []
  private(set) var future: [Edit] = []

  static func block(_ cell: Int) -> [Int] {
    let top = cell & ~33
    return [top, top+1, top+32, top+33]
  }

  private func apply(_ edit: Edit, to state: inout State) throws {
    switch edit {
    case let .assign(i,v):
      guard state.tiles.indices.contains(i), (0..<source.count).contains(v) else { throw Issue.invalid }
      state.tiles[i] = v
      state.collision[i] = nil
    case let .compose(i,values):
      guard state.tiles.indices.contains(i), i & 33 == 0, values.count == 4,
            values.allSatisfy({ (0..<source.count).contains($0) }) else { throw Issue.invalid }
      for (cell,v) in zip(Self.block(i),values) where state.tiles[cell] != v {
        try apply(.assign(cell,v), to:&state)
      }
    case let .collision(i,v):
      guard state.tiles.indices.contains(i), (0...255).contains(v),
            let table = source.collision else { throw Issue.invalid }
      state.collision[i] = v == table[state.tiles[i]] ? nil : v
    case let .idea(id,cell,tile):
      let existing = state.ideas.firstIndex { $0.id == id }
      if let cell {
        guard state.tiles.indices.contains(cell), (0..<source.count).contains(tile) else { throw Issue.invalid }
        let idea = State.Idea(id:id,cell:cell,tile:tile)
        if let existing { state.ideas[existing] = idea } else { state.ideas.append(idea) }
      } else {
        guard let existing else { throw Issue.invalid }
        state.ideas.remove(at:existing)
      }
    case let .marker(i,value):
      guard source.target.kind == .playable, (0...state.markers.count).contains(i),
            value?.valid != false else { throw Issue.invalid }
      if let value {
        if i == state.markers.count { state.markers.append(value) }
        else { state.markers[i] = value }
      } else {
        guard state.markers.indices.contains(i) else { throw Issue.invalid }
        state.markers.remove(at:i)
      }
    }
  }

  func current() throws -> State {
    guard source.valid else { throw Issue.invalid }
    var state = State(tiles:source.tiles, markers:source.markers)
    for edit in past { try apply(edit,to:&state) }
    return state
  }
  mutating func record(_ edit: Edit) throws {
    var state = try current()
    let before = state
    try apply(edit,to:&state)
    guard state != before else { return }
    past.append(edit)
    future.removeAll()
  }
  mutating func undo() { if let edit = past.popLast() { future.append(edit) } }
  mutating func redo() { if let edit = future.popLast() { past.append(edit) } }

  // Keep one file per project and surface. Never hide stale work behind a new revision.
  struct Store {
    let root: URL
    let source: TabletWorldSource
    var file: URL {
      let key = SHA256.hash(data: Data(source.project.utf8)).map { String(format:"%02x",$0) }.joined()
      return root.appendingPathComponent(key).appendingPathComponent(source.target.key + ".json")
    }
    func open() throws -> TabletWorldDraft {
      guard source.valid else { throw Issue.invalid }
      guard FileManager.default.fileExists(atPath:file.path) else { return TabletWorldDraft(source:source) }
      let draft = try JSONDecoder().decode(TabletWorldDraft.self,from:Data(contentsOf:file))
      guard draft.source == source else { throw Issue.stale }
      var probe = draft
      while !probe.future.isEmpty { probe.redo() }
      _ = try probe.current()
      return draft
    }
    @MainActor func save(_ draft: TabletWorldDraft, replacing prior: TabletWorldDraft) throws {
      guard draft.source == source, try open() == prior else { throw Issue.stale }
      _ = try draft.current()
      try FileManager.default.createDirectory(at:file.deletingLastPathComponent(),withIntermediateDirectories:true)
      try JSONEncoder().encode(draft).write(to:file,options:.atomic)
    }
  }
}

#if os(iOS) || WORLD_ADAPTER_TEST
extension TabletWorldSource {
  static func page(_ map: YazePencilMap, area: WorldArea?) throws -> Self {
    let page = try TabletWorldPage.source(map.map)
    guard map.target == "\(page.base)-\(map.map)", map.isValid else { throw TabletWorldDraft.Issue.invalid }
    guard let area, area.valid(for:map.map) else { throw TabletWorldDraft.Issue.invalid }
    let parent = area.parents[map.map]
    let pins = area.pins.compactMap { pin -> TabletWorldMarker? in
      guard pin.page == map.map, let kind = TabletWorldMarker.Kind(rawValue:pin.kind.lowercased()),
            kind != .warp else { return nil }
      return .init(kind:kind,code:pin.code,x:pin.x,y:pin.y,arrival:nil)
    }
    let target = TabletWorldTarget(kind:.playable,page:map.map,source:map.map,background:false,
      weather:false,key:"playable-\(map.map)-\(map.map)-normal",source_sha256:page.base)
    return Self(project:page.base,revision:map.revision,target:target,parent:parent,world:nil,
      phase:nil,count:page.count,tiles:map.tiles,collision:nil,markers:pins,sheets:nil,
      palette:nil,atlas:map.atlas)
  }

  static func installed(for map: YazePencilMap, area: WorldArea?) throws -> [Self] {
    let basic = try page(map,area:area)
    guard basic.valid else { throw TabletWorldDraft.Issue.invalid }
    let url = TabletWorldPage.root.appendingPathComponent("world-targets.json")
    guard FileManager.default.fileExists(atPath:url.path) else { return [basic] }
    let list = try JSONDecoder().decode([Self].self,from:Data(contentsOf:url))
    guard Set(list.map { $0.target.key }).count == list.count,
          list.allSatisfy({ $0.valid && $0.project == basic.project &&
            ($0.target.page != map.map || $0.parent == basic.parent) }) else {
      throw TabletWorldDraft.Issue.invalid
    }
    let current = list.first { $0.target.key == basic.target.key }
    if let current {
      guard current.tiles == basic.tiles, current.revision == basic.revision,
            current.parent == basic.parent, current.count == basic.count else { throw TabletWorldDraft.Issue.stale }
    }
    return [current ?? basic] + list.filter {
      $0.target.kind == .minish || ($0.target.kind != .playable && $0.target.page == map.map)
    }
  }
}

#endif

#if os(iOS)
import SwiftUI

// Present a destination above the tools, keeping camera and local selection alive.
// Only register editors which consume the full reference. A general sheet browser
// is not a safe replacement for a bound Graphics route.
struct TabletWorldMenu: View {
  typealias Destination = (TabletWorldContext) -> AnyView
  let sources: [TabletWorldSource]
  let cell, brush: Int
  var initialIndex = 0
  let phase: Int?
  var editors: [TabletWorldStudio:Destination] = [:]
  let navigate: (Int) -> Void
  private struct Request: Identifiable {
    let id = UUID()
    let view: AnyView
  }
  @State private var request: Request?
  @State private var warning = false

  var body: some View {
    TabletWorldTools(sources:sources,cell:cell,brush:brush,initialIndex:initialIndex,available:Set(editors.keys),canvasPhase:phase) { action in
      switch action {
      case .map(let page):
        guard let project = sources.first?.project,
              (try? TabletWorldPage.source(page).base) == project else { warning = true; return }
        navigate(page)
      case let .studio(studio,context):
        if let open = editors[studio] { request = Request(view:open(context)) }
      }
    }
    .fullScreenCover(item:$request) { item in
      NavigationStack {
        item.view.toolbar { ToolbarItem(placement:.cancellationAction) { Button("Done") { request = nil } } }
      }
    }
    .alert("Map unavailable in this project",isPresented:$warning) { Button("OK") {} }
  }
}

struct TabletWorldTools: View {
  let sources: [TabletWorldSource]
  let cell, brush: Int
  var initialIndex = 0
  var available: Set<TabletWorldStudio> = []
  var canvasPhase: Int? = nil
  let route: (TabletWorldRoute) -> Void
  @Environment(\.dismiss) private var dismiss
  @State private var index = 0
  @State private var selection = 0
  @State private var tile = 0
  @State private var square = [0,0,0,0]
  @State private var quadrant = 0
  @State private var sheet = 0
  @State private var behavior = 0
  @State private var marker = -1
  @State private var kind = TabletWorldMarker.Kind.item
  @State private var code = 0
  @State private var arrival = -1
  @State private var destination = 0
  @State private var explicitArrival: TabletWorldTarget?
  @State private var showCatalog = false
  @State private var draft: TabletWorldDraft?
  @State private var state: TabletWorldDraft.State?
  @State private var atlas: CGImage?
  @State private var message = ""
  @State private var positions = [Int:Int]()

  private func store(_ source: TabletWorldSource) -> TabletWorldDraft.Store {
    .init(root:URL.applicationSupportDirectory.appendingPathComponent("Yaze/WorldTools"),source:source)
  }
  private func select(_ value: Int) {
    guard let state, state.tiles.indices.contains(value) else { return }
    selection = value
    positions[index] = value
    let cells = TabletWorldDraft.block(value)
    quadrant = cells.firstIndex(of:value) ?? 0
    square = cells.map { state.tiles[$0] }
    behavior = state.collision[value] ?? sources[index].collision?[state.tiles[value]] ?? 0
  }
  private func load() {
    draft = nil
    state = nil
    atlas = nil
    marker = -1
    arrival = -1
    explicitArrival = nil
    sheet = 0
    guard sources.indices.contains(index) else { message = "Download a resolved map first."; return }
    let source = sources[index]
    do {
      let saved = try store(source).open()
      state = try saved.current()
      draft = saved
      if let data = source.atlas, let image = UIImage(data:data)?.cgImage,
         image.width == 128, image.height >= ((source.count+7)/8)*16 { atlas = image }
      select(positions[index] ?? (index == 0 && (0..<1024).contains(cell) ? cell : 0))
      tile = index == 0 && (0..<source.count).contains(brush) ? brush : square[quadrant]
      destination = sources[0].target.page
      message = saved.past.isEmpty ? "Source loaded" : "Reopened iPad draft"
    } catch { message = "Source changed or unreadable. Previous draft retained." }
  }
  private func change(_ action: (inout TabletWorldDraft) throws -> Void) {
    guard let draft else { return }
    do {
      var next = draft
      try action(&next)
      let updated = try next.current()
      try store(next.source).save(next,replacing:draft)
      self.draft = next
      state = updated
      marker = -1
      arrival = -1
      explicitArrival = nil
      select(selection)
      message = "Saved on this iPad · \(next.past.count) edits"
    } catch { message = "Edit refused. Reopen to check the source and draft." }
  }

  @ViewBuilder private func sample(_ value: Int) -> some View {
    HStack {
      if let image = atlas?.cropping(to:CGRect(x:value%8*16,y:value/8*16,width:16,height:16)) {
        Image(decorative:image,scale:1).interpolation(.none).resizable().frame(width:40,height:40)
      }
      Text(String(format:"$%03X",value)).monospacedDigit()
    }.frame(minHeight:44)
  }

  private func preview(_ image: CGImage, _ current: TabletWorldDraft.State) -> some View {
    Canvas { context,size in
      let unit = size.width / 32
      func rect(_ i:Int) -> CGRect {
        CGRect(x:CGFloat(i%32)*unit,y:CGFloat(i/32)*unit,width:unit,height:unit)
      }
      var cache = [Int:GraphicsContext.ResolvedImage]()
      func stamp(_ id:Int, at i:Int) {
        if cache[id] == nil, let crop = image.cropping(to:CGRect(x:id%8*16,y:id/8*16,width:16,height:16)) {
          cache[id] = context.resolve(Image(decorative:crop,scale:1).interpolation(.none))
        }
        if let tile = cache[id] { context.draw(tile,in:rect(i)) }
      }
      for (i,id) in current.tiles.enumerated() { stamp(id,at:i) }
      for idea in current.ideas {
        stamp(idea.tile,at:idea.cell)
        context.stroke(Path(rect(idea.cell)),with:.color(.orange),lineWidth:1)
      }
      for pin in current.markers {
        let i = pin.y/16*32 + pin.x/16
        context.fill(Path(ellipseIn:rect(i).insetBy(dx:unit/4,dy:unit/4)),with:.color(.pink))
      }
      context.stroke(Path(rect(selection)),with:.color(.black),lineWidth:4)
      context.stroke(Path(rect(selection)),with:.color(.white),lineWidth:2)
    }
    .aspectRatio(1,contentMode:.fit)
    .overlay {
      GeometryReader { frame in
        Color.clear.contentShape(Rectangle()).onTapGesture { point in
          let unit = max(1,frame.size.width)/32
          select(min(31,Int(point.y/unit))*32 + min(31,Int(point.x/unit)))
        }
      }
    }
    .accessibilityLabel("Draft map. Select a cell with the column and row controls.")
  }

  private func terrain(_ source: TabletWorldSource, _ current: TabletWorldDraft.State) -> some View {
    Group {
      Section("Tile16 · local cell") {
        if let atlas { preview(atlas,current) }
        Stepper("Column \(selection%32)",value:Binding(get:{ selection%32 },
          set:{ select(selection/32*32+$0) }),in:0...31)
        Stepper("Row \(selection/32)",value:Binding(get:{ selection/32 },
          set:{ select($0*32+selection%32) }),in:0...31)
        Button { tile = current.tiles[selection] } label: {
          HStack { Text("Sample"); sample(current.tiles[selection]) }
        }
        Stepper(value:$tile,in:0...(source.count-1)) { sample(tile) }
        if atlas != nil {
          Button("Browse Tile16 catalog") { showCatalog = true }
            .fullScreenCover(isPresented:$showCatalog) {
              NavigationStack {
                ScrollView {
                  LazyVGrid(columns:[GridItem(.adaptive(minimum:124))]) {
                    ForEach(0..<source.count,id:\.self) { id in
                      Button { tile = id; showCatalog = false } label: { sample(id) }.buttonStyle(.bordered)
                    }
                  }
                }.navigationTitle("Tile16 catalog")
                  .toolbar { Button("Cancel") { showCatalog = false } }
              }
            }
        }
        Button("Assign Tile16 here") { change { try $0.record(.assign(selection,tile)) } }
          .disabled(tile == current.tiles[selection])
        if let table = source.collision {
          Stepper(String(format:"Collision $%02X",behavior),value:$behavior,in:0...255)
          Button("Propose collision here") { change { try $0.record(.collision(selection,behavior)) } }
            .disabled(behavior == (current.collision[selection] ?? table[current.tiles[selection]]))
        } else { Text("Collision requires a resolved Tile16 table.").foregroundStyle(.secondary) }
      }
      Section("Tile32 · aligned block") {
        LazyVGrid(columns:[GridItem(.flexible()),GridItem(.flexible())]) {
          ForEach(0..<4,id:\.self) { i in
            Button { quadrant = i; square[i] = tile } label: { sample(square[i]) }
              .buttonStyle(.bordered).tint(i == quadrant ? Color.accentColor : .secondary)
          }
        }
        Text("Tap a quadrant to use the selected Tile16. Changing cells resets the preview.")
        Button("Stamp Tile32") {
          change { try $0.record(.compose(selection & ~33,square)) }
        }.disabled(square == TabletWorldDraft.block(selection).map { current.tiles[$0] })
      }
    }
  }

  private func entities(_ current: TabletWorldDraft.State) -> some View {
    Section("Items and transitions") {
      Picker("Record",selection:$marker) {
        Text("New").tag(-1)
        ForEach(current.markers.indices,id:\.self) { i in
          let pin = current.markers[i]
          Text("\(pin.kind.rawValue) \(pin.code) · \(pin.x), \(pin.y) px").tag(i)
        }
      }.onChange(of:marker) { _,i in
        explicitArrival = nil
        guard current.markers.indices.contains(i) else { return }
        let pin = current.markers[i]
        kind = pin.kind
        code = pin.code
        arrival = sources.firstIndex { $0.target == pin.arrival } ?? -1
        if arrival == -1 { explicitArrival = pin.arrival }
        select(pin.y/16*32 + pin.x/16)
      }
      Picker("Type",selection:$kind) {
        ForEach(TabletWorldMarker.Kind.allCases,id:\.self) { Text($0.rawValue.capitalized).tag($0) }
      }.onChange(of:kind) { _,value in if value == .item { code = min(255,code); arrival = -1 } }
      TextField("Decimal ID",value:$code,format:.number).keyboardType(.numberPad)
      if kind != .item {
        Picker("Arrival",selection:$arrival) {
          Text(explicitArrival?.key ?? "Unresolved").tag(-1)
          ForEach(sources.indices,id:\.self) { Text(sources[$0].title).tag($0) }
        }
        if sources.indices.contains(arrival) {
          Button("Inspect arrival") { index = arrival }
        } else if let target = explicitArrival, target.kind == .playable {
          Button("Inspect arrival") { route(.map(target.page)) }
        }
        Button("Use playable map " + String(format:"$%02X",destination) + " as arrival") {
          do {
            let page = try TabletWorldPage.source(destination)
            guard page.base == sources[index].project else { throw TabletWorldDraft.Issue.stale }
            explicitArrival = .init(kind:.playable,page:destination,source:destination,
              background:false,weather:false,key:"playable-\(destination)-\(destination)-normal",
              source_sha256:page.base)
            arrival = -1
          } catch { message = "Destination not available for this project." }
        }
      }
      let old = current.markers.indices.contains(marker) ? current.markers[marker] : nil
      let pin = TabletWorldMarker(kind:kind,code:code,x:selection%32*16 + (old?.x ?? 0)%16,
        y:selection/32*16 + (old?.y ?? 0)%16,
        arrival:kind == .item ? nil : (sources.indices.contains(arrival) ? sources[arrival].target : explicitArrival))
      Button(marker < 0 ? "Add at selected cell" : "Update at selected cell") {
        change { try $0.record(.marker(marker < 0 ? current.markers.count : marker,pin)) }
      }.disabled(!pin.valid || pin == old)
      if old != nil {
        Button("Remove from draft",role:.destructive) { change { try $0.record(.marker(marker,nil)) } }
      }
      if kind == .warp && pin.arrival == nil { Text("Choose an explicit destination for a warp.") }
    }
  }

  private func ideas(_ current: TabletWorldDraft.State) -> some View {
    Section("Plan Art · local Tile16 ideas") {
      Button("Place selected Tile16 here") { change { try $0.record(.idea(UUID(),selection,tile)) } }
      ForEach(current.ideas) { idea in
        HStack {
          sample(idea.tile)
          Text("\(idea.cell%32), \(idea.cell/32)")
          Spacer()
          Menu("Edit") {
            Button("Locate") { select(idea.cell) }
            Button("Move here") { change { try $0.record(.idea(idea.id,selection,idea.tile)) } }
            Button("Remove",role:.destructive) { change { try $0.record(.idea(idea.id,nil,idea.tile)) } }
          }
        }
      }
      Text("Ideas stay separate from terrain and published artwork.").font(.footnote)
    }
  }

  private func connections(_ source: TabletWorldSource, _ current: TabletWorldDraft.State) -> some View {
    Section("Open with selection") {
      let sheets = source.sheets ?? []
      if !sheets.isEmpty {
        Picker("Sheet slot",selection:$sheet) {
          ForEach(sheets.indices,id:\.self) { i in Text("\(i) · \(sheets[i])").tag(i) }
        }
      }
      ForEach(TabletWorldStudio.allCases,id:\.self) { studio in
        Button(studio.rawValue) {
          let cells = TabletWorldDraft.block(selection)
          route(.studio(studio,.init(source:source,cells:cells,values:cells.map { current.tiles[$0] },
            sheet:sheets.indices.contains(sheet) ? sheets[sheet] : nil,
            slot:sheets.indices.contains(sheet) ? sheet : nil,quadrant:quadrant,selectedCell:selection,canvasPhase:canvasPhase)))
        }.disabled(!available.contains(studio) ||
          (studio == .graphics && (sheets.isEmpty || source.world == nil || source.phase == nil)))
      }
      Text("Unavailable tools require a matching Mac binding and editor.")
    }
  }

  var body: some View {
    NavigationStack {
      Form {
        Section {
          Picker("Surface",selection:$index) {
            ForEach(sources.indices,id:\.self) { Text(sources[$0].title).tag($0) }
          }.onChange(of:index) { _,_ in load() }
          if !sources.contains(where:{ $0.target.kind == .minish }) {
            Text("Minish World requires native project pages.")
          }
          if !sources.contains(where:{ $0.target.kind == .legacy || $0.target.kind == .relocated }) {
            Text("No resolved subscreen layers for this host.")
          }
          Text(message)
          Text("Local proposals only. Canvas, Mac and game data stay unchanged.").font(.footnote)
        }
        if let draft, let state {
          let source = draft.source
          Text("Parent \(source.parent) · Sheets \(source.world?.rawValue ?? "unresolved") · Revision \(source.revision.prefix(12))")
          terrain(source,state)
          if source.target.kind == .playable { entities(state) }
          ideas(state)
          connections(source,state)
          Section("Playable maps") {
            Picker("Map",selection:$destination) {
              ForEach(0..<192,id:\.self) { id in
                Text(String(format:"%@ $%02X",id < 64 ? "Light" : id < 128 ? "Dark" :
                  id < 160 ? "Special" : "Expanded",id)).tag(id)
              }
            }
            Button("Go to map") { route(.map(destination)) }.disabled(destination == sources[0].target.page)
          }
        }
      }
      .navigationTitle("World tools")
      .toolbar {
        ToolbarItem(placement:.cancellationAction) { Button("Done") { dismiss() } }
        ToolbarItemGroup(placement:.primaryAction) {
          Button("Undo",systemImage:"arrow.uturn.backward") { change { $0.undo() } }
            .disabled(draft?.past.isEmpty != false)
          Button("Redo",systemImage:"arrow.uturn.forward") { change { $0.redo() } }
            .disabled(draft?.future.isEmpty != false)
        }
      }
      .onAppear { if draft == nil { index = initialIndex; load() } }
    }
  }
}
#endif
