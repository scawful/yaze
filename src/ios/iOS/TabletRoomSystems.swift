import Foundation

struct TabletRoomInputs: Codable, Equatable {
  struct Special: Codable, Equatable {
    let kind: String
    let x,y,layer: Int
    let lit: Bool?
    let reserved,behavior,order: Int?
  }
  struct Pot: Codable, Equatable {
    let x,y,item: Int
    let status: String
  }
  struct Fill: Codable, Equatable {
    let mask: Int
    let wide: Bool
    let offsets: [Int]
  }
  struct State: Codable, Equatable {
    let name: String
    let cells: Int
    let matches: Bool?
    let generated: Bool
  }
  let room: Int
  let oracle: Bool?
  let special: [Special]?
  let pots: [Pot]?
  let fill: Fill?
  let states: [State]?

  var jabu: Bool {
    oracle == true && ((0x130...0x134).contains(room) || (0x140...0x144).contains(room))
  }

  // D4Water_SelectObjects and D4LivingWater_Tick. These describe selectors,
  // not room tags. $25 bypasses even an existing legacy $02 fill row.
  var waterRole: String? {
    guard oracle == true else { return nil }
    if jabu { return "Inside Jabu-Jabu · independent three-level water. Valve pads in $131. No D4 fill." }
    switch room {
    case 0x25: return "Dam hub · paired pull sets latch $08. High $04 opens inlet $10 permanently. Keep both tags clear. Ignore legacy fill $02."
    case 0x26: return "Reservoir · follows hub High $04. Low uses alternate collision. High uses native collision."
    case 0x27: return "Gate · fill $01. Both collision planes change, then the two ladder mouths are stamped."
    case 0x36: return "Center pool · drain $20 and raft $40. The local plug sets both. Refilling clears both."
    case 0x37: return "Spillway · inlet $10 restores the flooded room. Lowering the dam never closes the inlet."
    case 0x38: return "Aqueduct · A on the southeast deck toggles current $80. It does not drain the canal."
    case 0x45: return "Dive gate · scripted by living water."
    case 0x12A: return "Rotunda · scripted dive chute to $12B."
    case 0x12B: return "Main drain · valve toggles $20 only. Door 0, shutter slot 7, follows the drain."
    default: return nil
    }
  }
}

struct TabletSystemPlan: Codable, Equatable {
  typealias Draft = TabletMechanicsDraft
  typealias Packet = TabletLibraryData
  enum Kind: String, Codable, CaseIterable {
    case torch = "Lightable torch", candle = "Lit decoration", block = "Push block"
    case pot = "Pot", star = "Enabled star", gate = "Floodgate", plate = "Pressure plate"
    var object: Int? {
      switch self {
      case .pot: return 0xFAF
      case .star: return 0x11F
      case .gate: return 0x137
      case .candle: return 0x120
      default: return nil
      }
    }
  }
  struct Addition: Codable, Equatable {
    let kind: Kind
    let cell, layer: Int
    var footprint: Set<Int> {
      let w = kind == .gate ? 20 : 2
      let h = kind == .gate ? 4 : 2
      guard (0..<4096).contains(cell), cell%64+w <= 64, cell/64+h <= 64 else { return [] }
      var result = Set<Int>()
      for y in 0..<h { for x in 0..<w { result.insert(cell+y*64+x) } }
      return result
    }
  }
  // In-progress pieces belong to the same revision and compare-before-save
  // transaction as the linked setup. Older proposals have no pending queue.
  struct Pending: Codable, Equatable {
    var slot, tag: Int
    var pieces = [Addition]()
    var fill = Set<Int>()
  }
  var pending: Pending?
  let source: TabletRoomInputs
  private(set) var additions = [Addition]()
  private(set) var litChanges = [Int:Bool]()
  private(set) var zone: [Int]?
  static let writers: Set<Int> = [4,8,0x16,0x17,0x33]
  static let shutters: Set<Int> = [0x18,0x34,0x36,0x38,0x40,0x42,0x44,0x48,0x4A,0x81]
  static let tags = [0:"Unused",0x0A:"Clear room → shutters",0x13:"Push block → shutters",
    0x14:"Pull lever → shutters",0x16:"Hold switch",0x17:"Toggle switch",
    0x18:"Water off",0x19:"Water on",0x1A:"Water gate",0x1B:"Twin water",
    0x21:"Star floor puzzle",0x23:"Unverified hook · unavailable",0x24:"Somaria socket",
    0x27:"Trigger → chest",0x33:"Four torches → shutters",0x34:"Crumble floor",
    0x35:"Song of Secrets",0x36:"Minish shutter",0x37:"Cart shutters · disabled",
    0x38:"Agahnim",0x39:"Intro house",0x3A:"Together warp",0x3C:"Push block → chest",
    0x3E:"Torches → chest"]

