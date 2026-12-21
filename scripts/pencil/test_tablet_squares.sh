#!/bin/bash
# Pass a private squares packet from the paired helper.
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
  echo 'import Foundation'
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p; /^private struct TabletMapDraft:/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift | sed 's/^private struct/struct/'
  cat <<'SWIFT'
let packet=try JSONDecoder().decode(TabletLibraryData.self,from:Data(contentsOf:URL(fileURLWithPath:CommandLine.arguments[1])))
let key=TabletLibraryKey(kind:"squares",id:0,variant:0,version:packet.version)
precondition(packet.matches(key))
let floors=packet.floors!
var draft=TabletMapDraft(version:key.version,identity:packet.identity!,original:floors,edited:floors)
let f=floors.firstIndex(where:{$0.rooms.contains(15)})!
let i=floors[f].rooms.firstIndex(of:15)!
draft.edited[f].rooms[i]=32
draft.edited[f].shapes[i]=255
precondition(draft.matches(packet) == (packet.count==256))
draft.edited[f].shapes[i]=1
let file=URL(fileURLWithPath:CommandLine.arguments[2])
try JSONEncoder().encode(draft).write(to:file,options:.atomic)
let read=try JSONDecoder().decode(TabletMapDraft.self,from:Data(contentsOf:file))
precondition(read.matches(packet) && read.original==floors && read.edited==draft.edited)
draft.edited[f].rooms[i]=15
precondition(!draft.matches(packet))
print("Map draft, occupied FF, empty sentinel, revision and reopen passed for",floors.count,"floors")
SWIFT
} > "$tmp/main.swift"
xcrun swiftc "$tmp/main.swift" -o "$tmp/check"
"$tmp/check" "$1" "$tmp/draft.json"
