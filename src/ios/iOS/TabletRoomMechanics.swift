import Foundation

struct TabletMechanicsSource: Codable, Equatable {
  struct Flags: Codable, Equatable {
    var subtype, layer: Int
    var drop: Int
  }
  struct Expanded: Codable, Equatable {
    let index, type: Int
    let slug: String
    let base: Int?
    let compiled, portal: Bool?
  }
  struct Stair: Codable, Equatable {
    let x, y: Int
    let status: String
    let slot, plane, target: Int?
    let source: String?
  }
  struct Route: Codable, Equatable {
    let from, target, door, slot: Int
    let kind: String
    let source: String?
  }
  let room: Int
  let flags: [Flags]?
  let settings: [String:Int]
  let expanded: [Expanded]
  let stairs: [Stair]
  let routes: [Route]?
  // High bits are the tile8 offset, low byte is the explicit override.
  let overrides: [Int]?

  var collision: [Int:Int]? {
    guard let overrides else { return nil }
    var cells = [Int:Int]()
    for entry in overrides {
      guard (0..<(4096*256)).contains(entry), cells[entry >> 8] == nil else { return nil }
      cells[entry >> 8] = entry & 255
    }
    return cells
  }

  private func targetIsNeighbor(_ id: Int) -> Bool {
    room >> 8 == id >> 8 && abs(room % 16 - id % 16) + abs(room / 16 - id / 16) == 1
  }

  func permits(_ route: Route) -> Bool {
    guard route.from == room, (0..<336).contains(route.target),
          ["door","teleport_door","stair","holewarp","warp_tag"].contains(route.kind),
          !expanded.contains(where:{ $0.index == route.door }) else { return false }
    if route.kind == "door" {
      return route.door >= 0 && targetIsNeighbor(route.target)
    }
    if route.kind == "warp_tag" { return false } // Tags identify script inputs, not verified exits.
    guard let source = route.source,
          ["vanilla_header","ooss_override","ooss_fallback","ooss_unstaged_fallback"].contains(source)
    else { return false }
    if route.kind == "stair" {
      return stairs.contains { $0.status == "resolved" && $0.slot == route.slot &&
        $0.target == route.target && $0.source == source }
    }
    return true
  }

  func editable(_ stair: Stair) -> Int? {
    guard stair.status == "resolved", stair.source == "vanilla_header", let slot = stair.slot,
          (0..<4).contains(slot), let target = stair.target, (0..<336).contains(target),
          stairs.filter({ $0.slot == slot }).count == 1,
          target >> 8 == room >> 8,
          routes?.contains(where:{ $0.kind == "stair" && $0.slot == slot && $0.target == target && permits($0) }) == true,
          routes?.contains(where:{ $0.slot == slot && $0.kind != "stair" }) == false
    else { return nil }
    return slot
  }
}

struct TabletMechanicsDraft: Codable, Equatable {
  typealias Packet = TabletLibraryData
  struct Reward: Codable, Equatable, Identifiable {
    let index: Int
    var item: Int
    var id: Int { index }
  }
  struct Placement: Codable, Equatable {
    let sprite: Int
    var x, y: Int
    var origin: Int?
    var flags: TabletMechanicsSource.Flags?
    var encodable: Bool {
      guard valid, (0...255).contains(sprite) else { return false }
      guard let flags else { return true }
      guard (0...2).contains(flags.drop), (0...31).contains(flags.subtype), (0...1).contains(flags.layer) else { return false }
      let first = y | ((flags.subtype & 24) << 2) | (flags.layer << 7)
      return first != 255 && !(sprite == 0xE4 && x == 0 && flags.subtype & 7 == 0 && first >= 253)
    }
    var valid: Bool { (0..<32).contains(x) && (0..<32).contains(y) }
  }
  enum Failure: Error { case source, conflict, unsupported }
  let version, dialogueRevision: String
  let room: Int
  let original: [Reward]
  let actors: [Placement]?
  private(set) var edited: [Reward]
  private(set) var positions: [Placement]?

