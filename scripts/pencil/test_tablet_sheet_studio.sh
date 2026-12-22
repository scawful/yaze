#!/bin/bash
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/src/ios/iOS"
cp src/ios/iOS/Tablet{ProjectLibrary,ObjectStudio}.swift "$tmp/src/ios/iOS/"
if ! grep -q 'func editSheet(' src/ios/iOS/TabletObjectStudio.swift; then
  patch -s -d "$tmp" -p1 < scripts/pencil/ipad-graphics-1221.patch
fi
if ! grep -q 'let clearance, owner:' src/ios/iOS/TabletProjectLibrary.swift; then
  patch -s -d "$tmp" -p1 < scripts/pencil/ipad-graphics-mobile-1221.patch
fi
{
  echo 'import Foundation; import CryptoKit'
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' "$tmp/src/ios/iOS/TabletProjectLibrary.swift"
  sed -n '/^struct TabletPainting {/,/^}/p' "$tmp/src/ios/iOS/TabletObjectStudio.swift"
  sed '/^import SwiftUI/d; /^\/\/ MARK: - Sheet view/,$d' src/ios/iOS/TabletSheetStudio.swift
  cat <<'SWIFT'
let root = URL(fileURLWithPath: CommandLine.arguments[1])
for status in ["trusted","reserved","ambiguous"] {
  let bytes = try Data(contentsOf: root.appendingPathComponent(status+".json"))
  let directPacket = try JSONDecoder().decode(TabletLibraryData.self,from:bytes)
  var session = try TabletPainting(sheet:directPacket,folder:root)
  let before = session.pixels
  let cell = SheetRect(1,0,1,0)!
  do {
    try session.editSheet(page:0,selection:cell,clip:SheetClip(ink:4,filling:cell),transparent:false)
    precondition(status == "trusted" && session.pixels != before)
    try session.save()
    let cold = try TabletPainting(sheet:directPacket,folder:root)
    precondition(cold.pixels == session.pixels)
  } catch is SheetFailure {
    precondition(status != "trusted" && session.pixels == before)
  }
}
print("Mac policy packets → Swift draft: permitted save/reopen, reserved and ambiguous unchanged.")
let version = String(repeating:"a",count:64)
let key = TabletLibraryKey(kind:"room",id:86,variant:121,version:version)
var base = Data(repeating:6,count:4096)
base[0]=1; base[1]=0; base[128]=2; base[129]=3
func load(_ reserved:Bool? = false, conflict:Bool = false, window:String = "Global", stalePolicy: Bool = false) throws -> TabletPainting {
  let sheets = [base,Data(repeating:4,count:4096)].map { data -> [String:Any] in
    let hash=SHA256.hash(data:data).map {String(format:"%02x",$0)}.joined()
    return ["indices":data.base64EncodedString(),"fingerprint":hash,"limit":7]
  }
  func page(_ sheet:Int, _ row:Int, _ backing:Int) -> [String:Any] {
    var result:[String:Any]=["slot":2,"sheet":sheet,"row":row,"window":window,"upper":[0],
      "colors":Array(0...15),"image":"AQ==","backing":backing]
    result["reserved"]=reserved
    result["owner"]="Shared sheet"
    let fingerprint = sheets[backing]["fingerprint"] as! String
    result["clearance"]=stalePolicy ? "old" : "\(version)/\(window)/\(sheet)/\(fingerprint)"
    return result
  }
  let pages=[page(19,2,0),page(19,3,0),page(conflict ? 19 : 20,4,1)]
  let cell=["x":0,"y":0,"tile":0,"flip":3,"page":0,"layer":0]
  let obj:[String:Any]=["id":50,"index":0,"name":"repeat","x":0,"y":0]
  let art:[String:Any]=["palette":3,"pages":pages,"placements":[[["page":0,"tiles":[0]]]],"sheets":sheets,"assembly":[[cell]]]
  let data:[String:Any]=["kind":"room","version":version,"id":86,"variant":121,"image":"AQ==",
    "entrances":[121],"slots":[19,20],"objects":[obj],"blockset":3,"art":art]
  let packet=try JSONDecoder().decode(TabletLibraryData.self,from:JSONSerialization.data(withJSONObject:data))
  return try TabletPainting(data:packet,key:key,object:packet.objects![0],folder:root)
}
var model=try load()
let stale=try load()
let source=SheetRect(1,1,0,0)!
let destination=SheetRect(126,30,126,30)!
let sheet=model.bindings[0].key
let clip=SheetClip(source,in:model.pixels[sheet]!)
try model.editSheet(page:1,selection:destination,clip:clip,transparent:true)
var expected=model.original
expected[sheet]![3966]=1; expected[sheet]![4094]=2; expected[sheet]![4095]=3
precondition(model.pixels==expected && model.dirty)
model.undo()
precondition(model.pixels==model.original && !model.canUndo)
model.redo()
try model.save()
var reopened=try load()
precondition(reopened.pixels==expected && !reopened.dirty)
print("2x2 transparent paste, undo, redo, draft save and reopen passed. All 8192 indices checked.")
precondition(clip.flipped(horizontal:true).bytes == [0,1,3,2])
precondition(clip.flipped(horizontal:false).bytes == [2,3,1,0])
try reopened.editSheet(page:0,selection:destination,clip:clip,transparent:false)
precondition(reopened.pixels[sheet]![3967]==0)
reopened.undo()
precondition(!reopened.dirty)
func denied(_ initial:TabletPainting, _ rect:SheetRect=destination, _ stamp:SheetClip=clip) {
  var value=initial
  do { try value.editSheet(page:0,selection:rect,clip:stamp,transparent:false); fatalError() }
  catch is SheetFailure { precondition(value.pixels==initial.pixels && !value.canUndo) }
  catch { fatalError() }
}
denied(try load(true))
denied(try load(nil))
denied(try load(conflict:true))
denied(try load(window:"Dungeon"))
denied(try load(),SheetRect(127,31,127,31)!)
denied(try load(),destination,SheetClip(ink:8,filling:destination))
var second=stale
try second.editSheet(page:0,selection:source,clip:clip.flipped(horizontal:true),transparent:false)
do { try second.save(); fatalError() } catch CocoaError.fileWriteFileExists { precondition(second.dirty) }
print("Flips, opaque paste, reserved and unknown policy, duplicate source conflict, wrong window, edge, depth and stale save passed.")
denied(try load(stalePolicy:true))
let selected = try TabletSelectedSheet(model:reopened,page:0)
precondition(selected.indices == expected[sheet] && selected.writable)
let copies = root.appendingPathComponent("copies.json")
try clip.copy(to:copies)
let read = try SheetClip.readClipboard(copies)
precondition(read.bytes == clip.bytes && read.width == 2)
var scratch = try SheetStudy(.scratch,source:selected,folder:root)
var a = try SheetStudy(.a,source:selected,folder:root)
var b = try SheetStudy(.b,source:selected,folder:root)
precondition(!scratch.hasSaved && !a.hasSaved && !b.hasSaved)
precondition(scratch.raster.allSatisfy({ $0 == 0 }) && a.raster == selected.indices)
let studyPixels = try read.pasted(into:scratch.raster,at:destination,limit:7,transparent:true)
try scratch.replace(studyPixels,limit:7)
precondition(scratch.dirty && !scratch.hasSaved)
try scratch.save()
precondition(scratch.hasSaved && !scratch.dirty)
try a.replace(studyPixels,limit:7)
a.undo()
precondition(a.raster == b.raster && a.canRedo)
a.redo()
try a.save()
try b.save()
let restored = try [SheetStudy.Kind.scratch,.a,.b].map { try SheetStudy($0,source:selected,folder:root).raster }
precondition(restored == [studyPixels,studyPixels,selected.indices] && reopened.pixels == expected)
let raw = base.base64EncodedString()
let hash=SHA256.hash(data:base).map {String(format:"%02x",$0)}.joined()
func packet(_ window:String, _ variant:Int, _ sheet:Int) throws -> TabletLibraryData {
  let page:[String:Any]=["slot":0,"sheet":sheet,"row":0,"window":window,"upper":[Int](),
    "colors":Array(0...15),"image":"","backing":0,"reserved":false,"owner":"Shared sheet",
    "clearance":"\(version)/\(window)/\(sheet)/\(hash)"]
  let art:[String:Any]=["palette":0,"pages":[page],"placements":[],"sheets":[["indices":raw,"limit":7,"fingerprint":hash]]]
  let data:[String:Any]=["kind":"sheet","id":sheet,"version":version,"variant":variant,"sheetDigest":hash,
    "window":window == "Global" ? "global" : window.lowercased(),"image":"AQ==","art":art]
  return try JSONDecoder().decode(TabletLibraryData.self,from:JSONSerialization.data(withJSONObject:data))
}
let direct=try TabletPainting(sheet:packet("Global",0,19),folder:root)
precondition(direct.pixels[sheet] == expected[sheet])
let minish=try TabletSelectedSheet(packet:packet("Minish",4,224))
let dungeon=try TabletSelectedSheet(packet:packet("Dungeon",3,224))
precondition(minish.key != dungeon.key && minish.writable && dungeon.writable)
let isolated=try SheetStudy(.a,source:minish,folder:root)
precondition(isolated.raster == base)
precondition(!minish.matches(revision:version,window:"Dungeon",sheet:224,fingerprint:hash))
var overlay=try SheetStudy(.a,source:selected,folder:root,context:"relocated-5-148-weather-background")
try overlay.replace(studyPixels,limit:7)
try overlay.save()
for key in ["relocated-5-148-weather","legacy-5-148-normal","playable-148","minish-192-192-normal"] {
  let untouched=try SheetStudy(.a,source:selected,folder:root,context:key)
  precondition(untouched.raster == selected.indices)
}
print("Scoped clearance, direct shared draft, Minish identity, clipboard and independent scratch/A/B reopen passed.")
SWIFT
} > "$tmp/main.swift"
xcrun swiftc -j 1 "$tmp/main.swift" -o "$tmp/check"
python3 -B - "$tmp" <<'FIXTURES'
import hashlib, json, sys
from pathlib import Path
sys.path.insert(0, "scripts/pencil")
from test_tablet_sheet_policy import PolicyTest
case = PolicyTest("test_trusted_and_reserved")
case.setUp()
try:
    for status in ["trusted", "reserved", "ambiguous"]:
        if status == "reserved":
            case.row["reserved"] = "reserved"
        if status == "ambiguous":
            case.row.pop("reserved")
            case.report["sheets"].append(dict(case.row))
        case.check(status == "trusted")
        packet = dict(kind="sheet", id=19, variant=0, image="AQ==", window="global", art=case.art,
                      sheetDigest=hashlib.sha256(case.pixels).hexdigest(),
                      version=hashlib.sha256(case.project+case.rom).hexdigest())
        (Path(sys.argv[1]) / (status + ".json")).write_text(json.dumps(packet))
finally:
    case.doCleanups()
FIXTURES
"$tmp/check" "$tmp"
