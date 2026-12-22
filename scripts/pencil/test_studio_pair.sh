#!/bin/bash
# Headless test. Pin a disposable certificate to a loopback-only project helper.
# The production host and ports are never used.
set -euo pipefail
cd "$(dirname "$0")/../.."
sim=${1:?Pass a private booted simulator UDID}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
client=src/ios/iOS/YazePencilClient.swift
{
  echo 'import UIKit
import CryptoKit
import Security
enum TabletResume {
  static func record(_ page:Int,_ editor:String) { precondition(page == 97 && editor == "Dungeon") }
}'
  sed -n '/^enum YazePencilError:/,/^}/p' src/ios/iOS/YazePencilCanvas.swift
  sed -n '/^enum YazePencilStorage {/,/^}/p' "$client" |
    sed 's/URL.applicationSupportDirectory/URL(fileURLWithPath:CommandLine.arguments[1])/'
  sed -n '/^struct YazePencilPairing:/,/^}/p' "$client"
  sed -n '/^struct TabletWorldPage:/,/^  func draft(/p' "$client" |
    sed '$d; s/URL.applicationSupportDirectory/URL(fileURLWithPath:CommandLine.arguments[1])/'
  echo '}'
  sed -n '/^struct StudioPair:/,/^}/p' src/ios/iOS/StudioMac.swift
  sed -n '/^struct TabletLibraryKey:/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift
  sed -n '/^struct StudioDesktop:/,/^}/p; /^struct StudioDelivery:/,/^}/p' src/ios/iOS/StudioMac.swift
  sed -n '/^struct StudioSpriteSubmission:/,/^}/p' src/ios/iOS/StudioNPC.swift
  echo '@MainActor final class YazePencilClient { var area = 97'
  sed -n '/^  func call(_ path:/,/^  }$/p' "$client" | sed 's/world ? 49719 : 49718/Int(CommandLine.arguments[2])!/'
  echo '}'
  cat <<'SWIFT'
@main struct Check {
  @MainActor static func main() async throws {
    let dir = URL(fileURLWithPath:CommandLine.arguments[1])
    let code = try String(contentsOf:dir.appendingPathComponent("code"),encoding:.utf8)
    guard let qr = StudioPair.parse(code) else { fatalError("QR parse failed") }
    precondition(StudioPair.parse(code.replacingOccurrences(of:".local",with:".invalid")) == nil)
    precondition(StudioPair.parse("yaze://pair?fake") == nil)
    let invite = YazePencilPairing(host:"127.0.0.1",token:qr.token,cert:qr.cert)
    do {
      let path = CommandLine.arguments[3]
      if path == "desktop" {
        let session = try await StudioDesktop.request(area: 97)
        precondition(session.navigation && !session.unsaved)
        for (kind, id, variant) in [("room", 75, -1), ("sheet", 142, 0), ("room", 54, -1)] {
          let key = TabletLibraryKey(kind: kind, id: id, variant: variant, version: session.version)
          let result = try await StudioDesktop.request(area: 97, open: key, previous: session)
          precondition(result.opened == key && result.session == session.session)
        }
        let other = TabletLibraryKey(kind:"room", id:75, variant:50, version:session.version)
        do { _ = try await StudioDesktop.request(area: 97, open:other, previous:session); fatalError("variant") }
        catch YazePencilError.stale {}
        let digest = try String(contentsOf: dir.appendingPathComponent("pack"), encoding: .utf8)
        let pixels = Data((0..<4096).map { UInt8($0 % 16) })
        let draft = StudioSpriteSubmission(sprite:48, subtype:2, version:session.version, digest:digest,
                                           study:"Variation A", pixels:pixels)
        let receipt = try await draft.send(page:97, name:"Lamp keeper")
        try receipt.record(area:97)
        let retry = try await draft.send(page:97, name:"Lamp keeper")
        try retry.record(area:97)
        let log = try StudioDelivery.list(area:97)
        precondition(retry.id == receipt.id && log.count == 1 && log[0].id == receipt.id && log[0].spriteArt == true)
        return
      }
      if path == "wrong" {
        let bad = YazePencilPairing(host:invite.host,token:invite.token,cert:Data([0]))
        do { try await StudioPair.accept(bad); fatalError("bad pin") } catch {}
        precondition(!StudioPair.installed)
        return
      }
      if path == "stale" {
        do { try await StudioPair.accept(invite); fatalError("crossed anchors") }
        catch YazePencilError.stale {}
      } else {
        try await StudioPair.accept(invite)
        do { try await StudioPair.accept(invite); fatalError("replayed") }
        catch YazePencilError.unavailable {}
      }
      let source = try TabletWorldPage.source(97)
      precondition(StudioPair.installed && source.base == String(repeating:"a",count:64))
      precondition(!TabletWorldPage.installed)
    } catch {
      print("Simulator pairing could not complete",type(of:error),(error as NSError).code)
      exit(1)
    }
  }
}
SWIFT
} > "$tmp/test.swift"
xcrun --sdk iphonesimulator swiftc -parse-as-library -target arm64-apple-ios17.0-simulator \
  -sdk "$(xcrun --sdk iphonesimulator --show-sdk-path)" "$tmp/test.swift" -o "$tmp/check"