  var systems: TabletSystemPlan?
  private(set) var native: TabletMechanicsSource?
  private(set) var cells: [Int:Int]?
  private(set) var settings: [String:Int]?
  private(set) var destinations: [Int:Int]?
  static let bounds = ["is_dark":1,"floor1":15,"floor2":15,"layout":7,
                       "palette":0x47,"spriteset":0x4F,"tag1":255,"tag2":255,
                       "effect":255,"collision_mode":7,"bg2_mode":7,"blockset":255]

  mutating func paint(_ offset: Int, value: Int?) throws {
    guard cells != nil, (0..<4096).contains(offset),
          (0...255).contains(value ?? 0) else { throw Failure.unsupported }
    cells?[offset] = value
  }

  mutating func set(_ key: String, _ value: Int) throws {
    guard let original = native?.settings[key], let max = Self.bounds[key],
          (0...max).contains(value) || value == original else { throw Failure.unsupported }
    settings?[key] = value
  }

  mutating func redirect(_ slot: Int, to target: Int) throws {
    guard let native, let stair = native.stairs.first(where:{ native.editable($0) == slot }),
          (0..<336).contains(target), target >> 8 == room >> 8 else { throw Failure.unsupported }
    destinations?[slot] = target == stair.target ? nil : target
  }

  mutating func add(_ sprite: Int, x: Int, y: Int) throws {
    guard let rows = positions, native?.flags != nil, rows.count < 64,
          (0...255).contains(sprite) else { throw Failure.unsupported }
    let row = Placement(sprite:sprite,x:x,y:y,flags:.init(subtype:0,layer:0,drop:0))
    guard row.encodable else { throw Failure.unsupported }
    positions?.append(row)
  }

  mutating func copyActor(_ index: Int, x: Int, y: Int) throws {
    guard let rows = positions, rows.indices.contains(index), let flags = rows[index].flags
    else { throw Failure.unsupported }
    var next = self
    try next.add(rows[index].sprite,x:x,y:y)
    try next.configure(rows.count,subtype:flags.subtype,layer:flags.layer)
    self = next  // Never duplicate a progression key with a copy.
  }

  mutating func setDrop(_ index: Int, expected: Placement, value: Int) throws {
    guard let rows = positions, rows.indices.contains(index), rows[index] == expected,
          let current = expected.flags, (0...2).contains(current.drop), (0...2).contains(value),
          expected.encodable else { throw Failure.unsupported }
    positions?[index].flags?.drop = value
  }

  mutating func remove(_ index: Int) throws {
    guard let rows = positions, rows.indices.contains(index), rows[index].flags?.drop == 0,
          rows[index].origin.map({ actors?[$0].flags?.drop == 0 }) ?? true
    else { throw Failure.unsupported }
    positions?.remove(at:index)
  }

  mutating func configure(_ index: Int, subtype: Int? = nil, layer: Int? = nil) throws {
    guard let rows = positions, rows.indices.contains(index), var flags = rows[index].flags
    else { throw Failure.unsupported }
    var next = rows[index]
    flags.subtype = subtype ?? flags.subtype
    flags.layer = layer ?? flags.layer
    next.flags = flags
    guard next.encodable else { throw Failure.unsupported }
    positions?[index] = next
  }

  private mutating func replayRows(_ rows: [Placement]?) throws {
    guard let rows, let actors else {
      guard rows == actors else { throw Failure.conflict }
      return
    }
    guard rows.count <= max(actors.count,64) else { throw Failure.conflict }
    var last = -1
    var appended = false
    for p in rows {
      guard p.encodable, let flags = p.flags else { throw Failure.conflict }
      if let i = p.origin {
        guard !appended, i > last, actors.indices.contains(i), actors[i].sprite == p.sprite,
              actors[i].flags != nil, (0...2).contains(flags.drop) else { throw Failure.conflict }
        last = i
      } else {
        guard (0...2).contains(flags.drop) else { throw Failure.conflict }
        appended = true
      }
    }
    for i in actors.indices where actors[i].flags?.drop != 0 {
      guard rows.contains(where:{ $0.origin == i }) else { throw Failure.conflict }
    }
    positions = rows
  }

