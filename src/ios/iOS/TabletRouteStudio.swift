import Foundation

// Camera values are world pixels. Bounds are QN FN QS FS QW FW QE FE.
struct TabletEntranceFrame: Codable, Equatable {
  let room, entrance, playerX, playerY, scrolling: Int
  var x, y, triggerX, triggerY, quadrant: Int
  var bounds: [Int]
  var baseX: Int { room % 16 * 512 }
  var baseY: Int { room / 16 * 512 }
  var valid: Bool {
    guard (0..<0x128).contains(room), (0...255).contains(entrance),
          (baseX...baseX+511).contains(playerX), (baseY...baseY+511).contains(playerY),
          (baseX...baseX+256).contains(x), (baseY+16...baseY+272).contains(y),
          x%8 == 0, y%8 == 0, (127...383).contains(triggerX), (135...391).contains(triggerY),
          (0...255).contains(scrolling), (0...255).contains(quadrant), bounds.count == 8 else { return false }
    return bounds.indices.allSatisfy { (0...($0 < 4 ? 37 : 31)).contains(bounds[$0]) }
  }
  func framed(_ dx:Int = 0, _ dy:Int = 0) -> Self {
    var result = self
    result.x = min(baseX+256,max(baseX,((playerX-120) & ~7)+dx))
    result.y = min(baseY+272,max(baseY+16,((playerY-104) & ~7)+dy))
    result.triggerX = result.x-baseX+127
    result.triggerY = result.y-baseY+119
    let px = result.x/256, py = result.y/256
    result.bounds = [py,baseY/256,py,baseY/256+1,px,baseX/256,px,baseX/256+1]
    if room != 0x104 {
      result.quadrant = (playerX-baseX >= 256 ? 16 : 0) | (playerY-baseY >= 256 ? 2 : 0)
    }
    return result
  }
}

