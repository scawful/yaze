#!/bin/bash
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
PYTHONPATH=scripts/pencil python3 -B - <<'PY' > "$tmp/fixtures.json"
from tablet_room_systems import room_systems
import json
def inspect(cmd, room):
    assert cmd == "dungeon-room-states"
    return dict(room_id=room.split("=")[1], rom_loaded=True, states=[
        dict(name=n, decodes=True, collision_cells=7, objects="/private", build_generated=True)
        for n in ("low", "high")])
packets = []
for room in (0x27, 0x25, 0x127, 0x131, 0x141, 0x12B, 0x14F):
    info = dict(room_id=room, oracle_systems=True,
                special_objects=[dict(entity_kind="torch", coordinate_space="room_tile8",
                                      x=4, y=4, layer=1, lit=False, reserved_bit=1),
                                 dict(entity_kind="pushable_block", coordinate_space="room_tile8",
                                      x=6, y=9, layer=0, behavior_layer=1, load_order=16)],
                pot_items=dict(room_id=hex(room), items=[dict(tile_x=5,tile_y=8,item_id="0xFE",pair_status="paired")]))
    if room in (0x27,0x25):
        info["water_zone"] = dict(mask=1 if room==0x27 else 2,wide=False,offsets=[8,9,10])
    inputs = room_systems(info,inspect)
    assert "/private" not in json.dumps(inputs)
    packets.append(dict(kind="room",version="a"*64,id=room,variant=-1,image="AQ==",slots=[],blockset=1,
        entrances=[],objects=[dict(id=0x120,index=0,name="Decoration",x=4,y=8)],
        actors=[],doorRows=[],systems=inputs,
        mechanics=dict(room=room,flags=[],settings=dict(tag1=0,tag2=0),
                       stairs=[],expanded=[],routes=[],overrides=[8*256,9*256+135])))
hub = packets[1]
hub["actors"] = [dict(sprite=57, name="Baby", x=11, y=12)]
hub["mechanics"]["flags"] = [dict(layer=0, subtype=0, drop=0)]
hub["objects"] += [dict(id=0x124, name="Hatch", index=1,x=13,y=9),
                   dict(id=0x11F,name="Star",index=2,x=24,y=8)]