  init(room source: Packet, dialogue: Packet) throws {
    guard source.matches(.init(kind:"room",id:source.id,variant:source.variant,version:source.version)),
          (0..<336).contains(source.id),
          dialogue.matches(.init(kind:"dialogue",id:0,variant:0,version:source.version)),
          let revision = dialogue.dialogueRevision else { throw Failure.source }
    version = source.version
    room = source.id
    dialogueRevision = revision
    let rows = (dialogue.chestLinks ?? []).filter { $0.room == source.id }
      .sorted { $0.index < $1.index }
    guard Set(rows.map(\.index)).count == rows.count,
          rows.allSatisfy({ $0.index >= 0 && (0...255).contains($0.item) }) else { throw Failure.source }
    original = rows.map { Reward(index:$0.index,item:$0.item) }
    edited = original
    let details = source.mechanics
    guard details == nil || details?.room == source.id,
          details?.flags == nil || details?.flags?.count == source.actors?.count,
          details?.flags?.allSatisfy({ (0...2).contains($0.drop) }) != false,
          details?.overrides == nil || details?.collision != nil else { throw Failure.source }
    native = details
    cells = details?.collision
    settings = details?.settings
    destinations = details == nil ? nil : [:]
    actors = source.actors?.enumerated().map { i, actor in
      Placement(sprite:actor.sprite,x:actor.x,y:actor.y,
                origin:details?.flags == nil ? nil : i,flags:details?.flags?[i])
    }
    positions = actors
  }

  // Only offer item IDs actually indexed by this project. Never reinterpret
  // an authored byte as a picker offset, or guess a script's receipt.
  static func choices(_ dialogue: Packet) -> [Packet.Chest] {
    Dictionary(grouping:dialogue.chestLinks ?? [],by:\.item).values.compactMap { rows in
      guard let first = rows.first, (0...255).contains(first.item),
            rows.allSatisfy({ $0.message == first.message && $0.name == first.name })
      else { return nil }
      return first
    }.sorted { $0.item < $1.item }
  }

  mutating func assign(_ item: Int, chest: Int, dialogue: Packet) throws {
    guard dialogue.version == version, dialogue.dialogueRevision == dialogueRevision,
          let i = edited.firstIndex(where:{ $0.index == chest }),
          item == original[i].item || Self.choices(dialogue).contains(where:{ $0.item == item })
    else { throw Failure.unsupported }
    edited[i].item = item
  }

  mutating func move(_ index: Int, x: Int? = nil, y: Int? = nil) throws {
    guard positions?.indices.contains(index) == true,
          var next = positions?[index] else { throw Failure.unsupported }
    next.x = x ?? next.x
    next.y = y ?? next.y
    guard next.encodable else { throw Failure.unsupported }
    positions?[index] = next
  }

  // Replay only permitted changes against the current snapshot.
  func reopen(_ bytes: Data?, dialogue: Packet, packet: Packet? = nil) throws -> Self {
    guard let bytes else { return self }
    let saved = try JSONDecoder().decode(Self.self,from:bytes)
    var replay = self
    if let plan = saved.systems {
      guard let packet, packet.id == room, packet.version == version, saved.native != nil
      else { throw Failure.conflict }
      try plan.validate(room:packet)
      replay.systems = plan
    }
    for reward in saved.edited {
      try replay.assign(reward.item,chest:reward.index,dialogue:dialogue)
    }
    if saved.native == nil && native != nil {
      // A first-wave proposal had only stable row order and XY.
      guard saved.version == version, saved.room == room, saved.dialogueRevision == dialogueRevision,
            saved.original == original, saved.edited == replay.edited,
            saved.actors == actors?.map({ Placement(sprite:$0.sprite,x:$0.x,y:$0.y) }),
            saved.positions?.count == actors?.count, saved.cells == nil,
            saved.settings == nil, saved.destinations == nil else { throw Failure.conflict }
      for (i,p) in (saved.positions ?? []).enumerated() {
        guard p.sprite == actors?[i].sprite, p.flags == nil, p.origin == nil else { throw Failure.conflict }
        try replay.move(i,x:p.x,y:p.y)
      }
      return replay
    }
    if native?.flags != nil {
      try replay.replayRows(saved.positions)
    } else {
      for (i,p) in (saved.positions ?? []).enumerated() where actors?.indices.contains(i) == true {
        if actors?[i] != p { try replay.move(i,x:p.x,y:p.y) }
      }
    }
    for key in Set((cells ?? [:]).keys).union((saved.cells ?? [:]).keys) where cells?[key] != saved.cells?[key] {
      try replay.paint(key,value:saved.cells?[key])
    }
    for (key,value) in saved.settings ?? [:] where settings?[key] != value { try replay.set(key,value) }
    for (slot,target) in saved.destinations ?? [:] { try replay.redirect(slot,to:target) }
    guard replay == saved else { throw Failure.conflict }
    return replay
  }

