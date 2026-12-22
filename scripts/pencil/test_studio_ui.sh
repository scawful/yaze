#!/bin/bash
# Headless only. Use the simulator app and UI bundle built together by the
# YazeStudioUITests scheme. Always create our own data container and simulator.
set -euo pipefail
cd "$(dirname "$0")/../.."
derived=$(cd "${1:?Pass the DerivedData directory from build-for-testing}" && pwd)
device=${2:-iPhone-SE-3rd-generation}
mode=${3:-project}
case "$mode" in
  project) selection=(-skip-testing:yaze_studio_ui/StudioUITests/testLinkedProject
                      -skip-testing:yaze_studio_ui/StudioUITests/testLinkedDesktop
                      -skip-testing:yaze_studio_ui/StudioUITests/testImGuiDocument
                      -skip-testing:yaze_studio_ui/StudioUITests/testCachedEntrancePairs) ;;
  imgui) selection=(-only-testing:yaze_studio_ui/StudioUITests/testImGuiDocument) ;;
  rooms) selection=(-only-testing:yaze_studio_ui/StudioUITests/testCachedEntrancePairs) ;;
  paired) selection=(-only-testing:yaze_studio_ui/StudioUITests/testLinkedProject) ;;
  linked) selection=(-only-testing:yaze_studio_ui/StudioUITests/testLinkedDesktop) ;;
  unpaired) selection=(-only-testing:yaze_studio_ui/StudioUITests/testLocalDrawing) ;;
  *) echo "Expected project, rooms, imgui, linked, paired or unpaired" >&2; exit 2 ;;
