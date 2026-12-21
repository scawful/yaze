#!/bin/bash
# Compile the production model and exercise identity checks without UIKit.
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
  echo 'import Foundation'
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift
  cat <<'SWIFT'
let revision = String(repeating:"a",count:64)
func decode(_ fields:[String:Any]) throws -> TabletLibraryData {
  var record = fields
  record["version"] = revision
  return try JSONDecoder().decode(TabletLibraryData.self,from:JSONSerialization.data(withJSONObject:record))
}
let sheet = try decode(["kind":"sheet","id":223,"variant":2,"window":"special","image":"AQ=="])
precondition(sheet.matches(.init(kind:"sheet",id:223,variant:2,version:revision)))
precondition(!sheet.matches(.init(kind:"sheet",id:223,variant:3,version:revision)))
precondition(!sheet.matches(.init(kind:"sheet",id:223,variant:2,version:"old")))
let room = try decode(["kind":"room","id":86,"variant":121,"image":"AQ==","entrances":[121],
                       "slots":[1,2],"objects":[],"blockset":3])
precondition(room.matches(.init(kind:"room",id:86,variant:121,version:revision)))
precondition(!room.matches(.init(kind:"room",id:86,variant:-1,version:revision)))
let entry: [String:Any] = ["id":1,"name":"Fixture","detail":""]
let bad = try decode(["kind":"catalog","id":0,"variant":0,"rooms":[entry,entry],"sheets":[entry]])
precondition(!bad.matches(.catalog))
print("OK world, revision, entrance and duplicate identity guards")
if CommandLine.arguments.count > 1 {
  let folder = URL(fileURLWithPath:CommandLine.arguments[1])
  let decoder = JSONDecoder()
  let list = try decoder.decode(TabletLibraryData.self,from:Data(contentsOf:folder.appendingPathComponent("catalog-0-0.json")))
  precondition(list.matches(.catalog))
  let paths = try FileManager.default.contentsOfDirectory(at:folder,includingPropertiesForKeys:nil)
  var count = 0
  for path in paths where path.pathExtension == "json" {
    let record = try decoder.decode(TabletLibraryData.self,from:Data(contentsOf:path))
    let key = record.kind == "catalog" ? TabletLibraryKey.catalog :
      TabletLibraryKey(kind:record.kind,id:record.id,variant:record.variant,version:list.version)
    precondition(record.matches(key) && key.filename == path.lastPathComponent)
    count += 1
  }
  precondition(count > 1)
  print("OK Swift decoded and verified",count,"derived library responses")
}
SWIFT
} > "$tmp/test.swift"
xcrun swift "$tmp/test.swift" "$@"