  static func read(_ url: URL) throws -> Data? {
    do { return try Data(contentsOf:url) }
    catch let error as NSError where error.domain == NSCocoaErrorDomain &&
      error.code == NSFileReadNoSuchFileError { return nil }
  }

  func save(_ url: URL, baseline: Data?) throws -> Data {
    guard try Self.read(url) == baseline else { throw Failure.conflict }
    try FileManager.default.createDirectory(at:url.deletingLastPathComponent(),withIntermediateDirectories:true)
    let bytes = try JSONEncoder().encode(self)
    try bytes.write(to:url,options:.atomic)
    return bytes
  }
}

// Geometric candidates only. The room packet carries neither warp scripts
// nor a transition graph. The two wall sections are six slots apart.
struct TabletDoorReturn {
  typealias Door = TabletLibraryData.Door
  let target: Int
  let direction: String
  let position: Int

  init?(_ door: Door, room: Int) {
    guard (0..<336).contains(room), (0..<12).contains(door.position), door.type == 0 else { return nil }
    let first = door.position < 6
    let offset: Int
    switch door.direction {
    case "North": direction = "South"; offset = first ? -16 : 0
    case "South": direction = "North"; offset = first ? 0 : 16
    case "West": direction = "East"; offset = first ? -1 : 0
    case "East": direction = "West"; offset = first ? 0 : 1
    default: return nil
    }
    target = room + offset
    guard (0..<336).contains(target), target >> 8 == room >> 8, abs(target % 16 - room % 16) <= 1 else { return nil }
    position = first ? door.position + 6 : door.position - 6
  }

  func status(_ packet: TabletLibraryData, version: String) -> String {
    guard packet.matches(.init(kind:"room",id:target,variant:packet.variant,version:version)),
          packet.mechanics == nil || packet.mechanics?.room == target,
          let rows = packet.doorRows else { return "Return data unavailable" }
    let matches = rows.filter { $0.direction == direction && $0.position == position }
    if matches.isEmpty { return "No matching return" }
    return matches.count == 1 && matches[0].type == 0 ? "Matching normal return" : "Special or ambiguous return"
  }
}

extension TabletLibraryData.Object {
  // Same family as DungeonObjectEditor's Stairs category.
  var isRoomStair: Bool {
    switch id {
    case 0x21, 0x12D...0x133, 0x135...0x136, 0x138...0x13B,
         0xF9B...0xFA1, 0xFA6...0xFA9, 0xFB3: return true
    default: return false
    }
  }
}

#if canImport(SwiftUI)
import SwiftUI

struct TabletRoomMechanics: View {
  typealias Draft = TabletMechanicsDraft
  typealias Packet = TabletLibraryData
  let client: YazePencilClient
  let page: Int
  let enabled: Bool
  let room: Packet
  @State private var dialogue: Packet?
  @State private var draft: Draft?
  @State private var baseline: Data?
  @State private var notice = "Opening local proposal…"
  @State private var returns: [Int:String] = [:]

  @State private var history = [Draft]()
  @State private var future = [Draft]()
  @State private var cell = 0
  @State private var brush = 0
  @State private var spriteID = 0
  @State private var showTiles = true

  private var file: URL {
    URL.applicationSupportDirectory.appendingPathComponent("Yaze/Mechanics/\(page)/\(room.version)-\(room.id).json")
  }