  init(_ source: TabletRoomInputs) {
    self.source = source
    if source.oracle == true, source.room == 0x27, let row = source.fill,
       !row.wide, row.mask == 1, (1...255).contains(row.offsets.count),
       Set(row.offsets).count == row.offsets.count,
       row.offsets.allSatisfy({ (0..<4096).contains($0) }) {
      zone = row.offsets.sorted()
    }
  }

  mutating func place(_ row: Addition, room: Packet) throws {
    guard room.id == source.room, room.systems == source, (0...1).contains(row.layer),
          let objects = room.objects, let special = source.special,
          !row.footprint.isEmpty,
          additions.allSatisfy({ $0.footprint.isDisjoint(with:row.footprint) }),
          !objects.contains(where:{ row.footprint.contains($0.y*64+$0.x) }),
          !special.contains(where:{ !row.footprint.isDisjoint(with:
            Addition(kind:.block,cell:$0.y*64+$0.x,layer:$0.layer).footprint) })
    else { throw Draft.Failure.unsupported }
    additions.append(row)
  }

  mutating func toggleTorch(_ i: Int) throws {
    guard let special = source.special, special.indices.contains(i),
          special[i].kind == "torch", let lit = special[i].lit,
          let bit = special[i].reserved, (0...1).contains(bit),
          (0...62).contains(special[i].x), (0...62).contains(special[i].y)
    else { throw Draft.Failure.unsupported }
    litChanges[i] = litChanges[i] == nil ? !lit : nil
  }

  mutating func toggleFill(_ cell: Int) throws {
    guard var next = zone, (0..<4096).contains(cell) else { throw Draft.Failure.unsupported }
    if let i = next.firstIndex(of:cell) { next.remove(at:i) } else { next.append(cell) }
    guard (1...255).contains(next.count) else { throw Draft.Failure.unsupported }
    zone = next.sorted()
  }

  func validate(room: Packet) throws {
    guard source == room.systems, source.room == room.id else { throw Draft.Failure.conflict }
    var replay = Self(source)
    for addition in additions { try replay.place(addition,room:room) }
    for i in litChanges.keys { try replay.toggleTorch(i) }
    if replay.zone != nil, let zone, (1...255).contains(zone.count),
       zone == Set(zone).sorted(), zone.allSatisfy({ (0..<4096).contains($0) }) {
      replay.zone = zone
    }
    if let pending {
      guard (1...2).contains(pending.slot), Self.tags[pending.tag] != nil,
            !pending.pieces.isEmpty || !pending.fill.isEmpty,
            pending.fill.isEmpty || (zone != nil && pending.tag == 0x1A),
            pending.fill.count <= 255, pending.fill.allSatisfy({ (0..<4096).contains($0) })
      else { throw Draft.Failure.conflict }
      var preview = replay
      for piece in pending.pieces { try preview.place(piece,room:room) }
      replay.pending = pending
    }
    guard replay == self else { throw Draft.Failure.conflict }
  }

  // Changed cells only. The saved overlay is not a full collision map.
  func wetStamp(plane: Int) -> [Int:Int]? {
    guard let zone, (0...1).contains(plane) else { return nil }
    var result = Dictionary(uniqueKeysWithValues:zone.map { ($0,8) })
    for start in [25,52] {
      for y in [27,28] {
        for x in 0..<4 {
          result[y*64+start+x] = (x == 0 || x == 3) ? 3 : (y == 28 ? 8 : (plane == 0 ? 0 : 10))
        }
      }
    }
    return result
  }

