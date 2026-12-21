#!/bin/bash
set -eu
cd "$(dirname "$0")/../.."
{
  echo 'import Foundation'
  sed -n '/^struct TabletBrowserItem:/,/^}/p' src/ios/iOS/YazeOverlayView.swift
  cat <<'SWIFT'
typealias Item = TabletBrowserItem
let wall = Item(id: .object(0x21), name: "Stone wall", uses: 3)
let door = Item(id: .object(0x22), name: "Door")
let sheet = Item(id: .sheet(0x21), name: "Castle wall")
let room = Item(id: .room(0x121), name: "Castle")
let page = Item(id: .catalog("bookA/page2"), name: sheet.name)
let blue = Item(id: .ink(1), name: "Blue", color: 0x7C00)
let red = Item(id: .ink(3), name: "Red", color: 1)
precondition(Set([wall.id, sheet.id, room.id, page.id]).count == 4)
precondition(!page.matches("$021") && page.matches("wall"))
precondition(room.matches(" 0X121 ") && !room.matches("$21"))
precondition(sheet.matches("$021") && sheet.matches("cASTLe"))
precondition(Item.results([door, wall], query: "", usedOnly: true).map(\.id) == [wall.id])
precondition(Item.results([door, wall], query: "Door", usedOnly: true).isEmpty)
precondition(Item.results([door, wall], query: "$", usedOnly: false).isEmpty)
precondition(blue.canChoose && blue.matches("001") && blue.matches("$7C00"))
precondition(!blue.matches("$0001") && red.matches("$0001"))
for color: Int? in [nil, -1, 0x8000] {
  precondition(!Item(id: .ink(0), name: "Reserved", color: color).canChoose)
}
print("Tablet browser identity, usage filter, search and ink checks passed")
SWIFT
} | xcrun swift -