  private func load() async {
    let key = TabletLibraryKey(kind:"dialogue",id:0,variant:0,version:room.version)
    var data = try? client.cachedLibrary(key,page:page)
    if data == nil && enabled { data = try? await client.fetchLibrary(key,page:page) }
    guard !Task.isCancelled else { return }
    guard let data else { notice = "Download dialogue for this revision to edit rewards and placements."; return }
    do {
      let source = try Draft(room:room,dialogue:data)
      baseline = try Draft.read(file)
      draft = try source.reopen(baseline,dialogue:data,packet:room)
      dialogue = data
      notice = baseline == nil ? "Changes save locally on this iPad." : "Reopened local proposal."
    } catch { notice = "Could not verify this revision. Existing proposal preserved." }
  }

  private func edit(step: Int = 0, _ change: (inout Draft) throws -> Void) {
    guard var next = draft else { return }
    do {
      try change(&next)
      guard let previous = draft, next != previous else { return }
      baseline = try next.save(file,baseline:baseline)
      if step < 0 {
        history.removeLast()
        future.append(previous)
      } else {
        history = Array(history.suffix(31)) + [previous]
        if step > 0 { future.removeLast() } else { future.removeAll() }
      }
      draft = next
      notice = "Saved on this iPad."
    } catch Draft.Failure.unsupported {
      notice = "Unsupported value or reserved sprite encoding. Draft unchanged."
    } catch { notice = "Could not save. Reopen to check the source and local proposal." }
  }

  private var links: TabletDialogue {
    TabletDialogue(client:client,page:page,enabled:enabled,version:room.version,room:room)
  }

  @ViewBuilder private func rewards(_ draft: Draft, _ data: Packet) -> some View {
    let items = Draft.choices(data)
    Section("Chest rewards") {
      if draft.edited.isEmpty { Text("No indexed chests") }
      ForEach(draft.edited) { reward in
        let current = items.first { $0.item == reward.item }
        let old = draft.original.first { $0.id == reward.id }
        VStack(alignment:.leading) {
          Menu {
            ForEach(items,id:\.item) { item in
              Button(String(format:"$%02X · %@",item.item,item.name)) {
                edit { try $0.assign(item.item,chest:reward.index,dialogue:data) }
              }
            }
          } label: {
            Text(String(format:"Chest %d · $%02X · %@ ▾",reward.index+1,reward.item,current?.name ?? "Unknown"))
              .frame(minHeight:44)
          }
          if let old, old != reward {
            Button(String(format:"Restore $%02X",old.item)) {
              edit { try $0.assign(old.item,chest:reward.index,dialogue:data) }
            }.buttonStyle(.borderless)
          }
        }
        links.link(data,current?.message,"Receipt for chest \(reward.index+1)")
      }
      Text("Only indexed item IDs are available. Scripts can override native receipts.").font(.caption)
    }
  }