  enum Action { case raise, lower, localDrain, localRefill, mainValve, calm, fill }
  static func simulate(room: Int, bits: UInt8, action: Action) throws -> UInt8 {
    switch (room,action) {
    case (0x25,.raise): return bits | 0x1C
    case (0x25,.lower) where bits & 8 != 0: return bits & ~4
    case (0x36,.localDrain): return bits | 0x60
    case (0x36,.localRefill): return bits & ~0x60
    case (0x12B,.mainValve): return bits ^ 0x20
    case (0x38,.calm): return bits ^ 0x80
    case (0x27,.fill): return bits | 1
    default: throw Draft.Failure.unsupported
    }
  }
}

extension TabletSystemPlan {
  struct Need {
    let label: String
    let required: Int
    let present: Int?
    let proposed: Int
    init(_ label: String, _ required: Int, _ present: Int?, _ proposed: Int = 0) {
      self.label = label
      self.required = required
      self.present = present
      self.proposed = proposed
    }
    var summary: String {
      guard let present else { return "\(label) · need \(required) · unverified" }
      let missing = max(0,required-present)
      return "\(label) · need \(required) · present \(present) · missing \(missing)" +
        (proposed > 0 ? " · proposed \(proposed)" : "")
    }
  }

  func needs(_ tag: Int, room: Packet, draft: Draft) -> [Need] {
    let actors = draft.positions
    let shutter = Need("Shutter",1,room.doorRows?.filter { Self.shutters.contains($0.type) }.count)
    func proposals(_ kind: Kind) -> Int { additions.filter { $0.kind == kind }.count }
    func count(_ ids: Set<Int>) -> Int? { room.objects?.filter { ids.contains($0.id) }.count }
    let block = Need("Movable block",1,source.special.map { rows in
      rows.filter { $0.kind == "pushable_block" }.count + (actors?.filter { $0.sprite == 0xD5 }.count ?? 0)
    },proposals(.block))
    let plates = draft.cells.map { cells in
      cells.keys.filter { i in
        i%64 < 63 && i/64 < 63 && [0,1,64,65].allSatisfy { cells[i+$0] == 0x24 }
      }.count
    }
    let plate = Need("Pressure switch · 2×2 override candidates",1,plates)
    let torch = Need("Lightable torch table",4,source.special?.filter { $0.kind == "torch" }.count,proposals(.torch))
    let pull = Need("Pull switch $04",1,actors?.filter { $0.sprite == 4 }.count)
    let chest = Need("Chest reward",1,draft.edited.count)
    switch tag {
    case 0: return []
    case 1...10: return [Need("Enemy in trigger area",1,nil),shutter]
    case 11...19: return [block,shutter]
    case 0x14: return [pull,shutter]
    case 0x16,0x17: return [plate,shutter]
    case 0x18: return [Need("Water window $D8",1,count([0xD8]))]
    case 0x1A:
      return [Need("Gate target $124 / $137 / $135",1,count([0x124,0x137,0x135]),proposals(.gate)),
              Need("Water overlay $C9 / $D9",1,count([0xC9,0xD9])),
              Need("Compatible saved fill cells",1,zone == nil ? nil : source.fill?.offsets.count),
              Need("Activation mechanism",1,nil)]
    case 0x21: return [Need("Star object",1,count([0x11E,0x11F]),proposals(.star)),
                       Need("BG1 $0DED / $0DEE",1,nil)]
    case 0x24: return [plate,shutter,Need("Somaria · one plate, no transit lines",1,nil)]
    case 0x27: return [plate,chest]
    case 0x33: return [torch,shutter]
    case 0x34: return [Need("Crumble BG1 $0CCC / $0C62 / $0C63",1,nil)]
    case 0x36: return [shutter,Need("Minish form",1,nil)]
    case 0x3A: return [Need("Quadrant destinations",4,draft.native?.routes.map {
      Set($0.filter { $0.kind == "warp_tag" }.map(\.slot)).count
    }),Need("Hole or warp pad",1,nil)]
    case 0x3C: return [block,chest]
    case 0x3E: return [Need("Lightable torches · verify count",1,torch.present,torch.proposed),chest]
    default: return [Need("Script or trigger contract",1,nil)]
    }
  }

