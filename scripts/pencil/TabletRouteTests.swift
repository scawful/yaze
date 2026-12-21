import Foundation

@main struct TabletRouteTests {
  static func reject(_ body:() throws -> Void) {
    do { try body(); fatalError("invalid input accepted") } catch {}
  }
  @MainActor static func main() throws {
    let root = URL(fileURLWithPath:CommandLine.arguments[1])
    let rows = try String(contentsOf:root.appendingPathComponent("expected"),encoding:.utf8)
      .split(separator:"\n").map { $0.split(separator:" ").map { Int($0)! } }
    precondition(rows.count == 119)
    for row in rows {
      if row.count < 4 {
        precondition(TabletRoutePacket.ports(row[0]) == row[1])
        if row.count == 3 { precondition(TabletRoutePacket.ports(row[0],on:true) == row[2]) }
      } else {
        let f = TabletEntranceFrame(room:row[0],entrance:5,playerX:row[1],playerY:row[2],scrolling:0,
          x:0,y:0,triggerX:0,triggerY:0,quadrant:7,bounds:[]).framed()
        precondition(f.valid && [f.x,f.y,f.triggerX,f.triggerY] == Array(row[3...6]))
        precondition(f.quadrant == (row[0] == 0x104 ? 7 : row[7]) && f.bounds == Array(row[8...]))
      }
    }
    print("PASS native 15 rail masks, 8 switch states, 100 camera vectors including $104")
    let data = try Data(contentsOf:root.appendingPathComponent("packets"))
    let packets = try JSONDecoder().decode([TabletRoutePacket].self,from:data)
    let cart = packets[0], pipe = packets[1], v = String(repeating:"a",count:64)
    precondition(cart.valid && cart.findings([]).isEmpty && cart.component(130,switches:[]).count == 3)
    let initial = TabletRouteDraft(version:v,original:cart)
    var d = initial
    try d.record(.node(132,0))
    var check = try d.snapshot()
    precondition(check.findings([]).contains { $0.contains("Disconnected") })
    d.undo()
    reject { try d.record(.node(133,176)) }
    reject { try d.record(.dock(136,4,185)) }
    reject { try d.record(.dock(136,8,185)) }
    try d.record(.dock(136,7,186))
    check = try d.snapshot()
    precondition(check.actors.last?.subtype == 7 && check.authored[136] == 186)
    d.undo()
    var unpaired = cart
    unpaired.tiles[132] = 208
    precondition(unpaired.findings([]).contains { $0.contains("Unpaired") })
    unpaired.actors += [.init(index:1,sprite:176,subtype:3,layer:0,cell:132),
                        .init(index:2,sprite:175,subtype:3,layer:0,cell:128)]
    precondition(unpaired.links(132,switches:[]) == [134] && unpaired.links(132,switches:[3]) == [130])
    var missing = cart
    missing.authored.removeAll()
    precondition(missing.findings([]).contains { $0.contains("authored") })
    precondition(pipe.valid && pipe.findings([]).count == 1)
    var pd = TabletRouteDraft(version:v,original:pipe)
    reject { try pd.record(.dock(130,7,185)) }
    reject { try pd.record(.node(130,208)) }
    try pd.record(.node(48*64+15,176))
    let mouth = try pd.snapshot()
    precondition(mouth.findings([]).contains { $0.contains("Mouth") })
    pd.undo()
    for y in 47...49 { try pd.record(.node(y*64+30,0)) }
    let broken = try pd.snapshot()
    precondition(broken.findings([]).contains { $0.contains("disconnected") })
    print("PASS cart graph break, switch pairing, authored stop, linked return, A6 blocked mouth and broken lane")
    reject { try d.record(.frame(cart.adjacent[0])) }
    let frame = cart.camera!.framed()
    try d.record(.frame(frame))
    try d.save(root,prior:initial)
    var reopened = try initial.load(root)
    check = try reopened.snapshot()
    precondition(check.camera == frame && check.adjacent == cart.adjacent && check.tiles == cart.tiles)
    reject { try d.save(root,prior:initial) }
    reopened.undo()
    let back = try reopened.snapshot()
    precondition(back == cart)
    reopened.redo()
    precondition(reopened == d)
    print("PASS framing edit, neighbor isolation, saved reopen, stale writer, undo and redo")
  }
}
