#!/bin/bash
# Exact ink identity, palette strips, malformed input and local document history.
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
PYTHONPATH=scripts/pencil python3 -B - "$tmp" <<'PY'
import sys
from pathlib import Path
from PIL import Image
from tablet_sprite_studio import SWATCHES
root = Path(sys.argv[1])
palette = bytes(range(45)) + bytes(range(3,6))  # inks 1 and 15 look identical
for depth in (1,2,4,8):
    # Exercise a non-byte-aligned width and padded height.
    pixels = bytes(i % min(16,1<<depth) for i in range(27*9))
    im = Image.frombytes("P",(27,9),pixels)
    im.putpalette(palette)
    im.save(root/f"small{depth}.png",bits=depth,transparency=0)
raw = bytes(i%16 for i in range(4096))
for name, indices in [("pack",raw+SWATCHES),("badstrip",raw+bytes(1024)),
                      ("overflow",raw[:-1]+bytes([16])+SWATCHES)]:
    im = Image.frombytes("P",(128,40),indices)
    im.putpalette(palette+bytes(720))
    im.save(root/f"{name}.png",transparency=0,optimize=True)
im.save(root/"alpha.png",transparency=1)
Image.new("RGB",(128,32)).save(root/"rgb.png")
Image.new("P",(129,32)).save(root/"wide.png")
PY
{
  sed '/^#if os(iOS)/,$d' src/ios/iOS/StudioDrawing.swift
  cat <<'SWIFT'
let dir = URL(fileURLWithPath:CommandLine.arguments[1])
func png(_ name: String) throws -> Data { try Data(contentsOf:dir.appendingPathComponent(name+".png")) }
for depth in [1,2,4,8] {
  let sheet = try StudioPNG.read(png("small\(depth)"),name:"Small")
  for n in 0..<4096 {
    let x = n%128, y = n/128
    let ink = x < 27 && y < 9 ? (y*27+x)%min(16,1<<depth) : 0
    precondition(sheet.pixels[n] == ink)
  }
}
let pack = try StudioPNG.read(png("pack"),name:"Pack")
precondition(pack.valid && pack.colors[1] == pack.colors[15])
for swatches in [true,false] {
  let bytes = try StudioPNG.export(pack.pixels,colors:pack.colors,swatches:swatches)
  let next = try StudioPNG.read(bytes,name:"Again")
  precondition(next.pixels == pack.pixels && next.colors == pack.colors)
  try bytes.write(to:dir.appendingPathComponent(swatches ? "stripped.png" : "plain.png"))
}
for name in ["wide","rgb","overflow","alpha","badstrip"] {
  do { _ = try StudioPNG.read(png(name),name:"Invalid"); fatalError(name) } catch is StudioPNG.Problem {}
}
let multi = pack.pixels + Data(repeating:5,count:4096) + Data(repeating:9,count:4096)
try StudioPNG.export(multi,colors:pack.colors,swatches:true).write(to:dir.appendingPathComponent("multi.png"))
let pages = try StudioPNG.read(png("multi"),name:"Tall drawing")
precondition(pages.pixels == multi && pages.colors == pack.colors)
var tall = try StudioDrawing.Document(pages,folder:dir,create:true)
try tall.paint(Data(repeating:2,count:4096),page:1)
let joined = pack.pixels + Data(repeating:2,count:4096) + Data(repeating:9,count:4096)
precondition(tall.drawing.pixels == joined)
tall.undo()
precondition(tall.drawing.pixels == multi)
tall.redo()
try tall.save()
let savedPack = try StudioDrawing.Document(pages,folder:dir)
precondition(savedPack.drawing.pixels == joined)
for pages in [2,3] {
  for swatches in [false,true] {
    let raw = joined.prefix(pages*4096)
    let data = try StudioPNG.export(raw, colors:pack.colors, swatches:swatches)
    let result = try StudioPNG.read(data,name:"Check")
    precondition(result.pixels == raw && result.colors == pack.colors)
  }
}
var bad = try png("pack")
bad[bad.count/2] ^= 1
for data in [bad,Data(bad.prefix(19)),Data(repeating:0,count:600000)] {
  do { _ = try StudioPNG.read(data,name:"Invalid"); fatalError() } catch is StudioPNG.Problem {}
}
var doc = try StudioDrawing.Document(pack,folder:dir,create:true)
var stale = try StudioDrawing.Document(pack,folder:dir)
var one = pack
one.pixels[0] = 15
doc.update(one)
var two = one
two.colors[15] = 0xabcdef
doc.update(two)
doc.undo()
precondition(doc.drawing == one)
doc.redo()
precondition(doc.drawing == two && doc.dirty)
doc.rename("Glow")
doc.rename("Glow moth")
doc.rename("  ")
precondition(doc.drawing.name == "Glow moth")
doc.undo()
precondition(doc.drawing == two)
doc.redo()
two.name = "Glow moth"
try doc.save()
doc.rename("Firefly")
doc.undo()
precondition(doc.drawing == two && !doc.dirty)
let reopened = try StudioDrawing.Document(pack,folder:dir)
precondition(reopened.saved == two && !reopened.dirty)
do { try stale.save(); fatalError("stale write") } catch CocoaError.fileWriteFileExists {}
print("Indexed 1/2/4/8-bit import, duplicate inks, strips, clipping guards, CRC, palette undo/redo and cold reopen passed")
SWIFT
} > "$tmp/main.swift"
xcrun swiftc "$tmp/main.swift" -o "$tmp/check"
"$tmp/check" "$tmp"
python3 -B - "$tmp" <<'PY'
from PIL import Image
from pathlib import Path
import sys
root = Path(sys.argv[1])
with Image.open(root/"pack.png") as src:
    with Image.open(root/"multi.png") as dst:
        assert dst.size == (128,104) and dst.getpalette()[:48] == src.getpalette()[:48]
        assert dst.tobytes() == src.tobytes()[:4096]+bytes([5])*4096+bytes([9])*4096+src.tobytes()[4096:]
    for name,height in [("plain",32),("stripped",40)]:
        with Image.open(root/(name+".png")) as dst:
            assert dst.mode == "P" and dst.size == (128,height) and dst.info["transparency"] == 0
            assert dst.getpalette()[:48] == src.getpalette()[:48]
            assert dst.tobytes() == src.tobytes()[:128*height]
print("Independent PNG readback matched every byte and palette entry")
PY
