#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
  echo 'import Foundation; import CryptoKit'
  sed -n '/^struct TabletLibraryKey:/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift
  sed -n '/^struct TabletPaletteQuery:/,/^\/\/ MARK: - Project palette navigation/p' src/ios/iOS/TabletPaletteStudio.swift
  cat <<'SWIFT'
typealias Ref = TabletPaletteReference
let folder = URL(fileURLWithPath:CommandLine.arguments[1])
let hash = String(repeating:"a",count:64)
let ref: Ref
let real = CommandLine.arguments.count > 2
if real {
  ref = try JSONDecoder().decode(Ref.self,from:FileHandle.standardInput.readDataToEndOfFile())
} else {
  let target = Ref.Target(kind:"dungeon",key:"room-1--1",world:"Dungeon",detail:"test",
                          source_sha256:hash,page:1,source:3,background:false,weather:false)
  var addresses = Array(repeating:"",count:16)
  addresses[1] = "dungeon_main/3/0"
  var colors = Array(0..<16)
  colors[2] = 1
  let rows = [Ref.Row(id:2,colors:colors,addresses:addresses),
              Ref.Row(id:3,colors:Array(16..<32),addresses:Array(repeating:"",count:16))]
  ref = Ref(version:hash,fingerprint:hash,target:target,rows:rows,uses:[],variant:-1,header:7,indices:hash)
}
func openPlan() throws -> TabletPalettePlan { try TabletPalettePlan(ref,folder:folder) }
let first = ref.rows.first { $0.id == 2 }!
let second = ref.rows.first { $0.id != first.id && $0.colors.dropFirst() != first.colors.dropFirst() }!
let replacement = first.colors[1] ^ 32767
var m = try openPlan(), stale = m
try m.assign(second.id,to:first.id)
let mapped = try openPlan()
precondition(mapped.preview(second.id) == [second.colors[0]] + first.colors.dropFirst())
try m.undo()
precondition(m.preview(second.id) == second.colors)
try m.redo()
try m.replace(first.id,inks:[1],with:replacement)
var reopened = try openPlan()
var expected = first.colors
expected[1] = replacement
precondition(reopened.preview(first.id) == expected)
precondition(reopened.preview(second.id) == [second.colors[0]] + expected.dropFirst())
for r in ref.rows where r.id != first.id && r.id != second.id { precondition(reopened.preview(r.id) == r.colors) }
precondition(reopened.reference.indices == ref.indices && reopened.reference.rows == ref.rows)
if real {
  precondition(reopened.proposal(2,ink:1) == nil)
} else {
  precondition(reopened.proposal(2,ink:1)?.after == replacement)
  try reopened.replace(2,inks:[1,2],with:44)
  precondition(reopened.preview(2)![1...2] == [44,44])
  try reopened.undo()
  precondition(reopened.preview(2) == expected)
}
do { try stale.assign(second.id,to:first.id); fatalError() } catch CocoaError.fileWriteFileExists {}
do { try m.replace(2,inks:[0],with:1); fatalError() } catch CocoaError.fileReadCorruptFile {}
print(ref.target.key,"source",ref.target.source,"row",second.id,"→",first.id,
      "ink 1, undo/redo, stale rejection, zero lock, reopen OK")
SWIFT
} > "$tmp/main.swift"
xcrun swiftc -j 1 "$tmp/main.swift" -o "$tmp/check"
"$tmp/check" "$tmp/synthetic"
if [ "$#" -gt 0 ]; then
  python3 -B scripts/pencil/test_tablet_palette_references.py "$1" | "$tmp/check" "$tmp/derived" derived
fi
