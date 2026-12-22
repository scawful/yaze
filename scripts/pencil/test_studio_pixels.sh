#!/bin/bash
# Exercise the same native models as the SwiftUI canvases, without a project or desktop.
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
PYTHONPATH=scripts/pencil python3 -B - "$tmp" <<'PY'
from pathlib import Path
import sys
from studio_ui_fixture import make_project, VERSION
import os, json
make_project(Path(sys.argv[1]))
if os.environ.get("YAZE_STUDIO_TEST_CODE"):
    from tablet_sprite_studio import directory
    rows = directory(Path(os.environ["YAZE_STUDIO_TEST_CODE"]))
    assert any(r["drawing"] for r in rows)
    data = dict(kind="sprites", version=VERSION, id=0, variant=0, directory=rows)
    (Path(sys.argv[1]) / "roster.json").write_text(json.dumps(data))
PY
{
  echo 'import Foundation; import CryptoKit'
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift
  sed -n '/^struct TabletPainting {/,/^}/p' src/ios/iOS/TabletObjectStudio.swift
  sed '/^import SwiftUI/d; /^\/\/ MARK: - Sheet view/,$d' src/ios/iOS/TabletSheetStudio.swift
  cat src/ios/iOS/{StudioCanvas,StudioPixels,TabletSpriteStudio,StudioSpriteArt}.swift
  cat <<'SWIFT'
let folder = URL(fileURLWithPath:CommandLine.arguments[1])
let decoder = JSONDecoder()
let version = String(repeating:"b",count:64)
let library = folder.appendingPathComponent("Yaze/Overworld/\(String(repeating:"a",count:64))/Library/\(version)")
func data(_ file: String) throws -> Data {
  try Data(contentsOf:library.appendingPathComponent(file+".json"))
}
func packet(_ file: String) throws -> SpriteStudioPacket {
  try decoder.decode(SpriteStudioPacket.self,from:data(file))
}
let doc = CGSize(width:128,height:32)
var camera = StudioCamera()
for viewport in [CGSize(width:320,height:580),CGSize(width:740,height:268),CGSize(width:1024,height:688)] {
  for zoom in [1,2,3,4,8,16,32] {
    camera.scale(by:CGFloat(zoom)/camera.zoom)
    let proj = camera.project(viewport,doc)
    for n in 0..<4096 {
      let p = CGPoint(x:CGFloat(n%128)+0.5,y:CGFloat(n/128)+0.5)
      let touch = CGPoint(x:p.x*proj.step+proj.origin.x,y:p.y*proj.step+proj.origin.y)
      let mapped = proj.point(touch)
      precondition(abs(mapped.x-p.x)<0.001 && abs(mapped.y-p.y)<0.001)
    }
    let mid = CGPoint(x:viewport.width/2,y:viewport.height/2)
    let after = camera.moved(in:proj,from:mid,to:mid,factor:1.4).project(viewport,doc)
    precondition(abs(after.point(mid).x-64)<0.001)
    let edge = camera.moved(in:proj,from:mid,to:CGPoint(x:50000,y:50000),factor:5).project(viewport,doc)
    precondition(!edge.visible.isEmpty && edge.origin.x >= 0)
  }
}
print("86,016 sheet point round trips, pinch anchors, zoom limits and pan clamping passed")
do {
  var ink = Data(repeating:0,count:8192)
  precondition(StudioPixelMap.portrait(ink).width == 128)
  ink[254] = 2
  ink[8191] = 1
  let cropped = StudioPixelMap.portrait(ink)
  precondition(cropped.width == 2 && cropped.height == 63)
  precondition(cropped.offsets?.first == 254 && cropped.offsets?.last == 8191)
}
let map = StudioPixelMap(width:8,height:8)
let zero = Data(repeating:0,count:64)
func paint(_ tool:StudioPixelTool, _ bytes:Data=zero, _ width:Int=1, _ ink:UInt8=3) -> StudioStroke {
  StudioStroke(map:map,bytes:bytes,tool:tool,ink:ink,limit:7,diameter:width,at:.zero)!
}
var drag = paint(.brush)
drag.move(to:CGPoint(x:7,y:7))
precondition(drag.bytes.enumerated().allSatisfy { $0.element == ($0.offset%9 == 0 ? 3 : 0) })
precondition(drag.original == zero)
var line = paint(.line)
line.move(to:CGPoint(x:0,y:7))
line.move(to:CGPoint(x:7,y:0))
precondition(line.bytes == Data(repeating:3,count:8)+Data(repeating:0,count:56))
var pen = paint(.brush)
pen.move(to:CGPoint(x:-1,y:4))
pen.move(to:CGPoint(x:7,y:0))
precondition(pen.bytes.filter { $0 != 0 }.count == 2)
precondition(paint(.erase,line.bytes).bytes[0] == 0 && paint(.brush,zero,4).bytes.filter{$0 != 0}.count == 9)
var barrier = zero
for row in 0..<8 { barrier[row*8+3]=2 }
let flood = paint(.bucket,barrier)
precondition(flood.bytes.filter { $0 == 3 }.count == 24 && flood.bytes[63] == 0)
let masked = StudioPixelMap(width:4,height:1,offsets:[3,3,-1,7])
let filled = StudioStroke(map:masked,bytes:zero,tool:.bucket,ink:4,limit:7,diameter:1,at:.zero)!
precondition(filled.bytes[3] == 4 && filled.bytes[7] == 0 && filled.bytes[0] == 0)
precondition(StudioStroke(map:masked,bytes:zero,tool:.brush,ink:8,limit:7,diameter:1,at:.zero) == nil)
precondition(StudioStroke(map:masked,bytes:zero,tool:.brush,ink:1,limit:7,diameter:1,at:CGPoint(x:2,y:0)) == nil)
let crops = [SheetRect(2,3,17,26)!, SheetRect(104,8,127,31)!, SheetRect(58,3,93,25)!]
for rect in crops {
  let custom = StudioFrameGrid.fromSelection(rect)!
  let start = rect.y*128 + rect.x
  let focus = custom.frame(containing:start)!
  precondition(custom.map(focus)!.offsets!.first == start)
  let all = (0..<custom.count).flatMap { custom.map($0)!.offsets! }
  precondition(Set(all).count == all.count && all.min()! >= 0 && all.max()! < 4096)
  for n in 0..<custom.count {
    precondition(custom.map(n)!.offsets!.allSatisfy { custom.frame(containing:$0) == n })
  }
  for i in Set(0..<4096).subtracting(all) { precondition(custom.frame(containing:i) == nil) }
  var loop = StudioPlayback(playing:true,onion:true,fps:12)
  loop.use(custom,at:start)
  loop.loop = 1...custom.count-1
  precondition(loop.frame == focus && !loop.playing)
  var other = StudioPlayback()
  let saved = try decoder.decode(StudioPlayback.Preview.self,from:JSONEncoder().encode(loop.preview))
  other.restore(saved,at:start)
  precondition(other.fps == 12 && other.onion && other.grid == custom && other.loop == loop.loop)
  other.restore(.init(width:0,height:8,x:0,y:0,first:2,last:1,fps:0,onion:false),at:start)
  precondition(other.fps == 12 && other.grid == custom)
}
precondition(StudioFrameGrid.fromSelection(SheetRect(0,0,1,1)!) == nil)
precondition(StudioFrameGrid.presets[2].count == 8)
for size in [8,16,32] {
  let grid = StudioFrameGrid(sourceWidth:128,sourceHeight:32,frameWidth:size,frameHeight:size)!
  let all = (0..<grid.count).flatMap { grid.map($0)!.offsets! }
  precondition(all.sorted() == Array(0..<4096) && grid.map(grid.count) == nil)
  for n in 0..<grid.count {
    precondition(grid.map(n)!.offsets!.allSatisfy { grid.frame(containing: $0) == n })
  }
  precondition(grid.frame(containing: -1) == nil && grid.frame(containing: 4096) == nil)
  var preview = StudioPlayback(frame: 0, loop: 1...3)
  let loop = preview.range(for:nil, count:grid.count)
  preview.playPause(in:loop)
  precondition(preview.playing && preview.frame == 1)
  preview.step(-1, in:loop)
  precondition(preview.frame == 3)
  preview.step(1, in:loop)
  precondition(preview.frame == 1)
}
print("Continuous strokes, clipping, eraser, line replacement, connected fill, alias holes, depth and all frame grids passed")
let directory = try packet("sprites-0-0")
precondition(directory.matches(.init(kind:"sprites",id:0,variant:0,version:version)))
let roster = folder.appendingPathComponent("roster.json")
if FileManager.default.fileExists(atPath:roster.path) {
  let packet = try decoder.decode(SpriteStudioPacket.self,from:Data(contentsOf:roster))
  precondition(packet.matches(.init(kind:"sprites",id:0,variant:0,version:version)))
  let people = packet.directory!
  let keys = people.map { $0.location(version:version) }
  precondition(Set(keys).count == people.count)
  for (entry,key) in zip(people,keys) {
    let prior = try decoder.decode(TabletLibraryKey.self,from:JSONEncoder().encode(key))
    precondition(people.first { $0.location(version:version) == prior }?.asset == entry.asset)
  }
  print("Distinct local sprite destinations",keys.count)
  let entries = people.filter { $0.drawing != nil }
  var seen = Set<String>()
  for entry in entries {
    let asset = entry.drawing!
    guard seen.insert(asset.digest).inserted else { continue }
    let m = try TabletPainting(spriteArt:asset.indices,digest:asset.digest,version:version,colors:asset.colors,folder:folder)
    let selected = try TabletSelectedSheet(model:m,page:0)
    var study = try SheetStudy(.a,source:selected,folder:folder)
    precondition(study.raster == asset.indices && !selected.writable)
    for part in 0..<asset.sheetCount {
      let prior = study.raster
      var page = asset.indices.subdata(in:part*4096..<(part+1)*4096)
      page[0] = (page[0]+1)%16
      page[4095] = (page[4095]+1)%16
      try study.replacePage(page,index:part,limit:15)
      var expected = prior
      expected.replaceSubrange(part*4096..<(part+1)*4096,with:page)
      precondition(study.raster == expected && study.raster != prior)
      study.undo()
      precondition(study.raster == prior)
      study.redo()
      precondition(study.raster == expected)
    }
    try study.save()
    let cold = try SheetStudy(.a,source:selected,folder:folder)
    precondition(cold.raster == study.raster)
  }
  print("PASS real roster \(entries.count) entries, \(seen.count) independent PNGs decoded, edited, saved and reopened as detached studies")
}
let actor = directory.directory!.first(where:{$0.sprite == 7})!
let art = try packet("spriteArt-142--1").spriteArt!
let key = SpriteStudioPacket.key(actor.pose!.frames[0][0],room:nil,row:nil,version:version)!
let source = try decoder.decode(TabletLibraryData.self,from:data("sheet-142-0"))
let pose = StudioPose(entry:actor,version:version,frame:0,clip:0,sheet:142,room:nil,override:nil,art:[key:art])!
precondition(pose.matches(source))
do {
  let first = actor.pose!.frames[0][0]
  let red = SpriteStudioPacket.Pose.Palette(sheet:142, row:0,
    colors:[0,0xff0000,2,3,4,5,6,7], source:"Test red")
  let blue = SpriteStudioPacket.Pose.Palette(sheet:142, row:6,
    colors:[0,0x0000ff,2,3,4,5,6,7], source:"Test blue")
  let reused = SpriteStudioPacket.Cell(x:8,y:0,obj:first.obj,flip:0,row:6,piece:1,sheet:142)
  let other = SpriteStudioPacket.Cell(x:16,y:0,obj:first.obj+1,flip:0,row:6,piece:2,sheet:142)
  var p = SpriteStudioPacket.Pose(label:"Two rows", frames:[[first,other],[reused],[first,reused]], clips:[])
  p.palettes = [red,blue]
  precondition(p.valid)
  let expected = art.resolved(p,cell:first,room:nil)
  precondition(expected.colors == red.colors && expected.digest == art.digest && expected.indices == art.indices)
  precondition(art.resolved(p,cell:reused,room:nil).colors == blue.colors)
  precondition(art.resolved(p,cell:first,room:54).colors == art.colors)
  let entry = SpriteStudioPacket.Entry(sprite:7,subtype:-1,name:"Moth",category:"",group:"",asset:"",
    paths:[],messages:[],pose:p)
  let multi = StudioPose(entry:entry,version:version,frame:0,clip:0,sheet:142,
    room:nil,override:nil,art:[key:art])!
  precondition(multi.palettes[0] == red.colors.map(StudioPose.rgba))
  precondition(multi.palettes[6] == blue.colors.map(StudioPose.rgba))
  precondition(multi.sheetRows(frame:0)[0] == 0 && multi.sheetRows(frame:0)[1] == 6)
  precondition(multi.sheetRows(frame:1)[0] == 6 && multi.sheetRows(frame:1)[63] == 8)
  precondition(multi.sheetRows(frame:2)[0] == 8)
  let mixed = multi.map(frame:2,bytes:art.indices)!
  precondition(mixed.offsets![0] == mixed.offsets![8] && mixed.paletteRows![0] == 0 && mixed.paletteRows![8] == 6)
  p.palettes = [red,red]
  precondition(!p.valid)
  p.palettes = [.init(sheet:142,row:6,colors:[0,1],source:"Incomplete")]
  precondition(!p.valid)
  print("PASS two OBJ rows per pose, shared tile colors, room precedence and malformed palettes")
}
precondition(StudioPose(entry:actor,version:version,frame:0,clip:0,sheet:143,room:nil,override:nil,art:[key:art]) == nil)
let frame = pose.map(frame:1,bytes:art.indices)!
precondition(frame.offsets![0] == 16 && frame.offsets![255] == 15*128+31)
var model = try TabletPainting(sheet:source,folder:folder)
let before = model.pixels
var drawing = StudioStroke(map:frame,bytes:art.indices,tool:.brush,ink:2,limit:7,diameter:1,at:.zero)!
drawing.move(to:CGPoint(x:15,y:15))
try model.replaceSheet(page:0,data:drawing.bytes)
model.undo()
precondition(model.pixels == before && model.canRedo)
model.redo()
try model.save()
let reopened = try TabletPainting(sheet:source,folder:folder)
precondition(reopened.pixels == model.pixels && !reopened.dirty && reopened.pixels != before)
let npc = directory.directory!.first(where:{$0.sprite == 48})!
let asset = npc.drawing!
precondition(asset.valid(asset:npc.asset) && !asset.valid(asset:npc.asset+"x.png"))
var pack = try TabletPainting(spriteArt:asset.indices,digest:asset.digest,version:version,colors:asset.colors,folder:folder)
do { try pack.save(); fatalError("must not enter a ROM draft") } catch SheetFailure.protectedSource {}
let selected = try TabletSelectedSheet(model:pack,page:0)
precondition(!selected.writable)
var study = try SheetStudy(.a,source:selected,folder:folder)
precondition(!study.dirty)
try study.replace(Data(repeating:15,count:4096),limit:15)
study.undo()
precondition(study.raster == asset.indices)
study.redo()
try study.save()
let copy = try SheetStudy(.a,source:selected,folder:folder)
precondition(copy.raster == study.raster && copy.raster != asset.indices && !copy.dirty)
let tall = asset.indices + Data(repeating:4,count:4096) + Data(repeating:8,count:4096)
var full = try SheetStudy(scope:"packed",source:tall,limit:15,folder:folder)
try full.replacePage(Data(repeating:7,count:4096),index:1,limit:15)
try full.replacePage(Data(repeating:9,count:4096),index:2,limit:15)
full.undo()
precondition(full.raster == asset.indices + Data(repeating:7,count:4096) + Data(repeating:8,count:4096))
full.redo()
for bad in [-1, 3, Int.max] {
  do { try full.replacePage(asset.indices,index:bad,limit:15); fatalError("out of bounds") }
  catch SheetFailure.ambiguous {}
}
try full.save()
let cold = try SheetStudy(scope:"packed",source:tall,limit:15,folder:folder)
precondition(cold.raster == asset.indices + Data(repeating:7,count:4096) + Data(repeating:9,count:4096))
var square = SheetClip(SheetRect(0,0,15,15)!,in:asset.indices)
let pixels = square.bytes
for _ in 0..<4 { square = square.rotated() }
precondition(square.bytes == pixels)
print("Verified pose to shared sheet through Save and reopen, detached NPC pack, indexed preview and four rotations passed")
SWIFT
} > "$tmp/main.swift"
xcrun swiftc "$tmp/main.swift" -o "$tmp/check"
"$tmp/check" "$tmp"