  @ViewBuilder private func sprites(_ draft: Draft, _ data: Packet) -> some View {
    Section("Sprite placement · 16 px grid") {
      if let actors = room.actors, let positions = draft.positions {
        if draft.native?.flags != nil {
          Stepper(String(format:"New sprite $%02X",spriteID),value:$spriteID,in:0...255)
          Menu("Choose by name") {
            ForEach(data.spriteLinks ?? []) { ref in
              Button(String(format:"$%02X · %@",ref.sprite,ref.name)) { spriteID = ref.sprite }
            }
          }
          Button("Add at (\(cell % 64 / 2), \(cell / 128))") {
            edit { try $0.add(spriteID,x:cell % 64 / 2,y:cell / 128) }
          }.disabled(positions.count >= 64)
          if positions.count > 16 { Text("Check active sprite limits on Mac.").foregroundStyle(.orange) }
        } else { Text("Download updated room data to add or remove sprites.") }
        let selected = positions.indices.filter { positions[$0].x == cell % 64 / 2 && positions[$0].y == cell / 128 }
        if !selected.isEmpty {
          Text("At selection · " + selected.map { "#\($0+1)" }.joined(separator:", ")).font(.caption)
        }
        ForEach(selected + positions.indices.filter { !selected.contains($0) },id:\.self) { i in
          let p = positions[i]
          let actor = p.origin.map { actors[$0] } ?? (p.flags == nil ? actors[i] : nil)
          DisclosureGroup(String(format:"#%d %@ · $%02X (%d, %d)",i+1,actor?.name ?? "New",p.sprite,p.x,p.y)) {
            Stepper("X \(p.x)",value:Binding(get:{ p.x },set:{ x in edit { try $0.move(i,x:x) } }),in:0...31)
            Stepper("Y \(p.y)",value:Binding(get:{ p.y },set:{ y in edit { try $0.move(i,y:y) } }),in:0...31)
            Button("Move to selection") { edit { try $0.move(i,x:cell % 64 / 2,y:cell / 128) } }
            if let actor {
              Button("Restore placement") { edit { try $0.move(i,x:actor.x,y:actor.y) } }
            }
            if let flags = p.flags {
              Stepper("Subtype \(flags.subtype)",value:Binding(get:{ flags.subtype },set:{ n in
                edit { try $0.configure(i,subtype:n) }
              }),in:0...31)
              Picker("Layer",selection:Binding(get:{ flags.layer },set:{ n in
                edit { try $0.configure(i,layer:n) }
              })) { Text("0").tag(0); Text("1").tag(1) }.pickerStyle(.segmented)
              Button("Copy to selection without key") {
                edit { try $0.copyActor(i,x:cell % 64 / 2,y:cell / 128) }
              }
              Picker("Key drop",selection:Binding(get:{ flags.drop },set:{ value in
                edit { try $0.setDrop(i,expected:p,value:value) }
              })) {
                Text("None").tag(0)
                Text("Small key").tag(1)
                Text("Big key").tag(2)
              }
              if let origin = p.origin {
                if let original = draft.actors?[origin].flags, original.drop != flags.drop {
                  let labels = ["None","Small key","Big key"]
                  Text("Local key change · " + labels[original.drop] + " → " + labels[flags.drop])
                    .font(.caption).foregroundStyle(.orange)
                }
                NavigationLink {
                  TabletActorActions(data:data,sprite:p.sprite,subtype:flags.subtype,
                    room:room,origin:origin,layer:flags.layer)
                } label: {
                  Label("Item drop, dialogue & behavior",systemImage:"arrow.triangle.branch").frame(minHeight:44)
                }
              } else {
                Text("Custom scripts require a saved actor identity. Use the sprite catalog for general proposals.").font(.caption)
              }
              if flags.drop == 0 && (p.origin.map { draft.actors?[$0].flags?.drop == 0 } ?? true) {
                Button("Remove sprite",role:.destructive) { edit { try $0.remove(i) } }
              } else { Text("Key drop protected") }
            }
            if p.flags == nil { Text("Download native placement flags to inspect key drops.") }
            ForEach((data.spriteLinks ?? []).filter { $0.sprite == p.sprite }) { ref in
              links.link(data,ref.message,ref.name)
            }
          }.buttonStyle(.borderless)
        }
      } else { Text("Sprite rows unavailable in this snapshot") }
    }
  }