  func hub(_ draft: Draft, room: Packet) -> [Need] {
    guard source.oracle == true else { return [] }
    if room.id == 0x12B {
      return [Need("Drain shutter #0 · slot 7",1,room.doorRows?.filter {
        $0.index == 0 && $0.position == 7 && $0.type == 0x18
      }.count)]
    }
    if room.id == 0x27 {
      return [Need("West stair (25,27)",1,room.objects?.filter { $0.id == 0x133 && $0.x == 25 && $0.y == 27 }.count),
              Need("Pool ladder (52,27)",1,room.objects?.filter { $0.id == 0x135 && $0.x == 52 && $0.y == 27 }.count)]
    }
    guard room.id == 0x25 else { return [] }
    let legacy = draft.positions?.contains { $0.sprite == 0x21 } == true
    func station(_ id: Int, _ y: Int) -> Int? {
      guard source.room == room.id, draft.native?.flags != nil else { return nil }
      return draft.positions?.filter {
        $0.sprite == id && $0.x == 7 && $0.y == y && $0.flags?.layer == 0 && $0.flags?.subtype == 0
      }.count
    }
    var result = [Need("Remote \(legacy ? "$21" : "$04") (7,6)",1,station(legacy ? 0x21 : 4,6)),
                  Need("Manual $04 (7,15)",1,station(4,15)),
                  Need("Hatch $124 (13,9)",1,room.objects?.filter { $0.id == 0x124 && $0.x == 13 && $0.y == 9 }.count),
                  Need("Star $11F (24,8)",1,room.objects?.filter { $0.id == 0x11F && $0.x == 24 && $0.y == 8 }.count)]
    if !legacy {
      result.append(Need("Baby $39 · layer 0, subtype 0",1,draft.positions?.filter {
        $0.sprite == 0x39 && $0.flags?.layer == 0 && $0.flags?.subtype == 0
      }.count))
    }
    return result
  }

  // Only complete the qualified paired ABI when its fixed anchors and Baby
  // already exist. Never move an actor or reinterpret the legacy $21 role.
  static func pairedValves(_ current: Draft, room: Packet) throws -> Draft {
    guard let source = room.systems, source.oracle == true, source.room == 0x25,
          current.room == 0x25, room.id == current.room, current.version == room.version,
          current.settings?["tag1"] == 0, current.settings?["tag2"] == 0,
          let actors = current.positions, actors.filter({ $0.sprite == 0x39 }).count == 1,
          actors.contains(where:{ $0.sprite == 0x39 && $0.flags?.layer == 0 && $0.flags?.subtype == 0 }),
          !actors.contains(where:{ [0x04,0x21].contains($0.sprite) || ($0.x == 7 && [6,15].contains($0.y)) }),
          let objects = room.objects else { throw Draft.Failure.unsupported }
    for (id,x,y) in [(0x124,13,9),(0x11F,24,8)] {
      let found = objects.filter { $0.id == id }
      guard found.count == 1, found[0].x == x, found[0].y == y else { throw Draft.Failure.unsupported }
    }
    var next = current
    try next.add(4,x:7,y:6)
    try next.add(4,x:7,y:15)
    next.systems = current.systems ?? Self(source)
    return next
  }

  static func setup(_ current: Draft, room: Packet, slot: Int, tag: Int,
                    pieces: [Addition], switchCell: Int? = nil, fillCells: Set<Int> = []) throws -> Draft {
    guard let input = room.systems, input.oracle == true, input.room == room.id,
          current.version == room.version, current.room == room.id,
          slot == 1 || slot == 2, current.settings?["tag\(slot)"] == 0,
          let other = current.settings?["tag\(3-slot)"], other != tag,
          [0x0A,0x13,0x14,0x16,0x17,0x1A,0x21,0x27,0x33,0x36,0x3C].contains(tag),
          !(writers.contains(tag) && writers.contains(other)), room.id != 0x25,
          !input.jabu else { throw Draft.Failure.unsupported }
    var plan = current.systems ?? Self(input)
    if let pending = plan.pending {
      guard pending == Pending(slot:slot,tag:tag,pieces:pieces,fill:fillCells)
      else { throw Draft.Failure.conflict }
      plan.pending = nil
    }
    var next = current
    if tag == 0x1A {
      guard let zone = plan.zone, current.cells != nil, fillCells.count <= 255,
            fillCells.allSatisfy({ (0..<4096).contains($0) }) else { throw Draft.Failure.unsupported }
      plan.zone = Set(zone).symmetricDifference(fillCells).sorted()
    } else if !fillCells.isEmpty { throw Draft.Failure.unsupported }
    for piece in pieces {
      try plan.place(piece,room:room)
      if piece.kind == .plate {
        // The custom overlay is a single map. Never infer a second plane or
        // stomp an existing explicit floor, rail or other authored override.
        guard piece.layer == 0, let cells = next.cells,
              piece.footprint.allSatisfy({ cells[$0] == nil }) else { throw Draft.Failure.unsupported }
        for offset in piece.footprint { try next.paint(offset,value:0x24) }
      }
    }
    if let cell = switchCell {
      guard tag == 0x14, (0..<4096).contains(cell),
            next.positions?.contains(where:{ $0.x == cell%64/2 && $0.y == cell/128 }) == false
      else { throw Draft.Failure.unsupported }
      try next.add(4,x:cell%64/2,y:cell/128)
    }
    try plan.validate(room:room)
    try next.set("tag\(slot)",tag)
    next.systems = plan
    return next
  }
}

