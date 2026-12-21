#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
  echo 'import Foundation; import CryptoKit'
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift
  sed -n '/^struct TabletPainting {/,/^}/p' src/ios/iOS/TabletObjectStudio.swift
  if grep -q 'func editSheet(' src/ios/iOS/TabletObjectStudio.swift; then
    sed '/^import SwiftUI/d; /^\/\/ MARK: - Sheet view/,$d' src/ios/iOS/TabletSheetStudio.swift
  fi
  sed '/^import /d; /^\/\/ MARK: - Catalog/,$d' src/ios/iOS/TabletObjectVariants.swift
  cat <<'SWIFT'
struct Input: Decodable {
  let packet: TabletLibraryData
  let source: ObjectVariantSource
  let catalog: VariantCatalog
}
let folder = URL(fileURLWithPath:CommandLine.arguments[1])
var count = 0
while let line = readLine() {
  let input = try JSONDecoder().decode(Input.self,from:Data(line.utf8))
  let packet = input.packet, source = input.source
  precondition(input.catalog.matches(packet))
  let art = try TabletPainting(data:packet,key:source.room,object:packet.objects![0],folder:folder)
  func open(_ s: ObjectVariantSource) throws -> ObjectVariantPlan {
    try ObjectVariantPlan(source:s,art:art,folder:folder)
  }
  var m = try open(source), stale = m
  let originals = source.frames.indices.map { m.raster($0) }
  precondition(originals[0] == art.raster())
  precondition(source.entry.expanded == (packet.id > 2))
  precondition(source.frames.count == [0,1,3,2,3][packet.id])
  precondition((source.formCondition != nil) == (packet.id > 2))
  if source.frames.count > 1 { precondition(originals[0] != originals[1]) }
  let f = source.frames.count-1
  // End a short session immediately after painting the mirrored occurrence.
  let resumeFolder = folder.appendingPathComponent("resume")
  func resume() throws -> ObjectVariantPlan {
    try ObjectVariantPlan(source:source,art:art,folder:resumeFolder)
  }
  do {
    var short = try resume()
    try short.paint(f,1,pixel:26,ink:5)
  }
  let resumed = try resume()
  precondition(resumed.draft.lastPaint == .init(frame:f,cell:1,ink:5))
  var expected = originals[f]
  expected[3*16+2] = resumed.color(f,0,5)
  expected[3*16+13] = resumed.color(f,1,5)
  precondition(resumed.raster(f) == expected && expected != originals[f])
  precondition(resumed.tile(f,0)[26] == 5 && resumed.tile(f,1)[26] == 5)
  precondition(resumed.raster(f,layers:2)[3*16+2] == resumed.color(f,2,5))
  for i in 0..<f { precondition(resumed.raster(i) == originals[i]) }
  precondition(resumed.art.original == art.original)
  let oldDraft = try JSONDecoder().decode(ObjectVariantPlan.Draft.self,from:Data(#"{"frames":{},"x":1,"y":2,"placement":false}"#.utf8))
  precondition(oldDraft.lastPaint == nil)
  try m.paint(f,0,pixel:0,ink:6)
  precondition(m.tile(f,1)[0] == 6 && m.raster(f)[15] == m.color(f,1,6))
  for i in 0..<f { precondition(m.raster(i) == originals[i]) }
  try m.change(f,1) { $0.independent = true }
  try m.paint(f,1,pixel:0,ink:7)
  precondition(m.tile(f,1)[0] == 7 && m.tile(f,0)[0] == 6)
  try m.undo()
  precondition(m.tile(f,1)[0] == 6)
  try m.redo()
  try m.change(f,2) { $0.high = true }
  precondition(m.raster(f)[0] == m.color(f,2,6))
  try m.change(f,2) { $0.hidden = true }
  precondition(m.raster(f)[0] == m.color(f,0,6) && m.raster(f,layers:2)[0] == 0)
  try m.change(f,0) { $0.row = 3 }
  precondition(m.raster(f)[0] == m.color(f,2,6))
  try m.place(x:62,y:63)
  do { try m.place(x:63,y:63); fatalError() } catch {}
  let reopened = try open(source)
  precondition(reopened.draft == m.draft && reopened.art.original == art.original)
  for i in 0..<f { precondition(reopened.raster(i) == originals[i]) }
  do { try stale.place(x:1,y:1); fatalError() } catch CocoaError.fileWriteFileExists {}
  var dict = try JSONSerialization.jsonObject(with:JSONEncoder().encode(source)) as! [String:Any]
  dict["source"] = String(repeating:"e",count:64)
  let changed = try JSONDecoder().decode(ObjectVariantSource.self,from:JSONSerialization.data(withJSONObject:dict))
  do { _ = try open(changed); fatalError() } catch CocoaError.fileReadCorruptFile {}
  count += 1
}
precondition(count == 4)
print("4 cases passed · mirrored short-session resume, static, DMA, custom sequence, expanded DMA. Masks, priority, linked pixels, independence, frame isolation, placement, undo, reopen and stale checks passed.")
SWIFT
} > "$tmp/main.swift"
xcrun swiftc -j 1 "$tmp/main.swift" -o "$tmp/check"
python3 -B scripts/pencil/test_tablet_object_variants.py "$@" | "$tmp/check" "$tmp"
