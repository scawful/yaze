#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
lib=src/ios/iOS/TabletProjectLibrary.swift
builder=src/ios/iOS/TabletRoomBuilder.swift
for name in builder shapes; do
  marker='let construction: Construction?'
  if [ "$name" = shapes ]; then marker='let shapeCheck: ShapeCheck?'; fi
  if ! grep -q "$marker" "$lib"; then
    patch -s -o "$work/$name.swift" "$lib" < "scripts/pencil/room_${name}_library.patch"
    lib="$work/$name.swift"
  fi
done
if [ "${1:-}" = --typecheck ]; then
  if ! grep -q 'TabletRoomShapes(' "$builder"; then
    patch -s -o "$work/Menu.swift" "$builder" < scripts/pencil/room_shapes_menu.patch
    builder="$work/Menu.swift"
  fi
  {
    sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' "$lib"
    sed '/^private struct StudioRoom {/,$d' src/ios/iOS/TabletObjectStudio.swift
    cat "$builder" src/ios/iOS/TabletRoomShapes.swift
  } | quiet-build -- xcrun swiftc -typecheck -sdk "$(xcrun --sdk iphoneos --show-sdk-path)" -target arm64-apple-ios17.0 -
  exit
fi
{
  echo 'import Foundation'
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' "$lib"
  sed '/^import SwiftUI/,$d' "$builder"
  sed '/^import SwiftUI/,$d' src/ios/iOS/TabletRoomShapes.swift
  cat <<'SWIFT'
typealias P = RoomShape.Point
let nw = RoomShape.drag(.diagonal,from:P(2,10),to:P(8,4),list:0)!
precondition(nw.pieces.map(\.kind) == [13,97,160])
precondition(nw.pieces.map(\.size) == [1,6,2])
precondition(nw.pieces.map(\.tiles.count) == [35,48,21])
precondition(nw.pieces.map(\.anchor) == [P(2,10),P(2,11),P(2,4)])
for d in 0...3 {
  for length in 6...20 {
    let p = RoomShape.diagonal(P(24,30),d,length)
    precondition(p.count == 3 && p[0].tiles.count == length*5)
    precondition(p[2].tiles.count == length*(length-1)/2)
  }
}
precondition(RoomShape.diagonal(P(2,26),0,21).isEmpty)
precondition(RoomShape.drag(.diagonal,from:P(2,2),to:P(10,0),list:0) == nil)
precondition(RoomShape.drag(.run,from:P(6,10),to:P(58,10),list:0)?.pieces.first?.size == 0)
precondition(RoomShape.drag(.run,from:P(0,0),to:P(8,0),list:0) == nil)
let pit = RoomShape.drag(.pit,from:P(12,12),to:P(23,19),list:1)!
precondition(pit.pieces.map(\.size) == [9,9,9,5,5] && pit.tiles.count == 96)
for tool in [RoomShape.Tool.turn,.corner] {
  let turn = RoomShape.drag(tool,from:P(12,12),to:P(18,20),list:2)!
  precondition(turn.pieces.count == (tool == .turn ? 5 : 3))
}
let version = String(repeating:"a",count:64)
func fixture(_ change:String = "",id:Int = 8) throws -> TabletLibraryData {
  var objects = [[String:Any]](), records = [[String:Any]](), traces = [[[String:Int]]]()
  let parts = [nw.pieces[0],nw.pieces[2],nw.pieces[1]]
  for i in 0..<3 {
    if (change == "missing" && i == 2) || (change == "bare" && i == 1) { continue }
    let p = parts[change == "early" ? 2-i : i]
    let dx = change == "offset" && i == 1 ? 1 : 0
    let index = objects.count
    objects.append(["index":index,"id":p.kind,"name":"fixture","x":p.anchor.x+dx,"y":p.anchor.y])
    records.append(["kind":p.kind,"size":p.size,"index":index,"x":p.anchor.x+dx,"y":p.anchor.y,
      "layer":change == "list" && i == 2 ? 2 : 0,"both":false,"options":0,"valid":true,"source":"vanilla_object_catalog"])
    var trace = p.tiles.map { ["x":$0.x+dx,"y":$0.y,"layer":0,"page":0,"tile":0,"flip":0] }
    if change == "hole" && i == 1 { trace.removeLast() }
    traces.append(trace)
  }
  var words = Data(repeating:0,count:16384)
  words[4*(12*64+12)+3] = 32
  var data: [String:Any] = ["kind":"room","version":version,"id":id,"variant":0,
    "image":"AA==","slots":[],"entrances":[],"blockset":0,"objects":objects,"incomplete":false,
    "doorRows":[["index":0,"direction":"North","type":1,"position":1,"x":40,"y":4,"name":"Door"]],
    "construction":["rows":records,"catalog":[],"profile":"vanilla"] as [String:Any],
    "art":["assembly":traces,"finalWords":words.base64EncodedString(),"pages":[],"palette":0,"placements":[]] as [String:Any]]
  if change != "noCheck" { data["shapeCheck"] = ["room":id,"capacity":336,"layout":2,"issues":[]] as [String:Any] }
  return try JSONDecoder().decode(TabletLibraryData.self,from:JSONSerialization.data(withJSONObject:data))
}
let sample = try fixture()
precondition(nw.donor(in:sample)?.native == true)
for bad in ["missing","bare","hole","offset","early","list"] {
  let broken = try fixture(bad)
  precondition(nw.donor(in:broken) == nil,bad)
}
func review(_ room:TabletLibraryData) -> ShapeReview {
  ShapeReview(room:room,key:TabletLibraryKey(kind:"room",id:room.id,variant:room.variant,version:version),placements:[])
}
let checks = review(sample)
precondition(checks.high[1].contains(P(12,12)) && !checks.high[0].contains(P(12,12)))
var proposals = ShapeProposals()
precondition(!proposals.keep(nw,review:checks))
let door = RoomShape.drag(.pit,from:P(40,4),to:P(47,11),list:0)!
precondition(!proposals.keep(door,review:checks))
let group = RoomShape.drag(.diagonal,from:P(25,25),to:P(31,19),list:0)!
precondition(proposals.keep(group,review:checks) && !proposals.keep(group,review:checks))
proposals.undo(); precondition(proposals.groups.isEmpty)
proposals.redo(); precondition(proposals.groups[0].pieces.count == 3)
let expanded = try fixture(id:335), missing = try fixture("noCheck",id:335)
precondition(review(expanded).validLayout && !review(missing).validLayout)
print("Shapes, native geometry, complete and negative donor comparisons, door guard, priority, OOSR and grouped undo passed")
if CommandLine.arguments[1] != "" {
  let raw = try Data(contentsOf:URL(fileURLWithPath:CommandLine.arguments[1]))
  let room = try JSONDecoder().decode(TabletLibraryData.self,from:raw)
  let anchors = [P(2,10),P(2,19),P(23,4),P(23,25)]
  for direction in 0...3 {
    let guide = RoomShape(tool:.diagonal,list:0,pieces:RoomShape.diagonal(anchors[direction],direction,7))
    guard let match = guide.donor(in:room) else {
      fatalError("No complete reference for orientation \(direction)")
    }
    print("Read-only diagonal donor",room.id,direction,match.indices,"native metadata",match.native)
  }
}
SWIFT
} | quiet-build -- xcrun swift - "${1:-}"