water = json.loads(json.dumps(packets[0]))
water["mechanics"]["settings"]["tag1"] = 0x35
packets.append(water)
print(json.dumps(packets))
PY
{
  echo 'import Foundation'
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift
  for name in TabletRoomMechanics TabletRoomSystems; do
    sed '/^#if canImport(SwiftUI)/,$d' "src/ios/iOS/$name.swift"
  done
  cat <<'SWIFT'
typealias Plan = TabletSystemPlan
typealias Draft = TabletMechanicsDraft
typealias Packet = TabletLibraryData
let dir = URL(fileURLWithPath:CommandLine.arguments[1])
let packets = try JSONDecoder().decode([Packet].self,from:Data(contentsOf:dir.appendingPathComponent("fixtures.json")))
let room = packets[0]
let v = room.version
let dialogue = try JSONDecoder().decode(Packet.self,from:Data("""
{"kind":"dialogue","version":"\(v)","dialogueRevision":"\(v)","id":0,"variant":0,"spriteLinks":[],
"messages":[{"id":0,"bank":"A","text":"Test"}],"chestLinks":[]}
""".utf8))
func rejects(_ operation: () throws -> Void) {
  do { try operation(); fatalError("unsafe setup accepted") } catch {}
}
let before = try Draft(room:room,dialogue:dialogue)
let source = room.systems!
var plan = Plan(source)
precondition(plan.zone == [8,9,10] && before.cells?[8] == 0 && before.cells?[9] == 135)
precondition(plan.needs(0x33,room:room,draft:before).first?.present == 1)
precondition(source.pots?[0].item == 254 && source.special?[1].order == 16)
let upper = plan.wetStamp(plane:0)!
let lower = plan.wetStamp(plane:1)!
precondition(upper[8] == 8 && lower[9] == 8 && lower[100] == nil)
for start in [25,52] {
  precondition(upper[27*64+start] == 3 && lower[28*64+start+3] == 3)
  precondition(upper[27*64+start+1] == 0 && lower[27*64+start+1] == 10)
  precondition(upper[28*64+start+2] == 8 && lower[28*64+start+2] == 8)
}
try plan.toggleFill(11)
try plan.toggleTorch(0)
precondition(plan.litChanges[0] == true && source.special?[0].reserved == 1 && source.special?[0].layer == 1)
rejects { try plan.toggleTorch(1) }
rejects { try plan.toggleFill(4096) }
var modified = before
modified.systems = plan
let row = Plan.Addition(kind:.gate,cell:64*16+8,layer:0)
let after = try Plan.setup(modified,room:room,slot:1,tag:0x1A,pieces:[row],fillCells:[8,12])
precondition(after.settings?["tag1"] == 26 && after.settings?["tag2"] == 0 && after.cells == before.cells)
precondition(after.systems?.zone == [9,10,11,12] && after.systems?.additions == [row])
rejects { _ = try Plan.setup(after,room:room,slot:1,tag:0x14,pieces:[]) }
rejects { _ = try Plan.setup(before,room:room,slot:1,tag:0x23,pieces:[]) }
rejects { _ = try Plan.setup(before,room:room,slot:1,tag:0x37,pieces:[]) }
rejects { _ = try Plan.setup(before,room:room,slot:1,tag:0x33,pieces:[row,row]) }
rejects { try plan.place(.init(kind:.torch,cell:4*64+4,layer:1),room:room) }
rejects { try plan.place(.init(kind:.block,cell:63,layer:0),room:room) }
let pressure = try Plan.setup(before,room:room,slot:1,tag:0x16,pieces:[.init(kind:.plate,cell:512,layer:0)])
precondition(pressure.cells?[512] == 36 && pressure.cells?[577] == 36 && pressure.cells?[8] == 0)
rejects { _ = try Plan.setup(before,room:room,slot:1,tag:0x16,pieces:[.init(kind:.plate,cell:8,layer:0)]) }
rejects { _ = try Plan.setup(before,room:room,slot:1,tag:0x1A,pieces:[],fillCells:[8,9,10]) }
let hub = try Draft(room:packets[1],dialogue:dialogue)
let valves = try Plan.pairedValves(hub,room:packets[1])
precondition(valves.positions?.map(\.sprite) == [57,4,4] && valves.positions?.map(\.y) == [12,6,15])
precondition(hub.positions?.count == 1 && valves.settings == hub.settings && valves.cells == hub.cells)
rejects { _ = try Plan.pairedValves(valves,room:packets[1]) }
let valveRead = try hub.reopen(JSONEncoder().encode(valves),dialogue:dialogue,packet:packets[1])
precondition(valveRead == valves)
let lever = try Plan.setup(before,room:room,slot:2,tag:0x14,pieces:[.init(kind:.pot,cell:128,layer:0)],switchCell:400)
precondition(lever.positions?.first?.sprite == 4 && before.positions?.count == 0)
let torches = try Plan.setup(before,room:room,slot:2,tag:0x33,pieces:[8,12,16].map { .init(kind:.torch,cell:$0,layer:0) })
precondition(torches.systems?.needs(0x33,room:room,draft:torches).first?.proposed == 3)
rejects { _ = try Plan.setup(torches,room:room,slot:1,tag:0x16,pieces:[]) }
let path = dir.appendingPathComponent("draft.json")
let bytes = try after.save(path,baseline:nil)
func readback() throws -> Draft { try before.reopen(Draft.read(path),dialogue:dialogue,packet:room) }
let reopened = try readback()
precondition(reopened == after)
rejects { _ = try before.reopen(bytes,dialogue:dialogue,packet:packets[2]) }
let undo = try before.save(path,baseline:bytes)
let restored = try readback()
precondition(restored == before)
_ = try reopened.save(path,baseline:undo)
let redone = try readback()
precondition(redone == after)
for packet in packets.dropFirst().dropLast() {
  let other = Plan(packet.systems!)
  precondition(other.zone == nil)
  let draft = try Draft(room:packet,dialogue:dialogue)
  rejects { _ = try Plan.setup(draft,room:packet,slot:1,tag:0x1A,pieces:[]) }
}
precondition(packets[1].systems?.states?.map(\.name) == ["low","high"])
precondition(packets[3].systems!.jabu && packets[4].systems!.jabu && !packets[5].systems!.jabu)
let raised = try Plan.simulate(room:0x25,bits:0xC3,action:.raise)
let lowered = try Plan.simulate(room:0x25,bits:raised,action:.lower)
let valve = try Plan.simulate(room:0x12B,bits:lowered,action:.mainValve)
let calm = try Plan.simulate(room:0x38,bits:valve,action:.calm)
precondition(raised == 0xDF && lowered == 0xDB && valve == 0xFB && calm == 0x7B)
rejects { _ = try Plan.simulate(room:0x127,bits:0,action:.fill) }
// Interrupt after queueing but before linking. Cold reopen with the saved
// source tag, a prior proposal, a two-piece queue and a competing writer.
let water = packets.last!
let base = try Draft(room:water,dialogue:dialogue)
let recoveryURL = dir.appendingPathComponent("water.json")
var progress = base
var existing = Plan(water.systems!)
let original = Plan.Addition(kind:.torch,cell:704,layer:1)
try existing.place(original,room:water)
progress.systems = existing
let prior = try progress.save(recoveryURL,baseline:nil)
let linked = [row,Plan.Addition(kind:.block,cell:1536,layer:1)]
let work = Plan.Pending(slot:2,tag:0x1A,pieces:linked,fill:[8,12])
progress.systems?.pending = work
let pendingBytes = try progress.save(recoveryURL,baseline:prior)
func recover() throws -> Draft {
  try Draft(room:water,dialogue:dialogue).reopen(Draft.read(recoveryURL),dialogue:dialogue,packet:water)
}
let resumed = try recover()
precondition(resumed == progress && resumed.settings == base.settings)
precondition(resumed.systems?.pending == work && resumed.systems?.zone == [8,9,10])
precondition(resumed.systems?.additions == [original] && resumed.settings?["tag1"] == 0x35)
rejects { _ = try Plan.setup(resumed,room:water,slot:2,tag:0x1A,pieces:[row]) }
let applied = try Plan.setup(resumed,room:water,slot:work.slot,tag:work.tag,pieces:work.pieces,fillCells:work.fill)
let appliedBytes = try applied.save(recoveryURL,baseline:pendingBytes)
let cold = try recover()
precondition(cold == applied && cold.systems?.pending == nil && cold.systems?.zone == [9,10,12])
precondition(cold.settings?["tag1"] == 0x35 && cold.settings?["tag2"] == 0x1A)
precondition(cold.systems?.additions == [original]+linked && cold.cells == base.cells)
let undoBytes = try resumed.save(recoveryURL,baseline:appliedBytes)
let undone = try recover()
precondition(undone == resumed)
var other = undone
try other.set("tag1",0x34)
let competing = try other.save(recoveryURL,baseline:undoBytes)
rejects { _ = try applied.save(recoveryURL,baseline:undoBytes) }
let untouched = try Data(contentsOf:recoveryURL)
precondition(untouched == competing)
var invalid = other
invalid.systems?.pending?.fill.insert(4096)
rejects { _ = try base.reopen(JSONEncoder().encode(invalid),dialogue:dialogue,packet:water) }
print("PASS D4 interrupted queue, original tag and objects, apply, cold reopen, undo, stale writer and invalid fill")
print("PASS paired dry/wet A+B ladder cells, source retention, linked setup, conflict guards, disk undo/redo, D4, Jabu and expanded rooms")
SWIFT
} > "$tmp/main.swift"
xcrun swift -DMECHANICS_MODEL "$tmp/main.swift" "$tmp"