struct TabletRoutePacket: Codable, Equatable {
  enum Kind: String, Codable { case cart, pipeA6, camera }
  struct Actor: Codable, Equatable {
    let index, sprite, subtype, layer: Int
    var cell: Int
  }
  struct Start: Codable, Equatable {
    let route, room, x, y: Int
    var valid: Bool {
      (0..<32).contains(route) && (1..<336).contains(room) &&
      (0...65535).contains(x) && (0...65535).contains(y) &&
      x/512 == room%16 && y/512 == room/16 && x%8 == 0 && y%8 == 0
    }
    var cell: Int { y%512/8*64+x%512/8 }
  }
  struct Join: Codable, Equatable {
    let cell, direction, room, neighbor: Int
    let compatible: Bool
  }
  let room, entrance, layer: Int
  let kind: Kind
  let resolved: Bool
  let starts: [Start]?
  let joins: [Join]
  let blocked: [Int]
  let adjacent: [TabletEntranceFrame]
  var actors: [Actor]
  var tiles: [Int:Int] // sparse Tile8 indices, explicit zero differs from missing
  var authored: [Int:Int]
  var camera: TabletEntranceFrame?
  var entranceStatus: String {
    if entrance < 0 { return "Camera unavailable · No regular entrance selected." }
    let id = String(format:"$%02X",entrance)
    if layer != 0 && camera == nil {
      return "Graphics entrance " + id + " · Open the upper layer for entrance framing."
    }
    guard let camera, camera.room == room, camera.entrance == entrance, camera.valid else {
      return "Graphics entrance " + id + " · No verified camera for this room and entrance."
    }
    return "Regular entrance " + id
  }
  static func even(_ cell:Int) -> Bool { (0..<4096).contains(cell) && cell & 65 == 0 }
  static func neighbor(_ i:Int, _ bit:Int, step:Int) -> Int? {
    let x = i%64 + (bit == 4 ? -step : bit == 8 ? step : 0)
    let y = i/64 + (bit == 1 ? -step : bit == 2 ? step : 0)
    return (0..<64).contains(x) && (0..<64).contains(y) ? y*64+x : nil
  }
  static let directions = [1,2,4,8]
  static let opposite = [1:2,2:1,4:8,8:4]
  // MinecartCollisionTileDirMask and MinecartSwitchTileStatePorts.
  static func ports(_ tile:Int, on:Bool = false) -> Int {
    if (0xB0...0xBE).contains(tile) {
      return [12,3,10,9,6,5,15,2,1,8,4,14,13,7,11][tile-0xB0]
    }
    if (0xD0...0xD3).contains(tile) {
      return (on ? [6,10,5,9] : [10,9,6,5])[tile-0xD0]
    }
    return 0
  }
  var valid: Bool {
    guard (0..<336).contains(room), (-1...255).contains(entrance), (0...1).contains(layer),
          (kind != .pipeA6 || (room == 0xA6 && layer == 0)),
          (kind != .cart || room != 0xA6),
          blocked.allSatisfy({ (0..<4096).contains($0) }),
          [tiles,authored].allSatisfy({ table in table.allSatisfy {
            (0..<4096).contains($0.key) && (0...255).contains($0.value) } }),
          Set(actors.map(\.index)).count == actors.count,
          actors.allSatisfy({ Self.even($0.cell) && (0..<65535).contains($0.index) && (0...1).contains($0.layer)
            && (0...255).contains($0.sprite) && (0...255).contains($0.subtype) }),
          joins.allSatisfy({ (0..<4096).contains($0.cell) && (0..<4096).contains($0.neighbor)
            && Self.directions.contains($0.direction) && (0..<336).contains($0.room) }),
          adjacent.allSatisfy({ $0.valid && abs($0.room%16-room%16)+abs($0.room/16-room/16) == 1 })
    else { return false }
    if let camera, !camera.valid || camera.room != room || camera.entrance != entrance { return false }
    if let starts, !starts.allSatisfy(\.valid) || Set(starts.map(\.route)).count != starts.count ||
      Set(starts.map { [$0.room,$0.cell] }).count != starts.count { return false }
    return true
  }
  func ports(at cell:Int, switches:Set<Int>) -> Int {
    let tile = tiles[cell] ?? 0
    if kind == .pipeA6 { return (0xB0...0xBE).contains(tile) ? 15 : 0 }
    let channel = actors.first { $0.cell == cell && $0.layer == layer && $0.sprite == 0xB0 }?.subtype
    return Self.ports(tile,on:channel.map(switches.contains) ?? false)
  }
  func links(_ cell:Int, switches:Set<Int>) -> [Int] {
    let mask = ports(at:cell,switches:switches)
    return Self.directions.compactMap { bit in
      guard mask & bit != 0,
            let next = Self.neighbor(cell,bit,step:kind == .cart ? 2 : 1),
            ports(at:next,switches:switches) & (Self.opposite[bit] ?? 0) != 0 else { return nil }
      return next
    }
  }
  func component(_ cell:Int, switches:Set<Int>) -> Set<Int> {
    guard ports(at:cell,switches:switches) != 0 else { return [] }
    var visited: Set<Int> = [cell], pending = [cell]
    while let i = pending.popLast() {
      for n in links(i,switches:switches) where visited.insert(n).inserted { pending.append(n) }
    }
    return visited
  }

