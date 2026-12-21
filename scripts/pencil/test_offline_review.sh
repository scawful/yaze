#!/bin/bash
# Run with a private, booted simulator UDID. No project or running helper required.
set -eu
cd "$(dirname "$0")/../.."
sim=${1:?Pass the test simulator UDID}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
c=src/ios/iOS/YazePencilClient.swift
{
  echo 'import UIKit
import CryptoKit
struct YazePencilViewport: Codable {}
struct WorldArea: Decodable {}
enum YazePencilStorage {
  static let directory = URL(fileURLWithPath:CommandLine.arguments[1])
}'
  sed -n '/^struct YazePencilMap:/,/^enum YazePencilError:/{p;}' src/ios/iOS/YazePencilCanvas.swift
  echo 'case stale, invalid }'
  sed -n '/^struct TabletWorldPage:/,/^}/p; /^struct WorldSyncReply:/,$p' "$c" | sed '/^extension YazePencilClient/,$d; s/URL.applicationSupportDirectory/YazePencilStorage.directory/g'
  cat <<'SWIFT'
@main struct Check {
  @MainActor static func main() throws {
    let folder = YazePencilStorage.directory
    let page = try TabletWorldPage.source(1)
    let current = try TabletWorldPage.edit(1,change:nil)
    switch CommandLine.arguments[2] {
    case "paint":
      let edit = YazePencilChange(target:current.target,revision:current.revision,
        cells:[.init(x:3,y:4,before:0,after:7)])
      _ = try TabletWorldPage.edit(1,change:edit)
    case "reopen":
      let draft = try page.draft(1)
      precondition(draft?.needsSync == true && current.tiles[131] == 7)
      let message:[String:Any] = ["anchor":page.base,"baseTiles":page.tiles,"tiles":current.tiles,"art":page.art]
      try JSONSerialization.data(withJSONObject:message).write(to:folder.appendingPathComponent("upload"))
    case "receive":
      let reply = try JSONDecoder().decode(WorldSyncReply.self,from:Data(contentsOf:folder.appendingPathComponent("reply")))
      let changed = try page.reconcile(reply,current:current)
      precondition(changed)
    default:
      let draft = try page.draft(1)
      precondition(draft?.needsSync == false && current.tiles[131] == 7 && current.tiles[0] == 2)
      precondition(draft?.baseline?[131] == 0 && draft?.baseline?[0] == 2)
      try current.png.write(to:folder.appendingPathComponent("result.png"))
    }
  }
}
SWIFT
} > "$tmp/check.swift"
xcrun --sdk iphonesimulator swiftc -parse-as-library -sdk "$(xcrun --sdk iphonesimulator --show-sdk-path)" -target arm64-apple-ios17.0-simulator "$tmp/check.swift" -o "$tmp/check"
PYTHONPATH=scripts/pencil python3 -B - "$tmp" "$sim" <<'PY'
import sys,json,subprocess
from pathlib import Path
from PIL import Image
import world_sync as ws
home=Path(sys.argv[1])
root=home/'fixture'
cache=home/'sync/1'
for d in [root,cache,home/'Oracle',home/'World4']:d.mkdir(parents=True)
def step(name):
    subprocess.run(['xcrun','simctl','spawn',sys.argv[2],home/'check',home,name],check=True)
def put(path,data):path.write_text(json.dumps(data))
rom=b'fixture'
project=('role=dev\nproject_id=test\nrom_filename=rom\nexpected_hash='+ws.hashlib.sha1(rom).hexdigest()).encode()
(root/'rom').write_bytes(rom)
(root/'project.yaze').write_bytes(project)
put(home/'world-link.json',dict(path=str(root),project='test'))
atlas=Image.new('RGBA',(128,8192),'black')
atlas.paste('red',(112,0,128,16))
atlas.paste('blue',(32,0,48,16))
sheet=ws.image_data(atlas)
art=ws.digest(sheet)
png=ws.image_data(Image.new('RGBA',(512,512),'black'))
(home/'World4/1.png').write_bytes(png)
(home/'Oracle/1.png').write_bytes(sheet)
put(home/'Oracle/1.json',dict(base='a'*64,count=4096,tiles=[0]*1024,pngHash=ws.digest(png),art=art))
step('paint')
step('reopen')
(cache/'sheet.png').write_bytes(sheet)
put(cache/'page.json',dict(version=ws.digest(project+rom),tiles=[2]+[0]*1023,art=art))
message=json.loads((home/'upload').read_bytes())
reply=ws.sync(home,1,message)
assert ws.sync(home,1,message)==reply
packet,=(cache/'review').glob('*.json')
assert json.loads(packet.read_bytes())['cells']==[dict(x=3,y=4,expected=0,proposed=7)]
put(home/'reply',reply)
step('receive')
step('verify')
im=Image.open(home/'result.png').convert('RGB')
assert im.getpixel((50,65))==(255,0,0) and im.getpixel((1,1))==(0,0,255)
assert (root/'rom').read_bytes()==rom and (root/'project.yaze').read_bytes()==project
print('Offline edit, reopen, concurrent Mac tile, duplicate delivery, one review packet and reopened pixels passed')
PY
