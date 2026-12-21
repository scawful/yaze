#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
f=src/ios/iOS/YazePencilCanvas.swift
{
echo 'import Foundation'
sed -n '/^struct YazePencilChange: Codable {/,/^  let target, revision: String$/p' "$f"|sed '$d'
echo '}'
echo 'enum YazePencilError:Error {case stale}'
sed -n '/^enum TabletExtraKind:/,/^}/p;/^struct TabletExtraPack:/,/^}/p;/^struct TabletExtraDraft:/,/^}/p' "$f"
cat <<'SWIFT'
let root=URL(fileURLWithPath:CommandLine.arguments[1])
let data=try Data(contentsOf:URL(fileURLWithPath:CommandLine.arguments[2]))
let pack=try JSONDecoder().decode(TabletExtraPack.self,from:data)
precondition(pack.overlays.count==8 && Set(pack.overlays.flatMap(\.aliases)).count==10)
precondition(pack.overlays.contains{$0.source==150 && $0.hosts.contains(178) && $0.hosts.contains(186)})
let pages=pack.overlays+pack.pages(.minish)
precondition(Set(pages.map(\.source)).count==24)
for page in pages {
 let k=String(page.source)
 let file=root.appendingPathComponent(k)
 var d=TabletExtraDraft(identity:k,tiles:page.tiles)
 let id=(d.tiles[0]+1)%4096
 d.stroke([0,1,32],tile:id)
 let first=try d.store(file,baseline:nil)
 d.stroke([25,26],tile:(id+1)%4096)
 let second=try d.store(file,baseline:first)
 do { _=try d.store(file,baseline:first);fatalError() } catch YazePencilError.stale {}
 var reopened=try JSONDecoder().decode(TabletExtraDraft.self,from:Data(contentsOf:file))
 precondition(reopened.tiles==d.tiles && reopened.tiles[0]==id)
 reopened.replay(undo:true);reopened.replay(undo:true)
 precondition(reopened.tiles==page.tiles)
 reopened.replay(undo:false);reopened.replay(undo:false)
 precondition(reopened.tiles==d.tiles)
 _=try reopened.store(file,baseline:second)
}
print("PASS 8 overlay layouts, 10 IDs, 16 Minish pages, two strokes, stale writer rejected, reopen, undo/redo")
SWIFT
} >"$tmp/main.swift"
xcrun swift "$tmp/main.swift" "$tmp" "${1:-src/ios/Media.xcassets/WorldSurfaces.dataset/surfaces.json}"
