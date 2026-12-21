#!/bin/bash
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
  echo 'import Foundation'
  # The optional packet field is supplied in the integration hunk.
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift |
    awk '/^  let mechanics: TabletMechanicsSource/ {included=1}
         /^  let dialogueRevision:/ && !included {print "  let mechanics: TabletMechanicsSource?"} {print}'
  sed '/^#if canImport(SwiftUI)/,$d' src/ios/iOS/TabletRoomSystems.swift
  sed '/^#if canImport(SwiftUI)/,$d' src/ios/iOS/TabletRoomMechanics.swift
  cat <<'SWIFT'
typealias Draft = TabletMechanicsDraft
typealias Packet = TabletLibraryData
func packet(_ json: String) throws -> Packet {
  try JSONDecoder().decode(Packet.self,from:Data(json.utf8))
}
func rejects(_ work: () throws -> Void) {
  do { try work(); fatalError("accepted invalid edit") } catch {}
}
func verify(_ room: Packet, _ dialogue: Packet) throws {
  let source = try Draft(room:room,dialogue:dialogue)
  var draft = source
  let second = source.original[1]
  let target = Draft.choices(dialogue).first { $0.item != second.item && $0.message != nil }!
  try draft.assign(target.item,chest:second.index,dialogue:dialogue)
  let file = URL(fileURLWithPath:CommandLine.arguments[1]).appendingPathComponent(UUID().uuidString)
  let bytes = try draft.save(file,baseline:nil)
  let reopened = try Draft(room:room,dialogue:dialogue).reopen(Draft.read(file),dialogue:dialogue)
  precondition(reopened == draft && reopened.edited[0] == source.original[0])
  let preview = Draft.choices(dialogue).first { $0.item == reopened.edited[1].item }!
  precondition(preview.item == target.item && preview.message == target.message)
  let row = dialogue.messages!.first { $0.id == preview.message }!
  if room.id == 287 { precondition(row.id == 0 && row.text == "New" && reopened.edited[0].item == 254) }
  rejects { _ = try source.save(file,baseline:nil) }
  rejects { try draft.assign(999,chest:second.index,dialogue:dialogue) }
  rejects { try draft.assign(target.item,chest:-1,dialogue:dialogue) }
  rejects { _ = try source.reopen(Data(),dialogue:dialogue) }
  try draft.move(1,x:31,y:0)
  rejects { try draft.move(1,x:32,y:0) }
  _ = try draft.save(file,baseline:bytes)
  let moved = try source.reopen(Draft.read(file),dialogue:dialogue)
  precondition(moved == draft && moved.positions![0] == source.actors![0])
  print("PASS room",room.id,"second chest",second.item,"->",preview.item,"receipt",row.id,"first preserved, reopen, move and guards")
}
let v = String(repeating:"a",count:64)
let room = try packet("""
{"kind":"room","version":"\(v)","id":287,"variant":-1,"image":"AQ==","slots":[],"entrances":[],"objects":[],"blockset":1,
"actors":[{"sprite":2,"name":"A","x":1,"y":1},{"sprite":2,"name":"A","x":2,"y":2}]}
""")
let dialogue = try packet("""
{"kind":"dialogue","version":"\(v)","dialogueRevision":"\(v)","id":0,"variant":0,"spriteLinks":[],
"messages":[{"id":0,"bank":"A","text":"New"}],"chestLinks":[
{"room":287,"index":5,"item":31,"name":"Old"},{"room":287,"index":0,"item":254,"name":"Custom"},
{"room":1,"index":0,"item":6,"name":"Other","message":0}]}
""")
try verify(room,dialogue)
func route(_ wall:String,_ slot:Int,_ id:Int,_ type:Int = 0) -> TabletDoorReturn? {
  TabletDoorReturn(.init(index:0,x:0,y:0,name:"",type:type,position:slot,direction:wall),room:id)
}
precondition(route("West",2,16) == nil && route("East",6,15) == nil)
precondition(route("North",1,0) == nil && route("South",6,335) == nil)
precondition(route("North",6,75)?.target == 75 && route("South",0,75)?.position == 6)
precondition(route("West",2,75,14) == nil && route("East",12,75) == nil)
let west = route("West",2,75)!
precondition(west.target == 74 && west.position == 8 && west.direction == "East")
let neighbor = try packet("""
{"kind":"room","version":"\(v)","id":74,"variant":-1,"image":"AQ==","slots":[],"objects":[],"blockset":1,"entrances":[],"doorRows":[
{"index":0,"direction":"East","type":0,"position":8,"name":"Normal","x":58,"y":47}]}
""")
precondition(west.status(neighbor,version:v) == "Matching normal return")
precondition(west.status(neighbor,version:"old") == "Return data unavailable")
let stair = Packet.Object(id:0x138,index:0,x:0,y:0,name:"")
precondition(stair.isRoomStair)
let initial = try Draft(room:room,dialogue:dialogue)
var forged = try JSONSerialization.jsonObject(with:JSONEncoder().encode(initial)) as! [String:Any]
forged["room"] = 1
rejects { _ = try initial.reopen(JSONSerialization.data(withJSONObject:forged),dialogue:dialogue) }
print("PASS door geometry, boundary, unsupported, revision, stair and foreign draft checks")
let root = URL(fileURLWithPath:CommandLine.arguments[1])
let payload = try String(contentsOf:root.appendingPathComponent("mechanics.json"),encoding:.utf8)
let rich = try packet("""
{"kind":"room","version":"\(v)","id":287,"variant":-1,"image":"AQ==","slots":[],"entrances":[],"objects":[],"blockset":1,
"actors":[{"sprite":2,"name":"A","x":1,"y":1},{"sprite":2,"name":"A","x":2,"y":2}],"mechanics":\(payload)}
""")
let base = try Draft(room:rich,dialogue:dialogue)
let native = base.native!
precondition(native.routes!.map(native.permits) == [true,false,false,false,true,false,true,false])
precondition(native.expanded[0].portal == true && native.expanded[0].compiled == true)
precondition(base.cells?[0] == 0 && base.cells?[4095] == 135 && base.cells?[1] == nil)
var old = initial
try old.move(0,x:10)
let migrated = try base.reopen(JSONEncoder().encode(old),dialogue:dialogue)
precondition(migrated.positions?[0].x == 10 && migrated.positions?[1].flags?.drop == 1)
var edit = base
rejects { try edit.remove(1) }
try edit.remove(0)
try edit.add(228,x:0,y:29)
try edit.configure(1,subtype:24)
rejects { try edit.configure(1,layer:1) }
try edit.configure(1,subtype:31,layer:1)
rejects { try edit.move(1,y:31) }
rejects { try edit.configure(1,subtype:32) }
try edit.move(1,x:17,y:16)
try edit.paint(0,value:nil)
try edit.paint(1,value:0)
try edit.set("is_dark",1)
try edit.set("palette",71)
try edit.redirect(0,to:286)
rejects { try edit.redirect(1,to:286) }
rejects { try edit.redirect(0,to:32) }
rejects { try edit.paint(4096,value:1) }
rejects { try edit.set("palette",72) }
let local = root.appendingPathComponent("round2.json")
let after = try edit.save(local,baseline:nil)
let restored = try base.reopen(Draft.read(local),dialogue:dialogue)
precondition(restored == edit && restored.positions?[0].origin == 1)
precondition(restored.cells?[0] == nil && restored.cells?[1] == 0 && restored.cells?[4095] == 135)
let undone = try base.save(local,baseline:after)
let before = try base.reopen(Draft.read(local),dialogue:dialogue)
precondition(before == base)
_ = try restored.save(local,baseline:undone)
let redone = try base.reopen(Draft.read(local),dialogue:dialogue)
precondition(redone == edit)
rejects { _ = try initial.reopen(after,dialogue:dialogue) }
precondition(route("South",7,247) == nil && route("North",2,259) == nil)
precondition(west.status(room,version:v) == "Return data unavailable")
print("PASS old draft migration, add/remove, flags, protected drops, reserved bytes, collision floor/inherit, properties, stair edits, scripted link rejection, neighbor identity, undo/redo reopen")
if CommandLine.arguments.count > 2 {
  let base = URL(fileURLWithPath:CommandLine.arguments[2])
  func load(_ name:String) throws -> Packet {
    try JSONDecoder().decode(Packet.self,from:Data(contentsOf:base.appendingPathComponent(name+".json")))
  }
  try verify(load("room"),load("dialogue"))
}
SWIFT
} > "$tmp/main.swift"
python3 -B scripts/pencil/test_tablet_mechanics_packet.py > "$tmp/mechanics.json"
xcrun swift -DMECHANICS_MODEL "$tmp/main.swift" "$tmp" "$@"
