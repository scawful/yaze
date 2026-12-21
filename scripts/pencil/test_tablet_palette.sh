#!/bin/bash
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
  echo 'import Foundation; import CryptoKit'
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift
  sed -n '/^struct TabletPainting {/,/^}/p; /^struct StudioRoom {/,/^  init?(/ { /^  init?(/!p; }; /^  func visit(_ pair:/,/^  }/p' src/ios/iOS/TabletObjectStudio.swift
  echo '}'
  if grep -q 'func editSheet(' src/ios/iOS/TabletObjectStudio.swift; then
    sed '/^import SwiftUI/d; /^\/\/ MARK: - Sheet view/,$d' src/ios/iOS/TabletSheetStudio.swift
  fi
  sed -n '/^struct TabletPalette {/,/^}/p' src/ios/iOS/TabletPaletteStudio.swift
  cat <<'SWIFT'
let root = URL(fileURLWithPath:CommandLine.arguments[1])
func check(_ bytes:Data, synthetic:Bool) throws {
  let room = try JSONDecoder().decode(TabletLibraryData.self,from:bytes)
  let key = TabletLibraryKey(kind:"room",id:room.id,variant:room.variant,version:room.version)
  func paint(_ i:Int) throws -> TabletPainting {
    try TabletPainting(data:room,key:key,object:room.objects![i],folder:root)
  }
  func load() throws -> TabletPalette {
    let index = room.art!.assembly!.firstIndex { !$0.isEmpty }!
    return try TabletPalette(room:room,painting:paint(index),folder:root)
  }
  var m = try load(), stale = m
  let before = m.source.rows
  let pixels = m.painting.pixels
  let slot = synthetic ? TabletPalette.Slot(row:2,ink:9) : m.uses.max {
    ($0.value.count,$0.key.row,$0.key.ink) < ($1.value.count,$1.key.row,$1.key.ink)
  }!.key
  let ids = m.uses[slot]!
  precondition(ids.count >= 2)
  let word = before[slot.row]![slot.ink] ^ 32767
  var expected = before
  expected[slot.row]![slot.ink] = word
  try m.change(.init(row:slot.row,ink:0),to:word,in:0)
  precondition(!m.canUndo)
  try m.change(slot,to:word,in:0)
  precondition(m.rows(0)==expected && m.rows(1)==before && m.painting.pixels==pixels)
  do { try stale.change(slot,to:word,in:1); fatalError() } catch CocoaError.fileWriteFileExists {}
  var changed = 0
  for i in ids.sorted().prefix(12) {
    let p = try paint(i)
    if p.raster() != p.raster(rows:m.rows(0)) { changed += 1 }
  }
  precondition(changed >= 2)
  if synthetic {
    precondition(ids == [0,1] && m.uses[.init(row:2,ink:1)] == nil)
    let p = m.painting
    let layer = StudioRoom.Layer(cell:p.cells[0],key:p.bindings[0].key,colors:Array(0...7),high:false)
    let pairs = [0,1].map { StudioRoom.Pair(upper:layer,lower:nil,index:$0) }
    let scene = StudioRoom(original:Array(repeating:0,count:512*512),mode:0,pairs:pairs)
    let result = m.roomPixels(scene,rows:m.rows(0))
    precondition(result[0]==TabletPainting.rgba(word) && result[8]==result[0] && result[1]==TabletPainting.rgba(0))
  }
  try m.undo()
  let undone = try load()
  precondition(undone.rows(0)==before)
  try m.redo()
  let opened = try load()
  precondition(opened.rows(0)==expected && opened.rows(1)==before && opened.painting.pixels==pixels)
  if synthetic {
    var alternate = opened
    try alternate.change(slot,to:42,in:1)
    let both = try load()
    precondition(both.rows(0)==expected && both.rows(1)[2]?[9]==42)
    precondition(both.source.header==8 && both.source.resolved==3)
    var packet = try JSONSerialization.jsonObject(with:bytes) as! [String:Any]
    packet["palette"] = 9
    let changedRoom = try JSONDecoder().decode(TabletLibraryData.self,from:JSONSerialization.data(withJSONObject:packet))
    do {
      _ = try TabletPalette(room:changedRoom,painting:opened.painting,folder:root)
      fatalError("header mismatch")
    } catch CocoaError.fileReadCorruptFile {}
  }
  print("row",slot.row,"ink",slot.ink,"changed placements",changed,"of",ids.count,"undo + reopen OK")
}
var raw = Data(repeating:0,count:4096)
raw[0] = 1
let hash = SHA256.hash(data:raw).map { String(format:"%02x",$0) }.joined()
let sheet:[String:Any] = ["indices":raw.base64EncodedString(),"fingerprint":hash,"limit":7]
var colors = Array(0...15)
colors[10] = colors[9]
let pages:[[String:Any]] = [2,3].map { ["slot":$0,"sheet":19,"row":$0,"window":"Global","upper":[0],"colors":colors,"image":"AQ==","backing":0] }
let objects:[[String:Any]] = (0..<3).map { ["id":50,"index":$0,"name":"test","x":$0,"y":0] }
let cells = (0..<3).map { [["x":$0,"y":0,"tile":0,"flip":0,"page":$0/2,"layer":0]] }
let placements:[[ [String:Any] ]] = (0..<3).map { [["page":$0/2,"tiles":[0]]] }
let art:[String:Any] = ["palette":3,"pages":pages,"placements":placements,"sheets":[sheet],"assembly":cells]
let packet:[String:Any] = ["kind":"room","version":String(repeating:"a",count:64),"id":86,"variant":121,"image":"AQ==","entrances":[121],"slots":[19],"blockset":3,"objects":objects,"palette":8,"art":art]
precondition(TabletPalette.word(1,0.5,0)==543)
try check(JSONSerialization.data(withJSONObject:packet),synthetic:true)
for path in CommandLine.arguments.dropFirst(2) { try check(Data(contentsOf:URL(fileURLWithPath:path)),synthetic:false) }
SWIFT
} > "$tmp/main.swift"
xcrun swiftc -j 1 -Onone "$tmp/main.swift" -o "$tmp/check"
"$tmp/check" "$tmp" "$@"
