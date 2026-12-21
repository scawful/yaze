#!/bin/bash
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$tmp"' EXIT
python3 -B scripts/pencil/test_tablet_kit_studio.py --fixture "$tmp"
file=src/ios/iOS/TabletKitStudio.swift
library="${KIT_LIBRARY:-src/ios/iOS/TabletProjectLibrary.swift}"
sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' "$library" > "$tmp/contracts.swift"
{
  echo 'import Foundation'
  cat "$tmp/contracts.swift"
  sed '/^import SwiftUI/d; /^import UIKit/d; /^\/\/ MARK: - Kit interface/,$d' "$file"
  cat <<'SWIFT'
let folder=URL(fileURLWithPath:CommandLine.arguments[1])
func decode<T:Decodable>(_ name:String) throws -> T {
  try JSONDecoder().decode(T.self,from:Data(contentsOf:folder.appendingPathComponent(name+".json")))
}
let data:TabletKitCatalog=try decode("catalog")
let room:TabletLibraryData=try decode("room")
let preview:KitPreview=try decode("proposal")
precondition(data.matches(data.room,data:room))
precondition(!data.matches(.init(kind:"room",id:333,variant:120,version:room.version),data:room))
let item=data.instances[0]
let selection=KitSelection(choice:"profile:ice",index:0,type:129)
let params=try data.binding(selection)
precondition(params == [0,2,1,0,129])
precondition(data.frame(data.doors[0],at:item,preview:preview).contains("Frame_S"))
precondition(data.frame(data.doors[1],at:item,preview:preview) == "Native grand exit")
precondition(!data.supports(data.doors[3],at:item) && !data.supports(data.doors[4],at:item))
let invalid=KitSelection(choice:"asset:missing",index:nil,type:nil)
do { _=try data.binding(invalid); fatalError() } catch KitError.incompatible {}
do { try preview.validate(data,selection:KitSelection(choice:"current",index:0,type:129)); fatalError() }
catch KitError.stale {}
let first=KitProposal(selection:selection,preview:preview,note:"Review south opening")
try first.save(data,replacing:nil,folder:folder)
let restored=try KitProposal.load(data,folder:folder)
precondition(restored == first)
var second=first
second.note="Check neighboring room"
try second.save(data,replacing:restored,folder:folder)
do { try first.save(data,replacing:first,folder:folder); fatalError() } catch KitError.stale {}
let latest=try KitProposal.load(data,folder:folder)
precondition(latest==second && room.doorRows![0].type==0)
print("Kit proposal saved, reopened and edited. Wrong entrance, stale selection, incompatible door and stale save refused. Door stream unchanged.")
SWIFT
} > "$tmp/main.swift"
xcrun swiftc -j 1 "$tmp/main.swift" -o "$tmp/check"
"$tmp/check" "$tmp"
if [[ "${1:-}" == "--typecheck" ]]; then
  {
    echo 'import SwiftUI; import UIKit'
    cat "$tmp/contracts.swift"
    sed -n '/struct TabletDoors:/,/^}/p' "$library"
    cat <<'SWIFT'
@MainActor final class YazePencilClient {
  var area=0, offline=true
  func call(_ path:String, body:Data?, pageID:Int?) async throws -> Data { fatalError() }
}
struct TabletWorldPage {
  let base:String
  static func source(_ page:Int) throws -> Self { fatalError() }
}
SWIFT
    cat "$file"
  } > "$tmp/view.swift"
  xcrun swiftc -j 1 -sdk "$(xcrun --sdk iphoneos --show-sdk-path)" -target arm64-apple-ios17.0 -typecheck "$tmp/view.swift"
fi
