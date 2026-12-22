#!/bin/bash
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
  echo 'import Foundation; import CryptoKit'
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift
  sed -n '/^struct TabletPainting {/,/^}/p' src/ios/iOS/TabletObjectStudio.swift
  sed '/^import SwiftUI/d; /^\/\/ MARK: - Sheet view/,$d' src/ios/iOS/TabletSheetStudio.swift
  cat <<'SWIFT'
let root=URL(fileURLWithPath:CommandLine.arguments[1])
let base=Data(repeating:0,count:4096)
let hash=SHA256.hash(data:base).map {String(format:"%02x",$0)}.joined()
let sheet:[String:Any]=["indices":base.base64EncodedString(),"fingerprint":hash,"limit":7]
let page:[String:Any]=["slot":2,"sheet":19,"row":2,"window":"Global","upper":[0],"colors":Array(0...15),"image":"AQ==","backing":0]
let cells=(0...3).map { ["x":$0,"y":0,"tile":0,"flip":$0,"page":0,"layer":0] }
let version=String(repeating:"a",count:64)
let obj:[String:Any]=["id":50,"index":0,"name":"repeat","x":0,"y":0]
let art:[String:Any]=["palette":3,"pages":[page],"placements":[[["page":0,"tiles":[0]]]],"sheets":[sheet],"assembly":[cells]]
let data:[String:Any]=["kind":"room","version":version,"id":86,"variant":121,"image":"AQ==","entrances":[121],"slots":[19],"objects":[obj],"blockset":3,"art":art]
let packet=try JSONDecoder().decode(TabletLibraryData.self,from:JSONSerialization.data(withJSONObject:data))
let key=TabletLibraryKey(kind:"room",id:86,variant:121,version:version)
func load() throws -> TabletPainting {
  try TabletPainting(data:packet,key:key,object:packet.objects![0],folder:root)
}
var m=try load(), stale=try load()
let points=[(1,2),(14,2),(17,5),(30,5)]
for (x,y) in points { precondition(m.hit(x,y)?.offset == 257) }
m.draw(0,0,ink:2);m.breakStroke();m.draw(31,6,ink:2);m.cancelStroke()
precondition(!m.dirty && !m.canUndo && m.pixels == m.original)
m.draw(30,5,ink:3);m.endStroke()
for (x,y) in points { precondition(m.raster()[y*32+x]==TabletPainting.rgba(11)) }
precondition(m.raster().filter{$0 != 0}.count==4)
m.undo();precondition(!m.dirty);m.redo();precondition(m.dirty)
try m.save()
let reopened=try load()
precondition(reopened.raster()==m.raster() && !reopened.dirty)
do {try stale.save(); fatalError("stale write")} catch CocoaError.fileWriteFileExists {}
m.draw(1,2,ink:0);m.endStroke();try m.save()
let erased=try load()
precondition(erased.raster().allSatisfy{$0==0})
print("Flips, repeated writes, top palette half, undo, redo, erase, stale save and reopen passed")
if CommandLine.arguments.count>2 {
 let dir=URL(fileURLWithPath:CommandLine.arguments[2])
 for path in try FileManager.default.contentsOfDirectory(at:dir,includingPropertiesForKeys:nil) where path.lastPathComponent.hasPrefix("packet-") {
  let room=try JSONDecoder().decode(TabletLibraryData.self,from:Data(contentsOf:path))
  let key=TabletLibraryKey(kind:"room",id:room.id,variant:room.variant,version:room.version)
  var count=0
  for object in room.objects! where !room.art!.assembly![object.index].isEmpty {
    let model=try TabletPainting(data:room,key:key,object:object,folder:root)
    precondition(model.raster().count==model.width*model.height)
    count += 1
  }
  print(path.lastPathComponent,count)
 }
}
SWIFT
} > "$tmp/main.swift"
xcrun swiftc -O "$tmp/main.swift" -o "$tmp/check"
"$tmp/check" "$tmp" "$@"
