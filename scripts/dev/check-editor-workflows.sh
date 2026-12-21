#!/usr/bin/env bash
# Early checks only. No build, device, project or user save required.
set -euo pipefail
umask 077
usage() {
  echo "Usage: $0 desktop /path/to/yaze_test_unit | tablet /path/to/ipad-checkout" >&2
  exit 2
}
[[ $# == 2 ]] || usage
target=$2
[[ $target == /* ]] || target="$PWD/$target"
scratch=$(mktemp -d "${TMPDIR:-/tmp}/yaze-early.XXXXXXXX")
trap 'rm -rf "$scratch"' EXIT
mkdir "$scratch"/{home,tmp,app,docs}
export HOME="$scratch/home" TMPDIR="$scratch/tmp" YAZE_SKIP_GLOBAL_SETTINGS=1
export YAZE_APP_DATA_DIR="$scratch/app" YAZE_USER_DOCUMENTS_DIR="$scratch/docs"
cd "$scratch"
case $1 in
  desktop)
    [[ -x $target && -f $target ]] || usage
    shasum -a 256 "$target"
    cases=(
      DungeonSelectionEditTest.RejectsDoorMoveWithoutExactAnchorAtomically
      DungeonSelectionEditTest.DuplicateRetainsRewardsAndEntityProperties
      ViewerModes/DungeonSelectionEditsLifecycleTest.DoorTrimUsesOneUndoReusesExistingAndSurvivesSaveReopen/Standalone
      ViewerModes/DungeonSelectionEditsLifecycleTest.DoorTrimUsesOneUndoReusesExistingAndSurvivesSaveReopen/Workbench
      Tile16DocumentHistoryTest.ProtectedDestinationsRejectWholeBatch
      Tile16DocumentHistoryTest.DefinitionAndMapPaintingShareChronologicalUndo
      Tile16PageOverrideTest.NonOverriddenTile16OnPageStillEditsGlobalTable
      Tile16PageOverrideTest.OverriddenTile16RoutesEditsToPageTableAndPersistsAcrossSaveReopen
      Tile16PageOverrideTest.UndoRedoRoutesToCapturedOwnerAfterMapSwitchAndClipboardReadsActiveMap
      ScreenGraphicsContextTest.ReturnRefreshKeepsUnsavedMapAndTile16Drafts
      SheetSyncTest.WorldUndoDoesNotPaintTheCurrentlyDisplayedWorld
      SheetSyncTest.WritesAreRefusedWhileTheArenaShowsAnotherRom
      SheetSyncTest.ConvertedDonorStampSavesAndReopensNativePlanarSources
      GraphicsUsagePaletteTest.PaletteSelectionTracksHalfOffset
    )
    filter=$(IFS=:; echo "${cases[*]}")
    env -i PATH="$PATH" HOME="$HOME" TMPDIR="$TMPDIR" YAZE_SKIP_GLOBAL_SETTINGS=1 \
      YAZE_APP_DATA_DIR="$YAZE_APP_DATA_DIR" YAZE_USER_DOCUMENTS_DIR="$YAZE_USER_DOCUMENTS_DIR" \
      "$target" --gtest_filter="$filter" --gtest_output="xml:$scratch/result.xml"
    python3 - "$scratch/result.xml" "${cases[@]}" <<'PY'
import sys
import xml.etree.ElementTree as ET
cases = ET.parse(sys.argv[1]).findall(".//testcase")
passed = {c.get("classname") + "." + c.get("name") for c in cases
          if c.get("status") == "run" and c.get("result") == "completed"
          and not any(c.find(tag) is not None for tag in ("failure", "error", "skipped"))}
if passed != set(sys.argv[2:]) or len(cases) != len(sys.argv[2:]):
    sys.exit("Unexpected test results. Missing passes: " + str(sorted(set(sys.argv[2:]) - passed)))
print(f"PASS: {len(passed)} desktop controls on this binary only")
PY
    ;;
  tablet)
    cd "$target/scripts/pencil"
    shasum -a 256 world_sync.py tablet_sheet_policy.py tablet_kit_studio.py
    python3 -B -E -s -m unittest test_world_sync test_tablet_sheet_policy \
      test_tablet_kit_studio test_room_shapes_doctor
    echo "PASS: offline helper tests only. Room binding, Pencil, device sync and reopen require separate checks."
    ;;
  *) usage ;;
esac