  func findings(_ switches:Set<Int>) -> [String] {
    guard valid else { return ["Invalid source or placement"] }
    guard kind != .camera else { return ["No route data"] }
    var issues = [String]()
    if !resolved { issues.append("Partial collision data · connectivity unverified") }
    let rows = actors.filter { $0.layer == layer }
    if kind == .pipeA6 {
      for (id,x) in [(0xB0,20),(0xB1,40)] {
        if rows.filter({ $0.sprite == id && $0.cell == 48*64+x }).count != 1 {
          issues.append(String(format:"Missing pipe actor $%02X",id))
        }
      }
      for y in 48...49 {
        for x in [16,45] where tiles[y*64+x] != 0xBE { issues.append("Station missing at \(x), \(y)") }
        for x in [15,46] where tiles[y*64+x] != 0 { issues.append("Mouth blocked or unknown at \(x), \(y)") }
      }
      if tiles.values.filter({ (0xB0...0xBE).contains($0) }).count <= 80 { issues.append("Incomplete pipe lane") }
      if !component(48*64+16,switches:[]).contains(48*64+45) { issues.append("Pipe lane disconnected") }
      return issues
    }
    let rails = tiles.keys.filter { Self.even($0) && Self.ports(tiles[$0]!) != 0 }.sorted()
    if let first = rails.first {
      let reachable = component(first,switches:switches)
      if !rails.allSatisfy(reachable.contains) { issues.append("Disconnected rails in this switch state") }
    } else { issues.append("No aligned rails") }
    if starts == nil { issues.append("Start table unavailable") }
    for start in starts ?? [] where start.room == room {
      let matches = actors.filter { $0.sprite == 0xA3 && $0.subtype == start.route && $0.cell == start.cell }
      if matches.count != 1 { issues.append("Route \(start.route) needs one matching home cart") }
      if matches.contains(where:{ $0.layer == layer }) && !(0xB7...0xBA).contains(authored[start.cell] ?? 0) {
        issues.append("Missing authored home stop for route \(start.route)")
      }
    }
    for actor in rows {
      if actor.sprite == 0xA3 {
        if actor.subtype >= 32 || !(0xB7...0xBA).contains(tiles[actor.cell] ?? 0) {
          issues.append("Invalid cart or stop at actor \(actor.index)")
        }
        if let starts, !starts.contains(where:{ $0.route == actor.subtype }) { issues.append("Inactive cart route \(actor.subtype)") }
      }
      if actor.sprite == 0xB0 && !(0xD0...0xD3).contains(tiles[actor.cell] ?? 0) {
        issues.append("Switch actor \(actor.index) lacks a switch tile")
      }
    }
    let obstacles = Set(blocked)
    for i in rails {
      let label = "\(i%64), \(i/64)"
      if [i,i+1,i+64,i+65].contains(where:obstacles.contains) { issues.append("Blocked rail at "+label) }
      if (0xD0...0xD3).contains(tiles[i]!) {
        let controllers = rows.filter { $0.sprite == 0xB0 && $0.cell == i }
        if controllers.count != 1 || !rows.contains(where:{ $0.sprite == 0xAF && $0.subtype == controllers.first?.subtype }) {
          issues.append("Unpaired switch at "+label)
        }
      }
      let connected = links(i,switches:switches).count
      let seams = joins.filter { $0.cell == i && $0.compatible && ports(at:i,switches:switches) & $0.direction != 0 }
      if connected + seams.count < ports(at:i,switches:switches).nonzeroBitCount {
        issues.append("Open connection at "+label)
      }
    }
    return issues
  }
}