  @ViewBuilder private func overlay(_ draft: Draft) -> some View {
    Section("Placement and custom collision") {
      if let image = room.image.flatMap({ UIImage(data:$0) }) {
        ZStack {
          Image(uiImage:image).resizable().interpolation(.none)
          Canvas { context, size in
            let unit = size.width / 64
            func box(_ x: Int, _ y: Int, _ n: CGFloat) -> Path {
              Path(CGRect(x:CGFloat(x)*unit,y:CGFloat(y)*unit,width:n*unit,height:n*unit))
            }
            if showTiles {
              for (offset,value) in draft.cells ?? [:] {
                context.fill(box(offset % 64,offset / 64,1),with:.color(value == 0 ? .cyan.opacity(0.55) : .orange.opacity(0.6)))
              }
            }
            for p in draft.positions ?? [] {
              context.stroke(box(p.x*2,p.y*2,2),with:.color(.mint),lineWidth:2)
            }
            context.stroke(box(cell % 64,cell / 64,1),with:.color(.white),lineWidth:2)
          }
        }.aspectRatio(1,contentMode:.fit).overlay {
          GeometryReader { proxy in
            Color.clear.contentShape(Rectangle()).onTapGesture { point in
              let unit = proxy.size.width / 64
              guard unit > 0 else { return }
              cell = min(63,max(0,Int(point.x/unit))) + 64*min(63,max(0,Int(point.y/unit)))
            }
          }
        }
        Text("Tap to select an 8 px cell. Mint outlines show draft sprites over the saved image.").font(.caption)
      }
      if let cells = draft.cells {
        Toggle("Overrides · cyan floor, orange other",isOn:$showTiles)
        Text("Cell (\(cell % 64), \(cell / 64)) · " + (cells[cell].map { String(format:"$%02X",$0) } ?? "Inherit"))
        Stepper(String(format:"Override $%02X",brush),value:$brush,in:0...255)
        HStack {
          Button("Apply") { edit { try $0.paint(cell,value:brush) } }
          Button("Inherit") { edit { try $0.paint(cell,value:nil) } }
          Button("Sample") { brush = cells[cell] ?? brush }.disabled(cells[cell] == nil)
        }.buttonStyle(.bordered)
        Text("Overrides only. Verify resulting behavior on Mac.").font(.caption)
      } else { Text("Custom collision unavailable") }
    }
  }

  @ViewBuilder private func settings(_ draft: Draft) -> some View {
    Section("Room settings") {
      ForEach((draft.settings ?? [:]).keys.sorted(),id:\.self) { key in
        if let value = draft.settings?[key], let limit = Draft.bounds[key] {
          Stepper(String(format:"%@ · $%02X",key.replacingOccurrences(of:"_",with:" ").capitalized,value),
                  value:Binding(get:{ value },set:{ n in edit { try $0.set(key,n) } }),in:0...max(limit,value))
        }
      }
      if draft.settings == nil { Text("Download updated room data for property edits.") }
      Text("Entrances " + (room.entrances ?? []).map { String(format:"$%02X",$0) }.joined(separator:", "))
    }
  }

  private func supportsDoor(_ route: TabletMechanicsSource.Route) -> Bool {
    guard route.kind == "door" || route.kind == "teleport_door" else { return true }
    guard let door = room.doorRows?.first(where:{ $0.index == route.door }),
          door.type < 0x80, !door.name.localizedCaseInsensitiveContains("minish") else { return false }
    if route.kind == "teleport_door" { return door.type == 0x46 }
    return door.type != 0x46
  }

  @ViewBuilder private func transitions(_ native: TabletMechanicsSource) -> some View {
    Section("Stairs and warps · Mac snapshot") {
      ForEach(native.stairs.indices,id:\.self) { i in
        let stair = native.stairs[i]
        Text("(\(stair.x), \(stair.y)) · \(stair.status) · \(stair.source ?? "No dispatch")")
        if let slot = native.editable(stair), let target = stair.target, let draft {
          let value = draft.destinations?[slot] ?? target
          let start = room.id & ~255
          Stepper(String(format:"Slot %d → $%03X · plane %d",slot+1,value,stair.plane ?? -1),
                  value:Binding(get:{ value },set:{ n in edit { try $0.redirect(slot,to:n) } }),
                  in:start...min(start+255,335))
        } else if let target = stair.target {
          Text(String(format:"Saved destination $%03X · read only",target))
        }
      }
      ForEach(Array((native.routes ?? []).enumerated()),id:\.offset) { _, route in
        let label = String(format:"%@ → $%03X",route.kind,route.target)
        if native.permits(route) && supportsDoor(route) {
          NavigationLink {
            TabletLibraryPreview(client:client,page:page,enabled:enabled,
              key:.init(kind:"room",id:route.target,variant:-1,version:room.version))
          } label: {
            VStack(alignment:.leading) {
              Text(label)
              if route.door >= 0 { Text("Door #\(route.door)").font(.caption) }
              Text(route.source ?? "Mutual wall geometry").font(.caption)
            }
          }
        } else if route.kind == "warp_tag", route.from == room.id, (0..<4).contains(route.slot) {
          Text(String(format:"Warp tag · quadrant %d · header $%03X · scripted",route.slot+1,route.target))
            .foregroundStyle(.orange)
        } else { Text("\(route.kind) · unsupported or scripted").foregroundStyle(.orange) }
      }
      if native.routes == nil { Text("Native relationships unavailable") }
      Text("Links open saved rooms. Draft settings, collision and destinations have not been replayed.").font(.caption)
    }
  }

