#include "zelda3/overworld/overworld_event_overlay.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "app/editor/core/undo_manager.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "test_utils/overworld_model_test_peer.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::zelda3 {
namespace {

constexpr int kExpandedOverlayPc = 0x120000;

void WriteLe16(std::vector<uint8_t>& data, size_t offset, uint16_t value) {
  data[offset] = static_cast<uint8_t>(value & 0xFF);
  data[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
}

void WriteLe24(std::vector<uint8_t>& data, size_t offset, uint32_t value) {
  data[offset] = static_cast<uint8_t>(value & 0xFF);
  data[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
  data[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
}

std::vector<uint8_t> MakeMinimalV3RomBytes() {
  std::vector<uint8_t> rom(0x200000, 0x00);
  rom[OverworldCustomASMHasBeenApplied] = 0x03;
  rom[OverworldCustomMainPaletteEnabled] = 0xFF;
  rom[OverworldCustomAnimatedGFXEnabled] = 0xFF;
  rom[OverworldCustomSubscreenOverlayEnabled] = 0xFF;
  rom[OverworldCustomTileGFXGroupEnabled] = 0xFF;
  for (int i = 0; i < kNumOverworldMaps; ++i) {
    rom[kOverworldMapParentIdExpanded + i] = static_cast<uint8_t>(i);
    rom[kOverworldScreenSize + i] = 0x00;
    WriteLe16(rom, OverworldCustomSubscreenOverlayArray + i * 2, 0x00FF);
  }
  return rom;
}

TEST(OverworldEventOverlayTest,
     DecodeVanillaBank0EStreamCoversOpcodesAndBounds) {
  std::vector<uint8_t> bytes(0x200000, 0x00);
  bytes[OverworldCustomASMHasBeenApplied] = 0xFF;  // Vanilla
  bytes[kOverlayData1] = 0x00;                     // Non-custom dispatcher

  // Map 0x04 -> $0E:8200 (PC 0x070200).
  WriteLe16(bytes, kOverlayPointers + 0x04 * 2, 0x8200);
  const std::vector<uint8_t> stream = {
      0xA9, 0x32, 0x0E,  // LDA #$0E32
      0x8D, 0x04, 0x20,  // STA $2004 -> index 2 (x=2, y=0)
      0x1A,              // INC A -> #$0E33
      0x8D, 0x04, 0x21,  // STA $2104 -> index 0x82 (x=2, y=2)
      0xA2, 0x40, 0x00,  // LDX #$0040
      0x9D, 0x00, 0x21,  // STA $2100,X -> $2140 -> index 0xA0 (x=32, y=2)
      0x60,              // RTS
  };
  std::copy(stream.begin(), stream.end(), bytes.begin() + 0x070200);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  const MapEventOverlay decoded = DecodeEventOverlayStream(rom, 0x04);
  EXPECT_FALSE(decoded.dirty);
  EXPECT_FALSE(decoded.has_unparsed_code);
  ASSERT_EQ(decoded.tiles.size(), 3u);
  EXPECT_EQ(decoded.tiles[0], (EventOverlayTile{2, 0, 0x0E32}));
  EXPECT_EQ(decoded.tiles[1], (EventOverlayTile{2, 2, 0x0E33}));
  EXPECT_EQ(decoded.tiles[2], (EventOverlayTile{32, 2, 0x0E33}));

  // Bounds safety for out-of-range maps.
  EXPECT_TRUE(DecodeEventOverlayStream(rom, -1).empty());
  EXPECT_TRUE(DecodeEventOverlayStream(rom, kNumOverworldMaps).empty());
  EXPECT_TRUE(DecodeEventOverlayStream(rom, 0xBF).empty());
}

TEST(OverworldEventOverlayTest, DecodeZScreamCustomTableBoundsAndRtl) {
  std::vector<uint8_t> bytes = MakeMinimalV3RomBytes();
  bytes[kOverlayData1] = 0x6B;

  // Initialize all 160 custom pointers to an empty RTL stream at $A4:8000.
  WriteLe24(bytes, kOverlayData2 + 0x9F * 3, 0xA48100);
  bytes[kExpandedOverlayPc] = 0x6B;
  const std::vector<uint8_t> last_map_stream = {
      0xA9, 0x45, 0x02,  // LDA #$0245
      0x8D, 0xFE, 0x3F,  // STA $3FFE -> index 4095 -> (x=63, y=63)
      0x6B,              // RTL
  };
  std::copy(last_map_stream.begin(), last_map_stream.end(),
            bytes.begin() + 0x120100);

  // Poison past $77857 (slot 0xA0) to confirm bounds check rejects >= 0xA0.
  WriteLe24(bytes, kOverlayData2 + 0xA0 * 3, 0xA48100);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  const MapEventOverlay last = DecodeEventOverlayStream(rom, 0x9F);
  EXPECT_FALSE(last.has_unparsed_code);
  ASSERT_EQ(last.tiles.size(), 1u);
  EXPECT_EQ(last.tiles[0], (EventOverlayTile{63, 63, 0x0245}));

  EXPECT_TRUE(DecodeEventOverlayStream(rom, 0xA0).empty());
}

TEST(OverworldEventOverlayTest,
     LoadOverlayLoadsEventOverlaysOnV3CustomOverworldIndependently) {
  std::vector<uint8_t> bytes = MakeMinimalV3RomBytes();
  bytes[kOverlayData1] = 0x6B;
  WriteLe16(bytes, OverworldCustomSubscreenOverlayArray + 0x05 * 2, 0x0095);

  const uint32_t snes_stream = PcToSnes(kExpandedOverlayPc + 0x20);
  WriteLe24(bytes, kOverlayData2 + 0x05 * 3, snes_stream);
  const std::vector<uint8_t> stream = {
      0xA9, 0x10, 0x01,  // LDA #$0110
      0x8D, 0x12, 0x22,  // STA $2212 -> index 0x109 -> (x=9, y=4)
      0x6B,
  };
  std::copy(stream.begin(), stream.end(),
            bytes.begin() + kExpandedOverlayPc + 0x20);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  OverworldMap map(0x05, &rom);
  ASSERT_TRUE(map.LoadOverlay().ok());
  EXPECT_EQ(map.subscreen_overlay(), 0x0095);
  EXPECT_TRUE(map.has_overlay());
  EXPECT_FALSE(map.event_overlay().dirty);
  ASSERT_EQ(map.event_overlay().size(), 1u);
  EXPECT_EQ(map.event_overlay().tiles[0], (EventOverlayTile{9, 4, 0x0110}));
}

TEST(OverworldEventOverlayTest, EncodeRoundTripAndUnparsedPreservation) {
  MapEventOverlay overlay;
  // Insert out of canonical order, include +1 and repeated Tile16 IDs.
  overlay.SetTile(5, 3, 0x0101);
  overlay.SetTile(4, 1, 0x0100);
  overlay.SetTile(6, 3, 0x0101);

  const std::vector<uint8_t> encoded = EncodeEventOverlayStream(overlay);
  // Canonical order: (4,1)=0x0100, (5,3)=0x0101 (via INC A), (6,3)=0x0101
  // (reusing accumulator), trailing 0x6B.
  ASSERT_FALSE(encoded.empty());
  EXPECT_EQ(encoded.back(), 0x6B);
  EXPECT_NE(std::find(encoded.begin(), encoded.end(), 0x1A), encoded.end());

  std::vector<uint8_t> bytes = MakeMinimalV3RomBytes();
  bytes[kOverlayData1] = 0x6B;
  WriteLe24(bytes, kOverlayData2 + 0x02 * 3, PcToSnes(kExpandedOverlayPc));
  std::copy(encoded.begin(), encoded.end(), bytes.begin() + kExpandedOverlayPc);

  // Unknown opcode (JSL $018000 : RTL) at map 0x06.
  const std::vector<uint8_t> unparsed_stream = {0x22, 0x00, 0x80, 0x01, 0x6B};
  WriteLe24(bytes, kOverlayData2 + 0x06 * 3,
            PcToSnes(kExpandedOverlayPc + 0x80));
  std::copy(unparsed_stream.begin(), unparsed_stream.end(),
            bytes.begin() + kExpandedOverlayPc + 0x80);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  const MapEventOverlay roundtrip = DecodeEventOverlayStream(rom, 0x02);
  EXPECT_FALSE(roundtrip.has_unparsed_code);
  EXPECT_EQ(roundtrip.tiles, overlay.tiles);

  const MapEventOverlay unparsed = DecodeEventOverlayStream(rom, 0x06);
  EXPECT_TRUE(unparsed.has_unparsed_code);
  EXPECT_FALSE(unparsed.dirty);
  EXPECT_EQ(unparsed.raw_bytes, unparsed_stream);
  EXPECT_EQ(SerializeEventOverlayMapBytes(unparsed), unparsed_stream);
}

TEST(OverworldEventOverlayTest,
     SaveMapOverlaysDirtyOnlyAndExpandedPersistence) {
  std::vector<uint8_t> bytes = MakeMinimalV3RomBytes();
  bytes[kOverlayData1] = 0x6B;
  for (int m = 0; m < kNumOverworldMaps; ++m) {
    WriteLe24(bytes, kOverlayData2 + m * 3, PcToSnes(kExpandedOverlayPc));
  }
  bytes[kExpandedOverlayPc] = 0x6B;

  const std::vector<uint8_t> unparsed_stream = {0xC2, 0x30, 0x8F, 0x10,
                                                0x20, 0x7E, 0x6B};
  WriteLe24(bytes, kOverlayData2 + 0x06 * 3,
            PcToSnes(kExpandedOverlayPc + 0x40));
  std::copy(unparsed_stream.begin(), unparsed_stream.end(),
            bytes.begin() + kExpandedOverlayPc + 0x40);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  Overworld ow(&rom);
  OverworldModelTestPeer::InitializeMapSlots(ow, kNumOverworldMaps);
  for (int m = 0; m < kNumOverworldMaps; ++m) {
    ow.mutable_overworld_map(m)->set_event_overlay(
        DecodeEventOverlayStream(rom, m));
  }

  // No dirty maps -> SaveMapOverlays must not overwrite code/table/expanded.
  const std::vector<uint8_t> before_save = rom.vector();
  ASSERT_TRUE(ow.SaveMapOverlays().ok());
  EXPECT_EQ(rom.vector(), before_save);

  // Dirty edit on map 0x03 -> saves edited stream + preserves unparsed 0x06.
  EXPECT_TRUE(ow.mutable_overworld_map(0x03)->mutable_event_overlay()->SetTile(
      12, 8, 0x0ABC, /*mark_dirty=*/true));
  ASSERT_TRUE(ow.SaveMapOverlays().ok());
  EXPECT_FALSE(ow.overworld_map(0x03)->event_overlay().dirty);
  EXPECT_EQ(rom[kOverlayData1], 0x6B);

  const MapEventOverlay reloaded_03 = DecodeEventOverlayStream(rom, 0x03);
  ASSERT_EQ(reloaded_03.size(), 1u);
  EXPECT_EQ(reloaded_03.tiles[0], (EventOverlayTile{12, 8, 0x0ABC}));

  const MapEventOverlay reloaded_06 = DecodeEventOverlayStream(rom, 0x06);
  EXPECT_TRUE(reloaded_06.has_unparsed_code);
  EXPECT_EQ(reloaded_06.raw_bytes, unparsed_stream);
}

TEST(OverworldEventOverlayTest, SubscreenLayerPlacementRouting) {
  EXPECT_TRUE(ResolveSubscreenLayerIsBackground(
      0x0094, SubscreenLayerPlacement::kAuto));
  EXPECT_TRUE(ResolveSubscreenLayerIsBackground(
      0x0095, SubscreenLayerPlacement::kAuto));
  EXPECT_TRUE(ResolveSubscreenLayerIsBackground(
      0x0096, SubscreenLayerPlacement::kAuto));
  EXPECT_TRUE(ResolveSubscreenLayerIsBackground(
      0x009C, SubscreenLayerPlacement::kAuto));

  EXPECT_FALSE(ResolveSubscreenLayerIsBackground(
      0x0093, SubscreenLayerPlacement::kAuto));
  EXPECT_FALSE(ResolveSubscreenLayerIsBackground(
      0x0097, SubscreenLayerPlacement::kAuto));
  EXPECT_FALSE(ResolveSubscreenLayerIsBackground(
      0x009D, SubscreenLayerPlacement::kAuto));
  EXPECT_FALSE(ResolveSubscreenLayerIsBackground(
      0x009E, SubscreenLayerPlacement::kAuto));
  EXPECT_FALSE(ResolveSubscreenLayerIsBackground(
      0x009F, SubscreenLayerPlacement::kAuto));

  // Explicit overrides invert auto classification cleanly.
  EXPECT_TRUE(ResolveSubscreenLayerIsBackground(
      0x009E, SubscreenLayerPlacement::kBackground));
  EXPECT_FALSE(ResolveSubscreenLayerIsBackground(
      0x0095, SubscreenLayerPlacement::kForeground));
}

TEST(OverworldEventOverlayTest, UndoActionRestoresOverlayTilesAndDirtyState) {
  MapEventOverlay before;
  before.dirty = false;
  MapEventOverlay after = before;
  after.SetTile(4, 5, 0x0123, /*mark_dirty=*/true);

  MapEventOverlay live = after;
  editor::UndoManager undo_mgr;
  undo_mgr.Push(std::make_unique<editor::OverworldEventOverlayAction>(
      0x03, before, after, [&live](int map_id, const MapEventOverlay& state) {
        EXPECT_EQ(map_id, 0x03);
        live = state;
      }));

  EXPECT_EQ(live.size(), 1u);
  EXPECT_TRUE(live.dirty);
  ASSERT_TRUE(undo_mgr.Undo().ok());
  EXPECT_TRUE(live.empty());
  EXPECT_FALSE(live.dirty);
  ASSERT_TRUE(undo_mgr.Redo().ok());
  ASSERT_EQ(live.size(), 1u);
  EXPECT_EQ(live.tiles[0], (EventOverlayTile{4, 5, 0x0123}));
  EXPECT_TRUE(live.dirty);
}

TEST(OverworldEventOverlayTest,
     EditorEventOverlayEditDoesNotMutateBaseTerrain) {
  std::vector<uint8_t> bytes = MakeMinimalV3RomBytes();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  editor::OverworldEditor editor(&rom);
  OverworldModelTestPeer::InitializeMapSlots(editor.overworld(),
                                             kNumOverworldMaps);
  OverworldModelTestPeer::SetLoaded(editor.overworld(), true);
  for (int world = 0; world < 3; ++world) {
    editor.overworld().GetMapTiles(world).assign(
        256, std::vector<uint16_t>(256, 0x0022));
  }
  const auto baseline_tiles = editor.overworld().GetMapTiles(0);

  editor.SetEventOverlayEditMode(true);
  EXPECT_TRUE(editor.event_overlay_edit_mode());
  EXPECT_TRUE(editor.event_overlay_preview_enabled());

  ASSERT_TRUE(editor.PaintEventOverlayTileAtWorld(0, 5, 7, 0x0345).ok());
  editor.FinalizeEventOverlayEdit();
  EXPECT_EQ(editor.overworld().GetMapTiles(0), baseline_tiles);
  EXPECT_EQ(editor.LookupEventOverlayTileAtWorld(0, 5, 7),
            std::optional<uint16_t>(0x0345));

  ASSERT_TRUE(editor.EraseEventOverlayTileAtWorld(0, 5, 7).ok());
  editor.FinalizeEventOverlayEdit();
  EXPECT_FALSE(editor.LookupEventOverlayTileAtWorld(0, 5, 7).has_value());
  EXPECT_EQ(editor.overworld().GetMapTiles(0), baseline_tiles);
}

TEST(OverworldEventOverlayTest, RealRomReadOnlyDecodeCheck) {
  const char* env_path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!env_path || !std::filesystem::exists(env_path)) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to inspect a real expanded ROM";
  }

  std::ifstream file(env_path, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  int non_empty_maps = 0;
  for (int map_id = 0; map_id < kNumOverworldMaps; ++map_id) {
    const MapEventOverlay overlay = DecodeEventOverlayStream(rom, map_id);
    EXPECT_FALSE(overlay.has_unparsed_code) << "Map 0x" << std::hex << map_id;
    EXPECT_FALSE(overlay.dirty);
    for (const auto& tile : overlay.tiles) {
      EXPECT_LT(tile.x, kEventOverlayGridSize);
      EXPECT_LT(tile.y, kEventOverlayGridSize);
    }
    if (!overlay.empty()) {
      ++non_empty_maps;
    }
  }
  EXPECT_GT(non_empty_maps, 0);
}

}  // namespace
}  // namespace yaze::zelda3