struct TabletRouteDraft: Codable, Equatable {
  enum Edit: Codable, Equatable {
    case node(Int,Int), dock(Int,Int,Int), frame(TabletEntranceFrame)
  }
  enum Failure: Error { case unsupported, stale }
  let version: String
  let original: TabletRoutePacket
  private(set) var past: [Edit] = []
  private(set) var future: [Edit] = []
  func snapshot() throws -> TabletRoutePacket {
    guard original.valid, version.count == 64, version.allSatisfy({ $0.isHexDigit }) else { throw Failure.unsupported }
    var p = original
    for edit in past {
      switch edit {
      case let .node(cell,tile):
        guard p.kind != .camera, (0..<4096).contains(cell), !p.blocked.contains(cell),
              tile == 0 || (0xB0...0xBE).contains(tile) || (p.kind == .cart && (0xD0...0xD3).contains(tile)),
              p.kind == .pipeA6 || TabletRoutePacket.even(cell) else { throw Failure.unsupported }
        p.tiles[cell] = tile
        p.authored[cell] = tile
      case let .dock(cell,route,tile):
        guard p.kind == .cart, p.layer == 0, TabletRoutePacket.even(cell),
              p.starts?.contains(where:{ $0.route == route && $0.room != p.room }) == true,
              p.authored[cell].map({ $0 == 0 || TabletRoutePacket.ports($0) != 0 }) ?? true,
              (0xB7...0xBA).contains(tile), !p.blocked.contains(cell),
              !p.actors.contains(where:{ ($0.cell == cell && $0.layer == 0) || ($0.sprite == 0xA3 && $0.subtype == route) })
        else { throw Failure.unsupported }
        p.actors.append(.init(index:(p.actors.map(\.index).max() ?? -1)+1,sprite:0xA3,subtype:route,layer:0,cell:cell))
        p.tiles[cell] = tile
        p.authored[cell] = tile
      case let .frame(value):
        guard let current = p.camera, value.valid, value.room == current.room,
              value.entrance == current.entrance, value.playerX == current.playerX,
              value.playerY == current.playerY, value.scrolling == current.scrolling,
              value.quadrant == current.framed().quadrant else { throw Failure.unsupported }
        p.camera = value
      }
    }
    return p
  }
  mutating func record(_ edit:Edit) throws {
    var next = self
    next.past.append(edit)
    if try next.snapshot() != snapshot() { next.future.removeAll(); self = next }
  }
  mutating func undo() { if let e = past.popLast() { future.append(e) } }
  mutating func redo() { if let e = future.popLast() { past.append(e) } }
  func file(_ root:URL) -> URL {
    root.appendingPathComponent("\(version)-\(original.room)-\(original.entrance)-\(original.layer)-\(original.kind.rawValue).json")
  }
  func load(_ root:URL) throws -> Self {
    _ = try snapshot()
    guard FileManager.default.fileExists(atPath:file(root).path) else { return self }
    let saved = try JSONDecoder().decode(Self.self,from:Data(contentsOf:file(root)))
    guard saved.version == version, saved.original == original else { throw Failure.stale }
    var check = saved
    while !check.future.isEmpty { check.redo() }
    _ = try check.snapshot()
    return saved
  }
  @MainActor func save(_ root:URL, prior:Self) throws {
    guard try Self(version:version,original:original).load(root) == prior else { throw Failure.stale }
    _ = try snapshot()
    try FileManager.default.createDirectory(at:root,withIntermediateDirectories:true)
    try JSONEncoder().encode(self).write(to:file(root),options:.atomic)
  }
}

#if os(iOS)
import SwiftUI

struct TabletRouteStudio: View {
  let packet: TabletRoutePacket
  let version: String
  let image: UIImage
  @State private var draft: TabletRouteDraft?
  @State private var model: TabletRoutePacket?
  @State private var selected = 0
  @State private var tile = 0xB0
  @State private var route = 0
  @State private var switches = Set<Int>()
  @State private var preview: TabletEntranceFrame?
  @State private var message = ""
  private let root = URL.applicationSupportDirectory.appendingPathComponent("Yaze/RouteProposals")

  private var bound: Bool { draft?.version == version && draft?.original == packet }

  private func open() {
    draft = nil
    model = nil
    preview = nil
    switches.removeAll()
    tile = 0xB0
    do {
      let saved = try TabletRouteDraft(version:version,original:packet).load(root)
      let current = try saved.snapshot()
      draft = saved
      model = current
      preview = current.camera
      selected = current.kind == .pipeA6 ? 48*64+16 : current.tiles.keys.filter {
        TabletRoutePacket.even($0) && TabletRoutePacket.ports(current.tiles[$0]!) != 0
      }.min() ?? 0
      route = current.starts?.first?.route ?? 0
      message = saved.past.isEmpty ? "Source loaded" : "Reopened iPad proposal"
    } catch { message = "Invalid or changed source. Existing proposal retained." }
  }

  private func change(_ action:(inout TabletRouteDraft) throws -> Void) {
    guard bound, let draft else { return }
    do {
      var next = draft
      try action(&next)
      let state = try next.snapshot()
      try next.save(root,prior:draft)
      self.draft = next
      model = state
      preview = state.camera
      message = "Saved on iPad · \(next.past.count) edits"
    } catch { message = "Unsupported placement or stale source. Proposal unchanged." }
  }

