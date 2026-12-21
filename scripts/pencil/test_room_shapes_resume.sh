#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
root=${1:-.}
ios="$root/src/ios/iOS"
shape="$ios/TabletRoomShapes.swift"
model() {
  echo 'import Foundation'
  # Other lanes' optional DTOs have no role in construction or shape persistence.
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' "$ios/TabletProjectLibrary.swift" |
    sed '/let mechanics: TabletMechanicsSource?/d; /let systems: TabletRoomInputs?/d; /let routePackets:/d'
  sed '/^import SwiftUI/,$d' "$ios/TabletRoomBuilder.swift"
}
if [ "${2:-}" = --typecheck ]; then
  { model; cat "$shape"; } | quiet-build -- xcrun swiftc -typecheck -sdk "$(xcrun --sdk iphoneos --show-sdk-path)" -target arm64-apple-ios17.0 -
  exit
fi
{
  model
  sed '/^import SwiftUI/,$d' "$shape"
  cat <<'SWIFT'
let folder = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
defer { try? FileManager.default.removeItem(at:folder) }
let version = String(repeating:"a",count:64)
let key = TabletLibraryKey(kind:"room",id:45,variant:5,version:version)
func fixture(_ kit:Int) throws -> TabletLibraryData {
  let manifest:[String:Any] = ["kit":kit,"profile":"project_wall_kit","rows":[],"catalog":[]]
  let json:[String:Any] = ["kind":"room","id":45,"variant":5,"version":version,
    "entrances":[5],"objects":[],"slots":[],"blockset":0,"image":"AQ==","construction":manifest]
  return try JSONDecoder().decode(TabletLibraryData.self,from:JSONSerialization.data(withJSONObject:json))
}
let room = try fixture(1)
let review = ShapeReview(room:room,key:key,placements:[])
func fresh() -> ShapeDraft { ShapeDraft(room:room,key:key,folder:folder) }
typealias P = RoomShape.Point
let pit = RoomShape.drag(.pit,from:P(4,40),to:P(11,47),list:0)!
let first = RoomShape.drag(.diagonal,from:P(12,18),to:P(18,12),list:1)!
let second = RoomShape.drag(.diagonal,from:P(43,22),to:P(49,16),list:2,flip:true)!
func identical(_ got:RoomShape,_ want:RoomShape) -> Bool {
  got.tool == want.tool && got.list == want.list && got.bg == want.bg &&
  got.stroke?.flip == want.stroke?.flip && got.pieces.count == want.pieces.count &&
  zip(got.pieces,want.pieces).allSatisfy {
    $0.role == $1.role && $0.kind == $1.kind && $0.size == $1.size &&
    $0.anchor == $1.anchor && $0.tiles == $1.tiles
  }
}
var writer = fresh()
var (state,_) = try writer.open(review)
precondition(state.keep(pit,review:review))
precondition(state.keep(first,review:review))
try writer.save(state,pending:second)
var reader = fresh()
var (restored,preview) = try reader.open(review)
precondition(identical(restored.groups[0],pit) && identical(restored.groups[1],first))
precondition(restored.groups[1].pieces.map(\.kind) == [13,97,160])
precondition(identical(preview!,second) && restored.groups.count == 2)
precondition(restored.keep(preview!,review:review))
try reader.save(restored,pending:nil)
var again = fresh()
var (kept,empty) = try again.open(review)
precondition(empty == nil && identical(kept.groups[2],second))
kept.undo()
precondition(kept.groups.count == 2 && identical(kept.groups[1],first))
try again.save(kept,pending:nil)
var afterUndo = fresh()
var (history,_) = try afterUndo.open(review)
precondition(history.future.count == 1)
history.redo()
precondition(identical(history.groups[2],second))
history.undo(); history.undo()
precondition(history.groups.count == 1 && identical(history.groups[0],pit))
try afterUndo.save(history,pending:nil)
var redoReader = fresh()
var (redo,_) = try redoReader.open(review)
redo.redo(); redo.redo()
precondition(identical(redo.groups[1],first) && identical(redo.groups[2],second))
redo.undo()
precondition(redo.keep(second,review:review) && redo.future.isEmpty)
do { try writer.save(state,pending:nil); fatalError("stale save") } catch { precondition((error as NSError).code == NSFileWriteFileExistsError) }
var wrong = ShapeDraft(room:try fixture(2),key:key,folder:folder)
do { _ = try wrong.open(review); fatalError("kit changed") } catch { precondition((error as NSError).code == NSFileReadCorruptFileError) }
let corrupt = Data("{}".utf8)
try corrupt.write(to:writer.file)
var bad = fresh()
do { _ = try bad.open(review); fatalError("damaged draft") } catch {}
do { try bad.save(history,pending:nil); fatalError("overwrote corrupt draft") } catch {}
let bytes = try Data(contentsOf:bad.file)
precondition(bytes == corrupt)
print("PASS pending, Keep, reopen, two complete diagonal groups (lists 1/2), cover, support, exact tiles, grouped undo, durable redo, branch, stale save, wrong kit and corrupt file")
SWIFT
} | quiet-build -- xcrun swift -
