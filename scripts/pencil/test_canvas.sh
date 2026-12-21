#!/bin/bash
# Run the actual value types without UIKit. No network or project required.
set -eu
cd "$(dirname "$0")/../.."
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
{
  echo 'import Foundation'
  echo 'struct YazePencilViewport: Codable {}'
  sed -n '/^struct YazePencilMap:/,/^enum YazePencilError:/{ /^enum YazePencilError:/!p; }' src/ios/iOS/YazePencilCanvas.swift
  sed -n '/^struct PencilStamp:/,/^}/p' src/ios/iOS/YazePencilCanvas.swift
  sed -n '/^enum PencilResume {/,/^}/p' src/ios/iOS/YazePencilClient.swift
  sed -n '/^struct TabletReviewDraft:/,/^}/p; /^struct TabletProperty:/,/^}/p; /^struct WorldPin:/,/^}/p; /^struct WorldArea:/,/^}/p' src/ios/iOS/YazePencilClient.swift
  echo 'extension YazePencilClient {'
  sed -n '/^  func flushReviews(/,/^  }$/p' src/ios/iOS/YazePencilClient.swift
  echo '}'
  cat <<'SWIFT'
var parents = Array(0..<192)
for (p, group, shape) in [(0,[0],"Small"),(2,[2,3],"Wide"),(16,[16,24],"Tall"),(166,[166,167,174,175],"Large")] {
  for member in group { parents[member] = p }
  let area = WorldArea(version:"v",parents:parents,pins:[])
  for member in group {
    precondition(area.valid(for:member) && area.members(member) == group && area.shape(member) == shape)
  }
}
final class YazePencilClient {
  var area = 175
  var requests = 0
  func call(_ path:String, body:Data, pageID:Int) async throws -> Data {
    let request = try JSONSerialization.jsonObject(with:body) as! [String:Any]
    precondition(request["anchor"] as? String == "fixture" && pageID == 166 && path == "world")
    requests += 1
    if let proposal = request["spriteDraft"] as? [String:Any] {
      precondition(proposal["index"] as? Int == 7 && request["propertyDraft"] == nil)
    } else { precondition(request["propertyDraft"] != nil) }
    return try JSONSerialization.data(withJSONObject:["area":166,"owner":166,"outcome":"review","staged":1])
  }
}
struct TabletWorldPage {
  let base = "fixture"
  static func source(_ page:Int) throws -> Self { Self() }
  func file(_ page:Int) -> URL {
    URL(fileURLWithPath:CommandLine.arguments[1]).appendingPathComponent("drafts/\(page).json")
  }
}
enum YazePencilError: Error { case invalid, stale, unavailable }
let region = WorldArea(version:"one",parents:parents,pins:[])
let original = WorldPin(kind:"Sprite",name:"test",code:1,page:175,x:16,y:32,phase:2,index:7)
let record = region.record(original)
precondition(record == ["code":1,"x":33,"y":34])
let new = ["code":2,"x":3,"y":32]
let sprite = TabletReviewDraft(page:166,version:"one",expected:record,proposed:new,phase:2,index:7,spriteID:UUID())
let property = TabletReviewDraft(page:166,version:"one",expected:["main_palette":1],proposed:["main_palette":2])
try property.save()
try sprite.save()
let loaded = try TabletReviewDraft.all(175)
precondition(loaded.count == 2 && loaded.contains(sprite) && loaded.contains(property))
let preview = sprite.preview(in:region)!
precondition(preview.page == 174 && preview.cell == 3 && preview.index == 7 && preview.phase == 2)
precondition(sprite.preview(in:WorldArea(version:"two",parents:parents,pins:[])) == nil)
precondition(region.location(parent:2,x:1,y:32) == nil)
precondition(region.location(parent:16,x:32,y:1) == nil)
let client = YazePencilClient()
let sent = try await client.flushReviews(active:175)
let repeated = try await client.flushReviews(active:175)
precondition(sent.staged == 2 && repeated.staged == 2 && client.requests == 2)
try FileManager.default.removeItem(at:sprite.path())
let remaining = try TabletReviewDraft.all(166)
precondition(remaining.count == 1 && remaining.first?.spriteID == nil && remaining.first?.outcome == "review")
print("OK offline sprite and property coexistence, child coordinates, stale preview and discard")
parents[8] = 7
precondition(!WorldArea(version:"v",parents:parents,pins:[]).valid(for:8))
print("OK native area shapes, child selection and row wrap rejection")
let oracle = "Oracle-of-Secrets"
precondition(PencilResume.label(oracle) == "Resume Oracle")
precondition(PencilResume.canJoin(expected: oracle, active: oracle, live: true))
precondition(PencilResume.canJoin(expected: "", active: oracle, live: true))
precondition(!PencilResume.canJoin(expected: oracle, active: "Other", live: true))
precondition(!PencilResume.canJoin(expected: oracle, active: oracle, live: false))
precondition(!PencilResume.canJoin(expected: "", active: "No project", live: true))
print("OK resume, project mismatch, no project and Live Pencil off")
var bank = Array(repeating:0,count:1024)
for i in [31,32,63,95,126] { bank[i] = 1 }
precondition(YazePencilChange.connected(bank,at:31) == [31,63,95])
precondition(YazePencilChange.connected(bank,at:32) == [32])
precondition(YazePencilChange.connected(Array(repeating:1,count:1024),at:0).count == 1024)
print("OK connected fill rejects diagonal and row wrap, reaches full page")
let tiles = Array(0..<1024)
for (a,b) in [(0,0),(1023,0),(31,992),(255,13),(64,65),(124,124)] {
  let block = PencilStamp(a,b,tiles:tiles)
  let origin = min(a%32,b%32) + 32 * min(a/32,b/32)
  let placement = block.placement(origin)!
  precondition(placement.count == block.width * block.height)
  precondition(placement.allSatisfy { $0.key == $0.value })
}
let brush = PencilStamp(34,1,tiles:tiles)
precondition(brush.placement(31) == nil && brush.placement(992) == nil)
let bytes = try JSONEncoder().encode(brush)
let restored = try JSONDecoder().decode(PencilStamp.self, from:bytes)
precondition(restored.valid && restored.placement(990) == brush.placement(990))
let moved = brush.placement(990)!
precondition(moved == [990:1,991:2,1022:33,1023:34])
let cells = moved.map { YazePencilChange.Cell(x:$0.key%32, y:$0.key/32, before:$0.key, after:$0.value) }
let change = YazePencilChange(target:"A",revision:"1",cells:cells)
func map(_ values:[Int],_ revision:String) -> YazePencilMap {
  YazePencilMap(target:"A",revision:revision,map:0,brush:1,tiles:values,png:Data())
}
precondition(change.applying(to:map(tiles,"2")) == nil)
let applied = change.applying(to:map(tiles,"1"))!
precondition(change.applying(to:map(applied,"1")) == nil)
let undo = YazePencilChange(target:"A",revision:"2",cells:cells.map { $0.reverse })
precondition(undo.applying(to:map(applied,"2")) == tiles)
print("OK rectangle directions, full map, edges, four-tile stamp, stale rejection and reversal")
SWIFT
} > "$tmp/test.swift"
xcrun swift "$tmp/test.swift" "$tmp"