  private func board(_ p:TabletRoutePacket) -> some View {
    let connected = p.component(selected,switches:switches)
    return Image(uiImage:image).resizable().interpolation(.none).aspectRatio(1,contentMode:.fit)
      .overlay {
        Canvas { ctx,size in
          let scale = size.width/512
          ctx.scaleBy(x:scale,y:scale)
          func point(_ i:Int) -> CGPoint { CGPoint(x:i%64*8+4,y:i/64*8+4) }
          if p.kind != .camera {
            for i in p.tiles.keys where p.ports(at:i,switches:switches) != 0 &&
              (p.kind == .pipeA6 || TabletRoutePacket.even(i)) {
              let center = point(i)
              let color: Color = connected.contains(i) ? .cyan : .orange
              for n in p.links(i,switches:switches) where n > i {
                var line = Path()
                line.move(to:center)
                line.addLine(to:point(n))
                ctx.stroke(line,with:.color(color),lineWidth:3)
              }
              ctx.fill(Path(ellipseIn:CGRect(x:center.x-3,y:center.y-3,width:6,height:6)),with:.color(color))
            }
            let pos = point(selected)
            ctx.stroke(Path(CGRect(x:pos.x-7,y:pos.y-7,width:14,height:14)),with:.color(.white),lineWidth:3)
          }
          if let frame = preview {
            let box = CGRect(x:frame.x-frame.baseX,y:frame.y-frame.baseY,width:256,height:224)
            ctx.fill(Path(box),with:.color(.yellow.opacity(0.15)))
            ctx.stroke(Path(box),with:.color(.yellow),lineWidth:3)
            ctx.fill(Path(ellipseIn:CGRect(x:frame.playerX-frame.baseX-4,y:frame.playerY-frame.baseY-4,
                                           width:8,height:8)),with:.color(.white))
          }
        }
      }
      .overlay {
        GeometryReader { geo in
          Color.clear.contentShape(Rectangle()).onTapGesture { pos in
            let unit = max(1,geo.size.width)/64
            let i = min(63,max(0,Int(pos.x/unit))) + min(63,max(0,Int(pos.y/unit)))*64
            selected = p.kind == .cart ? i & ~65 : i
          }
        }
      }.accessibilityLabel("Room with connected route in cyan and entrance framing in yellow")
  }
  private func routes(_ p:TabletRoutePacket) -> some View {
    let pipe = p.kind == .pipeA6
    let values = [0] + Array(0xB0...0xBE) + (pipe ? [] : Array(0xD0...0xD3))
    let links = p.links(selected,switches:switches)
    return Group {
      Section(pipe ? "D8 · Sky pipe" : "Rail nodes · layer \(p.layer)") {
        Text("Tile \(selected%64), \(selected/64) · " + (p.tiles[selected].map { String(format:"$%02X",$0) } ?? "Unknown"))
        ForEach(links,id:\.self) { i in Button("Follow to \(i%64), \(i/64)") { selected = i } }
        ForEach(p.joins.indices,id:\.self) { i in
          let join = p.joins[i]
          Button(String(format:"Source seam → $%03X · %@",join.room,join.compatible ? "linked" : "broken")) {
            selected = join.cell
          }
        }
        Picker("Propose tile",selection:$tile) {
          ForEach(values,id:\.self) { v in
            Text(Self.name(v,pipe:pipe)).tag(v)
          }
        }
        Button("Place at selection") { change { try $0.record(.node(selected,tile)) } }
          .disabled(p.blocked.contains(selected))
        if pipe {
          Text("Checks stations, mouth floor and lane continuity. Travel direction requires a ride test.")
        } else if let starts = p.starts, !starts.isEmpty, p.layer == 0 {
          Picker("Route",selection:$route) {
            ForEach(starts,id:\.route) { s in Text("Cart \(s.route) · home \(s.room)").tag(s.route) }
          }
          Button("Attach return cart and stop") { change { try $0.record(.dock(selected,route,tile)) } }
            .disabled(!(0xB7...0xBA).contains(tile))
        } else { Text("Return docks require a verified active start and upper layer.") }
      }
      Section("Actors") {
        ForEach(p.actors.filter { $0.layer == p.layer && (pipe ? [0xB0,0xB1] : [0xA3,0xAF,0xB0]).contains($0.sprite) },
                id:\.index) { actor in
          let label = pipe ? "Pipe" : actor.sprite == 0xA3 ? "Cart" : actor.sprite == 0xAF ? "Lever" : "Switch"
          Button(String(format:"%@ $%02X · %d · (%d, %d)",label,actor.sprite,actor.subtype,
                        actor.cell%64,actor.cell/64)) { selected = actor.cell }
          if !pipe && actor.sprite == 0xAF {
            Toggle("Channel \(actor.subtype) preview",isOn:Binding(get:{ switches.contains(actor.subtype) },
              set:{ on in if on { switches.insert(actor.subtype) } else { switches.remove(actor.subtype) } }))
          }
        }
      }
      Section("Static checks") {
        let findings = p.findings(switches)
        if findings.isEmpty { Text("No local findings. Riding unverified.") }
        ForEach(findings.indices,id:\.self) { i in Text(findings[i]).foregroundStyle(.orange) }
      }
    }
  }

