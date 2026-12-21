#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
library=src/ios/iOS/TabletProjectLibrary.swift
if ! grep -q 'let construction: Construction?' "$library"; then
  patch -s -o "$work/Library.swift" "$library" < scripts/pencil/room_builder_library.patch
  library="$work/Library.swift"
fi
{
  echo 'import Foundation'
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' "$library"
  sed '/^import SwiftUI/,$d' src/ios/iOS/TabletRoomBuilder.swift
  cat <<'SWIFT'
let dir = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
defer { try? FileManager.default.removeItem(at:dir) }
func fixture() throws -> Data {
  let ids = [256,1,97,999,257,2]
  var objects = [[String:Any]](), traces = [[[String:Int]]]()
  for (i,id) in ids.enumerated() {
    objects.append(["id":id,"index":i,"name":"Test","x":4,"y":4])
    var cells = [[String:Int]]()
    for j in 0..<(i == 5 ? 15 : 16) {
      cells.append(["x":4+j%4,"y":4+j/4,"tile":0,"layer":0,"flip":0,"page":0])
    }
    traces.append(cells)
  }
  let page:[String:Any] = ["slot":0,"sheet":0,"row":0,"window":"test",
                            "colors":Array(repeating:0,count:16),"image":"AA=="]
  let use:[String:Any] = ["page":0,"tiles":[0]]
  let art:[String:Any] = ["assembly":traces,"pages":[page],"palette":0,
                          "placements":Array(repeating:[use],count:ids.count)]
  let json:[String:Any] = ["kind":"room","id":1,"variant":0,"version":String(repeating:"a",count:64),
                            "image":"AA==","objects":objects,"art":art,"slots":[],"blockset":0,"entrances":[]]
  return try JSONSerialization.data(withJSONObject:json)
}
let path = CommandLine.arguments[1]
let data = try path.isEmpty ? fixture() : Data(contentsOf:URL(fileURLWithPath:path))
let room = try JSONDecoder().decode(TabletLibraryData.self,from:data)
let key = TabletLibraryKey(kind:"room",id:room.id,variant:room.variant,version:room.version)
func openPlan() throws -> TabletConstruction { try TabletConstruction(room:room,key:key,folder:dir) }
var m = try openPlan()
let start = m.rows
let a = start.first { m.editable.contains($0.id) && $0.x > 0 }!
precondition(m.move(a.id,x:a.x-1,y:a.y))
let moved = m.rows
let copy = m.place(moved[a.id],x:a.x,y:a.y)!
precondition(copy == start.count && m.rows.dropLast() == moved[...])
precondition(start.indices.allSatisfy { $0 == a.id || start[$0] == moved[$0] })
print("room",key.id,"editable",m.editable.count,"of",start.count,"source",a.id,"x",a.x,"->",a.x-1,"copy",copy)
let pair = m.rows
m.undo(); precondition(m.rows == moved)
m.undo(); precondition(m.rows == start)
m.redo(); m.redo(); precondition(m.rows == pair)
try m.save()
var reopened = try openPlan()
precondition(reopened.rows == pair && !reopened.dirty)
if path.isEmpty {
  precondition(m.editable == [0,1,2,4])
  precondition(!m.resize(0,count:3) && !m.resize(1,count:16))
  precondition(m.resize(1,count:26) && m.rows[1].size == 0 && m.rows[1].width == 52)
  precondition(!m.move(1,x:13,y:0) && !m.move(1,x:0,y:-1))
  precondition(m.resize(2,count:15) && m.rows[2].height == 30)
  for i in [3,5] {
    precondition(!m.move(i,x:1,y:1) && !m.remove(i) && m.place(start[i],x:0,y:0) == nil)
  }
  precondition(m.remove(0) && m.rows.first?.id == 1)
  precondition(m.place(start[0],x:0,y:0) == copy+1)
  m.undo()
  precondition(m.move(2,x:0,y:1) && !m.canRedo)
  try m.save()
  precondition(reopened.remove(copy))
  do { try reopened.save(); fatalError("overwrote concurrent draft") }
  catch let err as NSError where err.domain == NSCocoaErrorDomain && err.code == NSFileWriteFileExistsError {}
  let verified = try openPlan()
  precondition(verified.rows == m.rows)
  let file = dir.appendingPathComponent(key.version+"-"+key.filename)
  let bad = TabletConstruction.Plan(key:key,original:start,rows:Array(start.reversed()))
  try JSONEncoder().encode(bad).write(to:file)
  do { _ = try openPlan(); fatalError("accepted reordered stream") }
  catch let err as NSError where err.domain == NSCocoaErrorDomain && err.code == NSFileReadCorruptFileError {}
}
if path.isEmpty {
  func native(_ id:Int, _ profile:String = "project_wall_kit", _ wrong:Bool = false) throws -> TabletConstruction {
    var json = try JSONSerialization.jsonObject(with:data) as! [String:Any]
    var objects = json["objects"] as! [[String:Any]]
    let kinds = id == 10 ? [256,1,247,999,49,2] : [999,256,1,247,49,2]
    var records = [[String:Any]]()
    for (i,kind) in kinds.enumerated() {
      objects[i]["id"] = kind
      var r:[String:Any] = ["kind":kind,"index":i,"size":kind == 1 ? 2 : 0,"layer":i < (id == 10 ? 1 : 2) ? 0 : 1,
                             "x":4,"y":4,"options":0,"both":false,"valid":true,"source":"vanilla_object_catalog"]
      if kind == 247 {
        r["expanded"] = 2; r["flags"] = 0; r["slug"] = "kalyxo.paired_arch"
        r["parameter"] = "upper"; r["source"] = "expanded_object_catalog"
      }
      if kind == 49 { r["size"] = 13 }
      if kind == 1 && wrong { r["size"] = 3 }
      if kind == 256 && wrong { r["interaction"] = "Script" }
      records.append(r)
    }
    let catalog:[[String:Any]] = [
      ["family":"expanded","name":"Arch","slug":"kalyxo.paired_arch","id":2,"compiled":true,
       "oriented":true,"passive":!wrong,"width":4,"height":4],
      ["family":"custom","name":"wall_sword_house","id":49,"param":13,"width":wrong ? 2 : 4,"height":4]]
    json["objects"] = objects
    json["id"] = id
    json["construction"] = ["rows":records,"catalog":catalog,"profile":profile,"kit":2] as [String:Any]
    let d = try JSONDecoder().decode(TabletLibraryData.self,from:JSONSerialization.data(withJSONObject:json))
    return try TabletConstruction(room:d,key:TabletLibraryKey(kind:"room",id:id,variant:0,version:d.version),folder:dir)
  }
  var donor = try native(10)
  precondition(donor.editable == [0,1,2,4])
  precondition(donor.move(1,x:8,y:6) && donor.resize(1,count:4))
  precondition(donor.shift([0,1,2],dx:1,dy:2))
  let stamp = try donor.copy([0,1,2])
  var target = try native(11)
  let shelf = try target.stamps()
  precondition(shelf.first?.id == stamp.id)
  let old = target.rows
  precondition(target.paste(stamp,x:62,y:0) == nil && target.rows == old)
  let pasted = target.paste(shelf[0],x:12,y:10)!
  precondition(pasted == [6,7,8] && Array(target.rows.prefix(old.count)) == old)
  precondition(target.rows.suffix(3).map(\.source) == [1,2,3])
  precondition(target.rows[7].size == 4 && target.rows[7].x == 16 && target.rows[7].y == 12)
  precondition(target.stream.map(\.id) == [0,1,6,2,3,4,5,7,8])
  precondition(!target.resize(4,count:2))
  target.undo(); precondition(target.rows == old)
  target.redo(); try target.save()
  let readback = try native(11)
  precondition(readback.rows == target.rows && readback.manifest?.rows[3].expanded == 2)
  var other = try native(12,"other")
  precondition(other.paste(stamp,x:0,y:0) == nil)
  let unsafe = try native(13,"project_wall_kit",true)
  precondition(unsafe.editable.isEmpty)
  print("Synthetic rooms 10 -> 11, 3 parts, 2 stream layers, source remap, shelf reload, undo, redo and reopen passed")
}
print("construction checks passed")
SWIFT
} | quiet-build -- xcrun swift - "${1:-}"
