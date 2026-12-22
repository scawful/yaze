#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

{
  echo 'import Foundation'
  sed -n '/^enum TabletDialogueLint {/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift
  cat <<'SWIFT'
func rgbHex(_ word: Int) -> String {
  let r = ((word & 31) * 255 + 15) / 31
  let g = (((word >> 5) & 31) * 255 + 15) / 31
  let b = (((word >> 10) & 31) * 255 + 15) / 31
  return String(format: "#%02X%02X%02X", r, g, b)
}

let ok = TabletDialogueLint.lines(in: "Short line[2]Second line[K][V]Third")
precondition(ok.count == 4, "Expected 4 segments including empty post-[K]")
precondition(ok[0].visibleChars == 10 && ok[0].breaker == "[2]")
precondition(ok[1].visibleChars == 11 && ok[1].breaker == "[K]")
precondition(ok[3].visibleChars == 5 && ok[3].breaker == "")
precondition(TabletDialogueLint.warnings(in: "Short line[2]Second line[K]").isEmpty)

let longLine = String(repeating: "A", count: 33)
let warn = TabletDialogueLint.warnings(in: "OK[2]\(longLine)[V]Fine")
precondition(warn == ["Line 2: 33 visible characters (max 32)"], "Unexpected warnings: \(warn)")

let exact = String(repeating: "B", count: 32)
precondition(TabletDialogueLint.warnings(in: exact).isEmpty)

let spaces = String(repeating: " ", count: 40)
precondition(TabletDialogueLint.warnings(in: spaces).isEmpty, "Whitespace-only line must be exempt")

let dict = TabletDialogueLint.lines(in: "T[D:2C]gle [SFX:12]hi")
precondition(dict[0].dictionaryTokens == 1 && dict[0].visibleChars == 7, "dict=\(dict[0])")

let unclosed = TabletDialogueLint.lines(in: "Hello [unclosed")
precondition(unclosed[0].visibleChars == 6)

precondition(rgbHex(0x0000) == "#000000")
precondition(rgbHex(0x7FFF) == "#FFFFFF")
precondition(rgbHex(0x001F) == "#FF0000")
precondition(rgbHex(0x03E0) == "#00FF00")
precondition(rgbHex(0x7C00) == "#0000FF")
print("PASS: TabletDialogueLint & rgbHex checks")
SWIFT
} > "$tmp/check.swift"

swiftc -O "$tmp/check.swift" -o "$tmp/check"
"$tmp/check"