  private static func name(_ v:Int,pipe:Bool) -> String {
    if v == 0 { return "Clear to floor" }
    if pipe { return String(format:"$%02X · %@",v,v == 0xBE ? "Station" : "Pipe") }
    let labels = ["Horizontal","Vertical","SE","NE","SW","NW","Cross","North stop","South stop",
                  "West stop","East stop","SWE","NWE","NSW","NSE"]
    return String(format:"$%02X · %@",v,v >= 0xD0 ? "Switch" : labels[v-0xB0])
  }
  private func camera(_ frame:TabletEntranceFrame, _ p:TabletRoutePacket) -> some View {
    Section("Camera · 256 × 224") {
      Text(String(format:"Quadrant $%02X · Scroll mode $%02X · Trigger %d, %d",
                  frame.quadrant,frame.scrolling,frame.triggerX,frame.triggerY))
      Text("North, south, west, east pages · " + frame.bounds.map(String.init).joined(separator:" "))
      let center = frame.framed()
      Stepper("Scroll X \(frame.x)",value:Binding(get:{ frame.x },
        set:{ preview = frame.framed($0-center.x,frame.y-center.y) }),in:frame.baseX...frame.baseX+256,step:8)
      Stepper("Scroll Y \(frame.y)",value:Binding(get:{ frame.y },
        set:{ preview = frame.framed(frame.x-center.x,$0-center.y) }),in:frame.baseY+16...frame.baseY+272,step:8)
      Button("Frame around player") { preview = center }
      Button("Restore preview") { preview = p.camera }
      Button("Save framing proposal") { change { try $0.record(.frame(frame)) } }.disabled(frame == p.camera)
      if p.adjacent.isEmpty { Text("No verified adjacent arrival frames.") }
      ForEach(p.adjacent.indices,id:\.self) { i in
        let adjacent = p.adjacent[i]
        NavigationLink(String(format:"Arrival $%03X · entrance %d",adjacent.room,adjacent.entrance)) {
          VStack {
            Text("Scroll \(adjacent.x), \(adjacent.y) · Quadrant \(adjacent.quadrant)")
            Text("Bounds " + adjacent.bounds.map(String.init).joined(separator:" "))
            Text("Read-only adjacent transition")
          }.navigationTitle("Arrival")
        }
      }
    }
  }

  var body: some View {
    Form {
      Section {
        Text(String(format:"Room $%03X · %@",packet.room,String(version.prefix(12))))
        Text(packet.entranceStatus)
        Text(message)
        Text("Local proposals only. No live warp or game changes.").font(.footnote)
        if bound, let model { board(model) }
      }
      if bound, let model {
        if let preview { camera(preview,model) }
        if model.kind != .camera { routes(model) }
      }
    }
    .navigationTitle("Routes and camera")
    .toolbar {
      ToolbarItemGroup(placement:.primaryAction) {
        Button("Undo",systemImage:"arrow.uturn.backward") { change { $0.undo() } }.disabled(draft?.past.isEmpty != false)
        Button("Redo",systemImage:"arrow.uturn.forward") { change { $0.redo() } }.disabled(draft?.future.isEmpty != false)
      }
    }
    .onAppear { if !bound { open() } }
    .onChange(of:packet) { _,_ in if !bound { open() } }
    .onChange(of:version) { _,_ in if !bound { open() } }
  }
}
#endif