#if canImport(SwiftUI)
import SwiftUI

struct TabletRoomSystems: View {
  typealias Plan = TabletSystemPlan
  typealias Draft = TabletMechanicsDraft
  let client: YazePencilClient
  let page: Int
  let enabled: Bool
  let room: TabletLibraryData
  @Binding var draft: Draft?
  @Binding var notice: String
  @Binding var history: [Draft]
  @Binding var future: [Draft]
  let undo,redo: () -> Void
  @State private var selectedSlot = 1
  @State private var selectedTag = 0x16
  @State private var cell = 0
  @State private var plane = 0
  @State private var wet = false
  @State private var bits: UInt8 = 0
  @State private var kind = Plan.Kind.block
  private var pending: Plan.Pending? { draft?.systems?.pending }
  private var queue: [Plan.Addition] { pending?.pieces ?? [] }
  private var pendingFill: Set<Int> { pending?.fill ?? [] }
  private var slot: Int { pending?.slot ?? selectedSlot }
  private var tag: Int { pending?.tag ?? selectedTag }
  @State private var pull = false

  private func updateQueue(_ update: (inout Plan.Pending) -> Void) {
    change { plan in
      var work = plan.pending ?? Plan.Pending(slot:slot,tag:tag)
      update(&work)
      plan.pending = work.pieces.isEmpty && work.fill.isEmpty ? nil : work
    }
  }

  private func change(_ operation: (inout Plan) throws -> Void) {
    guard var next = draft, let source = room.systems else { return }
    do {
      var plan = next.systems ?? Plan(source)
      try operation(&plan)
      try plan.validate(room:room)
      next.systems = plan
      draft = next
    } catch { notice = "Cannot edit that anchor or fill zone. Draft unchanged." }
  }

  private func apply(_ linked: Bool) {
    guard let current = draft else { return }
    do {
      if linked {
        draft = try Plan.setup(current,room:room,slot:slot,tag:tag,pieces:queue,
                               switchCell:tag == 0x14 && pull ? cell : nil,fillCells:pendingFill)
      } else {
        var next = current
        guard let source = room.systems else { return }
        var plan = current.systems ?? Plan(source)
        plan.pending = nil
        for piece in queue { try plan.place(piece,room:room) }
        try plan.validate(room:room)
        next.systems = plan
        draft = next
      }
      if draft != current { pull = false }
    } catch { notice = "Check the empty tag slot, shared trigger flags, anchors and available data. No changes saved." }
  }

  @ViewBuilder private func requirements(_ rows: [Plan.Need]) -> some View {
    ForEach(rows.indices,id:\.self) { i in
      Text(rows[i].summary).font(.caption)
        .foregroundStyle((rows[i].present ?? -1) < rows[i].required ? Color.orange : Color.secondary)
    }
  }