esac
runtime=${4:-$(xcrun simctl list runtimes -j | python3 -c '
import json, sys
valid = [v for v in json.load(sys.stdin)["runtimes"]
         if v["isAvailable"] and ".iOS-" in v["identifier"]]
print(max(valid, key=lambda x: tuple(map(int,x["version"].split("."))))["identifier"])')}
app="$derived/Build/Products/Debug-iphonesimulator/yaze.app"
id=org.halext.yaze-ios.studio-test
if [[ "$(plutil -extract CFBundleIdentifier raw "$app/Info.plist")" != "$id" ]]; then
  echo 'Build the private simulator bundle with YAZE_IOS_BUNDLE_ID=org.halext.yaze-ios.studio-test' >&2
  exit 1
fi
report=$(mktemp -d "$derived/Studio-$device.XXXXXX")
echo "Result directory $report"
sim=$(xcrun simctl create "Yaze Mobile QA $$" "com.apple.CoreSimulator.SimDeviceType.$device" "$runtime")
trap 'xcrun simctl shutdown "$sim" >/dev/null 2>&1 || true; xcrun simctl delete "$sim"' EXIT
xcrun simctl bootstatus "$sim" -b >"$report/boot.log"
xcrun simctl install "$sim" "$app"
support="$(xcrun simctl get_app_container "$sim" "$id" data)/Library/Application Support"
args=(-project src/ios/yaze_ios.xcodeproj -scheme YazeStudioUITests -configuration Debug -derivedDataPath "$derived")
if [[ "$mode" == imgui ]]; then
  # Pass a copy inside this disposable installation to the normal file-open
  # path. The test runner only receives the sandbox copy, never the original.
  root=$(xcrun simctl get_app_container "$sim" "$id" data)
  mkdir -p "$root/Documents"
  if [[ -d "${YAZE_STUDIO_FIXTURE:?Pass a disposable test ROM or portable project}" ]]; then
    doc="$root/Documents/Fixture.yazeproj"
    # Do not follow links out of the disposable fixture or let the test open
    # desktop paths from a non-portable descriptor.
    python3 -B - "$YAZE_STUDIO_FIXTURE" "$doc" <<'PY'
from pathlib import Path
import sys
sys.path.insert(0, 'scripts/pencil')
from studio_ui_fixture import copy_project
copy_project(Path(sys.argv[1]),Path(sys.argv[2]))
PY
  else
    doc="$root/Documents/Fixture.sfc"
    cp "$YAZE_STUDIO_FIXTURE" "$doc"
  fi
  python3 -B - "$derived/Build/Products" "$report/Isolated.xctestrun" "$doc" <<'PY'
import plistlib, sys
from pathlib import Path
folder, output, copy = map(Path,sys.argv[1:])
spec, = folder.glob("YazeStudioUITests_*.xctestrun")
data = plistlib.loads(spec.read_bytes())
data["yaze_studio_ui"]["EnvironmentVariables"]["YAZE_IMGUI_DOCUMENT"] = str(copy)
def resolve(v):
    if isinstance(v,dict):
        return {k:resolve(x) for k,x in v.items()}
    if isinstance(v,list):
        return [resolve(x) for x in v]
    return v.replace("__TESTROOT__", str(folder)) if isinstance(v,str) else v
output.write_bytes(plistlib.dumps(resolve(data)))
PY
  args=(-xctestrun "$report/Isolated.xctestrun")
elif [[ "$mode" == linked || "$mode" == paired ]]; then
  python3 -B scripts/pencil/studio_ui_fixture.py "$support" "${YAZE_STUDIO_FIXTURE:?Use test_studio_linked_ui.py for the linked UI test}"
elif [[ "$mode" == rooms ]]; then
  python3 -B scripts/pencil/studio_ui_fixture.py "$support" --rooms "${YAZE_STUDIO_FIXTURE:?Pass the isolated two-room cache folder}"
elif [[ "$mode" == project ]]; then
  python3 -B scripts/pencil/studio_ui_fixture.py "$support"
fi
code=0
xcodebuild "${args[@]}" -destination "platform=iOS Simulator,id=$sim" \
  -parallel-testing-enabled NO "${selection[@]}" -resultBundlePath "$report/Studio.xcresult" \
  CODE_SIGNING_ALLOWED=NO YAZE_IOS_BUNDLE_ID="$id" test-without-building \
  >"$report/test.log" 2>&1 || code=$?
if [[ -d "$report/Studio.xcresult" ]]; then
  xcrun xcresulttool export attachments --path "$report/Studio.xcresult" --output-path "$report/frames" || true
fi
tail -25 "$report/test.log"
if [[ $code -ne 0 ]]; then exit "$code"; fi
if [[ "$mode" == imgui ]]; then
  if [[ -d "$doc" ]]; then
    cmp "$YAZE_STUDIO_FIXTURE/rom" "$doc/rom"
    cmp "$YAZE_STUDIO_FIXTURE/project.yaze" "$doc/project.yaze"
  else
    cmp "$YAZE_STUDIO_FIXTURE" "$doc"
  fi
  echo "Switched Dungeon and Graphics in ImGui, returned to Home and verified the ROM copy was unchanged"
  exit 0
fi
if [[ "$mode" == linked || "$mode" == paired || "$mode" == rooms ]]; then exit 0; fi
support="$(xcrun simctl get_app_container "$sim" "$id" data)/Library/Application Support"
python3 -B - "$support/Yaze" "$mode" <<'PY'
from pathlib import Path
import base64, json, sys
root = Path(sys.argv[1])
version = "b"*64
def pixels(data):
    raw = base64.b64decode(data)
    return len(raw)==4096 and 3 in raw and 6 in raw
files = list((root/"Drawings").glob("*.json"))
assert len(files)==1 and pixels(json.loads(files[0].read_bytes())["pixels"])
if sys.argv[2] == "unpaired":
    assert not (root.parent/"YazePencil/Oracle/ready").exists()
    assert not (root.parent/"YazePencil/Studio.json").exists()
    assert 5 in base64.b64decode(json.loads(files[0].read_bytes())["pixels"])
    print("Saved and reopened a Home sketch as an indexed drawing without any installed project")
    raise SystemExit(0)
draft = json.loads((root/"ObjectArt"/(version+".json")).read_bytes())
assert len(draft["sheets"])==1 and pixels(next(iter(draft["sheets"].values())))
studies = list((root/"ObjectArt/Studies").glob("*.indices"))
assert sorted(p.stat().st_size for p in studies) == [4096,12288]
small, tall = sorted([p.read_bytes() for p in studies],key=len)
assert 3 in small and 6 in small
assert tall[4096:8192].count(1)==4095 and tall[4096:8192].count(3)==1
assert tall[8192:].count(2)==4095 and tall[8192:].count(6)==1
assert 3 not in tall[:4096]
construction = json.loads((root/"Construction"/(version+"-room-75--1.json")).read_bytes())
assert construction["rows"][0]["x"]!=construction["original"][0]["x"]
print("Saved local, sheet, sprite and room files verified in the fresh app container")
PY