  private var doors: some View {
    Section("Doors and returns · Mac snapshot") {
      NavigationLink("Edit door proposal") { TabletDoors(room:room) }.disabled(room.doorRows == nil)
      ForEach(room.doorRows ?? []) { door in
        VStack(alignment:.leading) {
          Text("\(door.direction) \(door.position) · \(door.name)")
          if let expanded = room.mechanics?.expanded.first(where:{ $0.index == door.index && $0.type == door.type }) {
            Text(expanded.slug + (expanded.portal == true ? " · Minecart portal" : ""))
            Text(expanded.compiled == true ? "Compiled · read only" : "Compilation unverified")
            if let base = expanded.base { Text(String(format:"Base behavior $%02X",base)) }
          } else if let route = TabletDoorReturn(door,room:room.id) {
            Text(String(format:"→ $%03X · %@ %d",route.target,route.direction,route.position))
            Text(returns[door.index] ?? "Return unchecked").font(.caption)
            Button("Check return") {
              Task {
                let key = TabletLibraryKey(kind:"room",id:route.target,variant:-1,version:room.version)
                var other = route.target == room.id ? room : try? client.cachedLibrary(key,page:page)
                if other == nil && enabled { other = try? await client.fetchLibrary(key,page:page) }
                returns[door.index] = other.map { route.status($0,version:room.version) } ?? "Room unavailable"
              }
            }.buttonStyle(.borderless)
          } else { Text("Special door or unsupported target").foregroundStyle(.orange) }
        }
      }
      ForEach((room.objects ?? []).filter { $0.name.localizedCaseInsensitiveContains("minish") },id:\.index) { object in
        NavigationLink {
          TabletLibraryPreview(client:client,page:page,enabled:enabled,
            key:.init(kind:"room",id:room.id,variant:room.variant,version:room.version),focus:object.index)
        } label: {
          Label("\(object.name) · (\(object.x), \(object.y))",systemImage:"scope")
        }
      }
      Text("Minish arches use scripted warps. No destination inferred from artwork or local door proposals.").font(.caption)
    }
  }

  var body: some View {
    Form {
      Section {
        Text(notice)
        HStack {
          Button("Undo",systemImage:"arrow.uturn.backward") {
            if let last = history.last { edit(step:-1) { $0 = last } }
          }.disabled(history.isEmpty)
          Button("Redo",systemImage:"arrow.uturn.forward") {
            if let last = future.last { edit(step:1) { $0 = last } }
          }.disabled(future.isEmpty)
        }.buttonStyle(.bordered)
        Text("The Mac room and its image remain unchanged.").font(.caption)
      }
      if let draft, let dialogue {
        NavigationLink {
          TabletRoomSystems(client:client,page:page,enabled:enabled,room:room,
            draft:Binding(get:{ self.draft },set:{ value in
              if let value { edit { $0 = value } }
            }), notice:$notice, history:$history, future:$future,
            undo:{ if let last = history.last { edit(step:-1) { $0 = last } } },
            redo:{ if let last = future.last { edit(step:1) { $0 = last } } })
        } label: { Label("Tags and water",systemImage:"water.waves") }
        .disabled(room.systems == nil || draft.settings == nil)
        if room.systems == nil { Text("Refresh the saved room for tags and water.").font(.caption) }
        rewards(draft,dialogue)
        overlay(draft)
        sprites(draft,dialogue)
        settings(draft)
      }
      doors
      if let native = room.mechanics { transitions(native) }
      else {
        Section("Stairs · destinations unavailable") {
          ForEach((room.objects ?? []).filter(\.isRoomStair),id:\.index) { stair in
            Text("#\(stair.index) \(stair.name) · (\(stair.x), \(stair.y))")
          }
        }
      }
    }.navigationTitle(String(format:"Room $%03X mechanics",room.id)).task { if draft == nil { await load() } }
  }
}
#endif