  @ViewBuilder private func tags(_ plan: Plan, _ current: Draft) -> some View {
    Section("Room tags") {
      ForEach([1,2],id:\.self) { index in
        if let code = current.settings?["tag\(index)"] {
          let title = plan.source.oracle == true ? Plan.tags[code] ?? "Unmapped" : "Raw tag"
          Text(String(format:"Slot %d · $%02X · %@",index,code,title))
          if plan.source.oracle == true { requirements(plan.needs(code,room:room,draft:current)) }
        }
      }
      if Plan.writers.contains(current.settings?["tag1"] ?? -1) && Plan.writers.contains(current.settings?["tag2"] ?? -1) {
        Text("Both slots write $0468. Resolve the conflict before review.").foregroundStyle(.orange)
      }
      Text("Counts show candidates. Verify the trigger, floor and shutter together on Mac.").font(.caption)
      if plan.source.oracle == nil { Text("Refresh native inspection for Oracle dependencies.").foregroundStyle(.orange) }
      if plan.source.oracle == true {
        Text("Oracle source profile · $23 unverified, $24 Somaria, $35 Song of Secrets, $37 disabled.").font(.caption)
      }
    }
  }

  private func simulate(_ action: Plan.Action) {
    if let value = try? Plan.simulate(room:room.id,bits:bits,action:action) { bits = value }
  }

  @ViewBuilder private func water(_ plan: Plan, _ current: Draft) -> some View {
    if let role = plan.source.waterRole {
      Section(plan.source.jabu ? "Jabu-Jabu" : "Zora Temple · source model") {
        Text(role)
        requirements(plan.hub(current,room:room))
        if room.id == 0x25 {
          Button("Propose paired $04 valves") {
            do { draft = try Plan.pairedValves(current,room:room) }
            catch { notice = "Requires clear tags, hatch, star, Baby and two empty stations. No changes saved." }
          }
          Text("Rebuild and verify generated contacts on Mac.").font(.caption)
        }
        if let fill = plan.source.fill {
          Text(String(format:"Saved zone · mask $%02X · %d cells",fill.mask,fill.offsets.count))
        }
        if !plan.source.jabu {
          Text(String(format:"Simulated $7EF411 · $%02X · starts at zero",bits)).font(.caption)
          HStack {
            switch room.id {
            case 0x25:
              Button("Paired release") { simulate(.raise) }
              Button("Lower") { simulate(.lower) }.disabled(bits & 8 == 0)
            case 0x36:
              Button("Drain") { simulate(.localDrain) }
              Button("Refill") { simulate(.localRefill) }
            case 0x38: Button(bits & 128 == 0 ? "Calm" : "Resume flow") { simulate(.calm) }
            case 0x12B: Button("Turn valve") { simulate(.mainValve) }
            case 0x27: Button("Flood") { simulate(.fill); wet = true }.disabled(plan.zone == nil)
            default: EmptyView()
            }
            Button("Reset preview") { bits = 0; wet = false }
          }.buttonStyle(.bordered)
        }
        if let states = plan.source.states, !states.isEmpty {
          ForEach(states.indices,id:\.self) { i in
            let state = states[i]
            Text("\(state.name) · \(state.cells) collision cells" +
                 (state.matches == true ? " · saved objects" : "") +
                 (state.generated ? " · generated" : ""))
          }
        } else if [0x25,0x26,0x36,0x37].contains(room.id) {
          Text("Alternate object streams unavailable. The image shows the saved room.").foregroundStyle(.orange)
        }
        if room.id == 0x27 && plan.zone == nil {
          Text("Missing or incompatible $01 fill row. Legacy fallback not previewed.").foregroundStyle(.orange)
        }
      }
    }
  }