# Generate and decode the Mac QR without creating a native window.
sed '/^let view = NSImageView/,$d' scripts/pencil/StudioPair.swift >"$tmp/qr.swift"
cat >>"$tmp/qr.swift" <<'SWIFT'
let context = CIContext(options:[.useSoftwareRenderer:true])
let padded = CIImage(color:.white).cropped(to:image.extent.insetBy(dx:-24,dy:-24))
let detector = CIDetector(ofType:CIDetectorTypeQRCode,context:context,options:[CIDetectorAccuracy:CIDetectorAccuracyHigh])!
let decoded = detector.features(in:image.composited(over:padded)).first as? CIQRCodeFeature
guard let text = decoded?.messageString, Data(text.utf8) == input else { exit(2) }
SWIFT
xcrun swiftc "$tmp/qr.swift" -o "$tmp/qr"
PYTHONPATH=scripts/pencil python3 -B - "$tmp" "$sim" "${2:-}" "${3:-}" <<'PY'
import json, subprocess, sys, threading
from pathlib import Path
import studio_link, world_host as host
from studio_test_host import configure
root = Path(sys.argv[1])
configure(root)
(root/"Oracle").mkdir()
def invite(anchor):
    source = dict(base=anchor*64,tiles=[0]*1024,count=4096,pngHash="d"*64,art="e"*64)
    (root/"Oracle/97.json").write_text(json.dumps(source))
    code = b"yaze-studio:" + json.dumps(studio_link.invitation(root,host.pair),separators=(",",":")).encode()
    assert host.pair["token"].encode() not in code
    subprocess.run([root/"qr"],input=code,check=True,timeout=15)
    (root/"code").write_bytes(code)
with host.Server(("127.0.0.1",0),host.Handler) as server:
    thread = threading.Thread(target=server.serve_forever,daemon=True)
    thread.start()
    def step(action):
        subprocess.run(["xcrun","simctl","spawn",sys.argv[2],root/"check",root,str(server.server_port),action],
                       check=True,timeout=40)
    try:
        invite("a")
        step("wrong")
        step("good")
        saved = root/"YazePencil/Studio.json"
        first = saved.read_bytes()
        assert json.loads(first)["token"] == host.pair["token"]
        if sys.argv[3] or sys.argv[4]:
            from test_studio_desktop import editor_session
            with editor_session(root.resolve(), Path(sys.argv[3]).resolve(), Path(sys.argv[4]).resolve()):
                import tablet_sprite_studio as sprites
                from PIL import Image
                code = root / "Studio.yazeproj/compiler-source"
                asset = "Data/graphics/npcs/test.png"
                image = code / asset
                image.parent.mkdir(parents=True)
                roster = code / "Data/npcs/npc_roster.json"
                roster.parent.mkdir(parents=True)
                roster.write_text(json.dumps(dict(format="oracle_npc_roster_v1", npcs=[
                    dict(sprite_id="$30", subtype=2, editable_png=asset, label="Lamp keeper")])))
                png = Image.frombytes("P", (128,40), bytes(4096) + sprites.SWATCHES)
                png.putpalette(bytes(range(48)))
                png.save(image, transparency=0)
                original = image.read_bytes()
                (root/"pack").write_text(sprites.directory(code)[-1]["drawing"]["digest"])
                step("desktop")
                receipts = list((root/"sync/sprite-review").glob("*/editable.png"))
                assert len(receipts) == 1 and image.read_bytes() == original
                with Image.open(receipts[0]) as review:
                    assert review.mode == "P" and review.info["transparency"] == 0
                    assert bytes(review.getpalette()[:48]) == bytes(range(48))
                    assert review.tobytes() == bytes(range(16))*256 + sprites.SWATCHES
                assert studio_link.control(dict(command="status"))["state"]["room"] == 54
            print("Paired simulator selected two rooms and a sheet in headless Yaze, delivered and retried an indexed PNG over TLS")
        invite("b")
        step("stale")
        assert saved.read_bytes() == first
        print("Mac QR decode, iOS pin rejection, TLS pairing, replay rejection and stale anchor retention passed")
    finally:
        server.shutdown()
        thread.join()
PY
