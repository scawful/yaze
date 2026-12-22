#!/bin/bash
set -eu
cd "$(dirname "$0")/../.."
{
  echo 'import Foundation; import CoreGraphics'
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p; /^enum TabletRoomPicking {/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift
  cat <<'SWIFT'
typealias Object = TabletLibraryData.Object
let first = Object(id: 3, index: 4, x: 0, y: 0, name: "Edge")
let second = Object(id: 3, index: 6, x: 63, y: 63, name: "Edge")
let overlap = Object(id: 9, index: 15, x: 0, y: 0, name: "Corner")
let neighbor = Object(id: 1, index: 18, x: 1, y: 0, name: "Nearby")
let invalid = Object(id: 3, index: 21, x: -1, y: 0, name: "Outside")
let objects = [first, second, overlap, neighbor, invalid]
for side: CGFloat in [240, 375.5, 480, 512] {
  func pick(_ x: CGFloat, _ y: CGFloat, _ current: Int? = nil) -> Int? {
    TabletRoomPicking.pick(objects, at: CGPoint(x:x,y:y), side:side, current:current)
  }
  let step = side / 64
  precondition(pick(0,0) == 4 && pick(0,0,4) == 15 && pick(0,0,15) == 4)
  precondition(pick(step*1.5,step/2,4) == 18)
  precondition(pick(side-1,side-1,4) == 6)
  precondition(pick(side,side) == nil && pick(-1,0) == nil)
  precondition(pick(side/2,side/2) == nil && pick(.nan,0) == nil)
  precondition(TabletRoomPicking.pick([invalid],at:.zero,side:side,current:nil) == nil)
  for y in 0..<64 {
    for x in 0..<64 {
      let item = Object(id:3,index:51,x:x,y:y,name:"Test")
      let p = TabletRoomPicking.center(item,side:side)
      precondition(p == CGPoint(x:(CGFloat(x)+0.5)*step,y:(CGFloat(y)+0.5)*step))
      precondition(TabletRoomPicking.pick([item],at:p,side:side,current:nil) == 51)
    }
  }
}
precondition(TabletRoomPicking.pick(objects,at:.zero,side:0,current:4) == nil)
let tile = TabletLibraryData.Art.Cell(x: 18, y: 49, page: 0, tile: 16, flip: 2, layer: 1)
let base = Object(id: 1, index: 0, x: 10, y: 48, name: "Long wall")
let trim = Object(id: 2, index: 1, x: 4, y: 43, name: "Trim")
for step: CGFloat in [3, 9, 24, 100] {
  func trace(_ current: Int?) -> Int? {
    TabletRoomPicking.pick([base, trim], assembly: [[tile],[tile]], point: CGPoint(x:18.7,y:49.2), step:step, current:current)
  }
  precondition(trace(nil) == 1 && trace(1) == 0 && trace(0) == 1)
}
print("Long traces and cycling overlapping placements passed")
print("16,384 origins plus overlaps, nearby objects, bounds and empty taps passed")
SWIFT
} | xcrun swift -