  @ViewBuilder private func canvas(_ plan: Plan, _ current: Draft) -> some View {
    let stamp = wet ? plan.wetStamp(plane:plane) : nil
    let dryCells = current.cells ?? [:]
    let marks = plan.additions + queue
    Section("Tile selection · saved room") {
      if plan.zone != nil {
        Picker("Collision",selection:$wet) {
          Text("Dry").tag(false)
          Text("Flooded").tag(true)
        }.pickerStyle(.segmented)
      }
      Picker("Plane",selection:$plane) {
        Text("Upper A").tag(0)
        Text("Lower B").tag(1)
      }.pickerStyle(.segmented)
      if let image = room.image.flatMap({ UIImage(data:$0) }) {
        ZStack {
          Image(uiImage:image).resizable().interpolation(.none)
          Canvas { context,size in
            let u = size.width / 64
            func box(_ offset: Int, _ w: CGFloat = 1, _ h: CGFloat = 1) -> Path {
              Path(CGRect(x:CGFloat(offset%64)*u,y:CGFloat(offset/64)*u,width:u*w,height:u*h))
            }
            for (offset,value) in dryCells where stamp?[offset] == nil {
              context.fill(box(offset),with:.color(value == 0 ? .cyan.opacity(0.25) : .purple.opacity(0.45)))
            }
            for offset in plan.zone ?? [] {
              context.stroke(box(offset),with:.color(.cyan.opacity(0.55)),lineWidth:1)
            }
            for (offset,value) in stamp ?? [:] {
              context.fill(box(offset),with:.color(value == 8 ? .blue.opacity(0.65) : .orange.opacity(0.8)))
            }
            for offset in pendingFill {
              context.stroke(box(offset),with:.color(.yellow),lineWidth:2)
            }
            for mark in marks where mark.layer == plane {
              context.stroke(box(mark.cell,mark.kind == .gate ? 20 : 2,mark.kind == .gate ? 4 : 2),
                             with:.color(.mint),lineWidth:2)
            }
            context.stroke(box(cell),with:.color(.white),lineWidth:2)
          }
        }.aspectRatio(1,contentMode:.fit).overlay {
          GeometryReader { proxy in
            Color.clear.contentShape(Rectangle()).onTapGesture { p in
              let u = proxy.size.width / 64
              guard u > 0 else { return }
              cell = max(0,min(63,Int(p.x/u))) + 64*max(0,min(63,Int(p.y/u)))
            }
          }
        }
      }
      Text("Selection (\(cell%64), \(cell/64)) · mint proposals · purple overrides · cyan explicit floor")
      if let zone = plan.zone {
        Text("Cyan outlines mark fill cells. Blue deep water · orange stair adjustments. Overlay only.").font(.caption)
        let dry = current.cells?[cell].map { String(format:"$%02X",$0) } ?? "unknown native"
        let flood = plan.wetStamp(plane:plane)?[cell].map { String(format:"$%02X",$0) } ?? "unchanged"
        Text("Dry override \(dry) · flooded \(flood)")
        Button((zone.contains(cell) ? "Remove from" : "Add to") + " fill zone · \(zone.count)/255") {
          change { try $0.toggleFill(cell) }
        }.disabled(!pendingFill.isEmpty)
        Button("Queue fill toggle with water gate · \(pendingFill.count) pending") {
          updateQueue { work in
            work.tag = 0x1A
            if !work.fill.insert(cell).inserted { work.fill.remove(cell) }
          }
        }
      }
    }
  }

  @ViewBuilder private func setup(_ plan: Plan, _ current: Draft) -> some View {
    Section("Linked setup · local proposal") {
      Picker("Piece",selection:$kind) {
        ForEach(Plan.Kind.allCases,id:\.self) { Text($0.rawValue).tag($0) }
      }
      Button("Queue at selection") {
        updateQueue { $0.pieces.append(.init(kind:kind,cell:cell,layer:plane)) }
      }.disabled(plan.source.special == nil)
      if pending != nil {
        Text("Saved locally · \(queue.count) pieces, \(pendingFill.count) fill changes. Trigger not applied.").font(.caption)
      }
      ForEach(queue.indices,id:\.self) { i in
        let row = queue[i]
        Text("\(row.kind.rawValue) · (\(row.cell%64), \(row.cell/64)) · layer \(row.layer)")
      }
      HStack {
        Button("Clear queue") { change { $0.pending = nil } }
        Button("Save pieces only") { apply(false) }.disabled(queue.isEmpty || !pendingFill.isEmpty)
      }.buttonStyle(.bordered).disabled(queue.isEmpty && pendingFill.isEmpty)
      if queue.contains(where:{ $0.kind == .plate }) {
        Text("Linked setup adds four $24 collision cells on a clear upper anchor. Pieces only saves a placement request.").font(.caption)
      }
      ForEach(plan.additions.indices,id:\.self) { i in
        let row = plan.additions[i]
        Text("Proposed \(row.kind.rawValue) · (\(row.cell%64), \(row.cell/64)) · layer \(row.layer)")
      }
      if plan.source.oracle == true && !plan.source.jabu && room.id != 0x25 {
        Picker("Empty slot",selection:Binding(get:{ slot },set:{ value in
          if pending == nil { selectedSlot = value } else { updateQueue { $0.slot = value } }
        })) {
          Text("Tag 1").tag(1)
          Text("Tag 2").tag(2)
        }.pickerStyle(.segmented)
        Picker("Trigger",selection:Binding(get:{ tag },set:{ value in
          if pending == nil { selectedTag = value } else { updateQueue { $0.tag = value } }
        })) {
          ForEach([0x0A,0x13,0x14,0x16,0x17,0x1A,0x21,0x27,0x33,0x36,0x3C],id:\.self) { id in
            Text(Plan.tags[id] ?? "Unknown").tag(id)
          }
        }
        .disabled(!pendingFill.isEmpty)
        if tag == 0x14 { Toggle("Add $04 pull switch at selection",isOn:$pull) }
        requirements(plan.needs(tag,room:room,draft:current))
        Button("Save trigger and queued pieces together") { apply(true) }
          .disabled(current.settings?["tag\(slot)"] != 0 || (tag == 0x1A && plan.zone == nil))
      }
      Text("Checks saved anchors only. Piece sizes, collisions and trigger behavior need Mac review.").font(.caption)
    }
  }

  @ViewBuilder private func related(_ plan: Plan) -> some View {
    Section("Trigger actors · tap to locate") {
      ForEach(Array((draft?.positions ?? []).enumerated()),id:\.offset) { i, actor in
        if [4,5,6,7,0x21,0x39,0xD5].contains(actor.sprite) {
          Button(String(format:"#%d · $%02X · (%d,%d)",i+1,actor.sprite,actor.x,actor.y)) {
            cell = actor.y*128 + actor.x*2
          }
        }
      }
    }
    Section("Torches, blocks and pots") {
      if let rows = plan.source.special {
        ForEach(rows.indices,id:\.self) { i in
          let row = rows[i]
          if let lit = row.lit {
            let on = plan.litChanges[i] ?? lit
            Button("Torch (\(row.x), \(row.y)) · layer \(row.layer) · " + (on ? "Lit" : "Unlit")) {
              cell = row.y*64+row.x
              change { try $0.toggleTorch(i) }
            }
          } else {
            Button("Block (\(row.x), \(row.y)) · behavior \(row.behavior ?? -1) · order \(row.order ?? -1)") {
              cell = row.y*64+row.x
            }
          }
        }
      } else { Text("Torch and block tables unavailable") }
      if let pots = plan.source.pots {
        ForEach(pots.indices,id:\.self) { i in
          let pot = pots[i]
          Button(String(format:"Pot item $%02X · (%d,%d) · %@",pot.item,pot.x,pot.y,pot.status)) {
            cell = pot.y*64+pot.x
          }
        }
      } else { Text("Pot pairing unavailable") }
    }
    Section("Saved object links") {
      ForEach((room.objects ?? []).filter { object in
        [0x03D,0x095,0x0BC,0xC9,0xD8,0xD9,0x11E,0x11F,0x120,0x124,0x133,0x135,0x137,0xFAF].contains(object.id)
          || object.name.localizedCaseInsensitiveContains("switch")
      },id:\.index) { object in
        NavigationLink("\(object.name) · (\(object.x), \(object.y))") {
          TabletLibraryPreview(client:client,page:page,enabled:enabled,
            key:.init(kind:"room",id:room.id,variant:room.variant,version:room.version),focus:object.index)
        }
      }
      NavigationLink("Inspect shutters") { TabletDoors(room:room) }.disabled(room.doorRows == nil)
      Text("Lit decorations do not count as lightable torch records.").font(.caption)
    }
  }

  var body: some View {
    Form {
      Section {
        Text(notice)
        HStack {
          Button("Undo",action:undo).disabled(history.isEmpty)
          Button("Redo",action:redo).disabled(future.isEmpty)
        }.buttonStyle(.bordered)
      }
      if let draft, let inputs = room.systems, inputs.room == room.id {
        let plan = draft.systems ?? Plan(inputs)
        tags(plan,draft)
        water(plan,draft)
        canvas(plan,draft)
        setup(plan,draft)
        related(plan)
      } else { Text("Matching room systems unavailable") }
    }.navigationTitle("Tags and water")
  }
}
#endif
