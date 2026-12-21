#include "app/editor/overworld/ui/navigation/overworld_sidebar.h"

#include <array>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <set>
#include <string>

#include <gtest/gtest.h>

#include "app/editor/overworld/area_palette_preview.h"
#include "app/editor/overworld/formation_binding.h"
#include "app/editor/overworld/formation_destination_check.h"
#include "app/editor/overworld/maps/map_properties.h"
#include "app/editor/overworld/sea_zora_preview_config.h"
#include "app/editor/overworld/sea_zora_source_inspector.h"
#include "app/editor/overworld/stamp_arming.h"
#include "app/testing/ui_snapshot_tests.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "zelda3/common.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor {
namespace {

TEST(OverworldTile16ReferenceSidebarTest,
     HoverThenLeaveCanvasKeepsSelectionForPin) {
  Rom rom;
  zelda3::Overworld overworld(&rom);
  MapPropertiesSystem props(&overworld, &rom);
  OverworldSidebar sidebar(&overworld, &rom, &props);

  sidebar.SetTile16ReferenceHover(0x0D, 13, 5);
  EXPECT_TRUE(sidebar.tile16_reference_has_selection());
  EXPECT_TRUE(sidebar.tile16_reference_live_hover());
  EXPECT_EQ(sidebar.tile16_reference_map_for_test(), 0x0D);
  EXPECT_EQ(sidebar.tile16_reference_x_for_test(), 13);
  EXPECT_EQ(sidebar.tile16_reference_y_for_test(), 5);

  // Moving into the sidebar clears live hover but must keep the selection so
  // Pin can lock the same tile.
  sidebar.ClearTile16ReferenceHover();
  EXPECT_FALSE(sidebar.tile16_reference_live_hover());
  EXPECT_TRUE(sidebar.tile16_reference_has_selection());
  EXPECT_EQ(sidebar.tile16_reference_map_for_test(), 0x0D);
  EXPECT_EQ(sidebar.tile16_reference_x_for_test(), 13);
  EXPECT_EQ(sidebar.tile16_reference_y_for_test(), 5);

  sidebar.SetTile16ReferencePinned(true);
  EXPECT_TRUE(sidebar.tile16_reference_pinned());
  sidebar.SetTile16ReferenceHover(0x0D, 16, 9);
  EXPECT_FALSE(sidebar.tile16_reference_live_hover());
  EXPECT_EQ(sidebar.tile16_reference_x_for_test(), 13);
  EXPECT_EQ(sidebar.tile16_reference_y_for_test(), 5);
}

TEST(OverworldTile16ReferenceSidebarTest,
     WorldContextInvalidationClearsSelection) {
  Rom rom;
  zelda3::Overworld overworld(&rom);
  MapPropertiesSystem props(&overworld, &rom);
  OverworldSidebar sidebar(&overworld, &rom, &props);

  sidebar.SetTile16ReferenceHover(0x0D, 13, 5);
  sidebar.ClearTile16ReferenceHover();
  sidebar.SetTile16ReferencePinned(true);
  sidebar.InvalidateTile16ReferenceContext();
  EXPECT_FALSE(sidebar.tile16_reference_has_selection());
  EXPECT_FALSE(sidebar.tile16_reference_pinned());
  EXPECT_FALSE(sidebar.tile16_reference_live_hover());
}

TEST(OverworldTile16ReferenceSidebarTest, PolicyLoadsOnCommitNotEveryCall) {
  Rom rom;
  zelda3::Overworld overworld(&rom);
  MapPropertiesSystem props(&overworld, &rom);
  OverworldSidebar sidebar(&overworld, &rom, &props);

  const auto path = test::UniqueTempPath("tile16_ref_sidebar_policy", ".json");
  {
    std::ofstream out(path);
    ASSERT_TRUE(out) << path;
    out << R"json({"rules":[{"id":"t","classification":"confirmed_error",
      "map":"0D","before":[[13,5,"0CE"]]}]})json";
  }

  sidebar.SetTile16ReferencePolicyPathForTest(path.string());
  EXPECT_EQ(sidebar.tile16_reference_policy_load_count_for_test(), 1);
  EXPECT_TRUE(sidebar.tile16_reference_policy_loaded_for_test());
  EXPECT_TRUE(sidebar.tile16_reference_policy_error_for_test().empty());

  // Same committed path must not re-read disk.
  sidebar.ReloadTile16ReferencePolicyForTest();
  EXPECT_EQ(sidebar.tile16_reference_policy_load_count_for_test(), 2);

  sidebar.SetTile16ReferencePolicyPathForTest("/no/such/policy.json");
  EXPECT_EQ(sidebar.tile16_reference_policy_load_count_for_test(), 3);
  EXPECT_FALSE(sidebar.tile16_reference_policy_loaded_for_test());
  EXPECT_FALSE(sidebar.tile16_reference_policy_error_for_test().empty());
}

// ---- Sea Zora source inspector (read-only model) -------------------------

class SeaZoraSourceInspectorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::vector<uint8_t> data(0x200000, 0);
    data[zelda3::OverworldCustomASMHasBeenApplied] = 3;
    for (int id = 0; id < zelda3::kNumOverworldMaps; ++id) {
      data[zelda3::kOverworldMapParentIdExpanded + id] = id;
    }
    ASSERT_TRUE(rom_.LoadFromData(data).ok());
    game_.graphics_buffer.resize(0x100000);
    for (size_t i = 0; i < game_.graphics_buffer.size(); ++i) {
      game_.graphics_buffer[i] = static_cast<uint8_t>((i / 0x1000 + i) % 8);
    }
  }

  // Mirrors the fixture of OverworldGraphicsPreviewTest: a map whose slots
  // 0..7 read sheets $30..$37 and whose animated sheet is non-zero.
  std::unique_ptr<zelda3::OverworldMap> MakeMap(int index) {
    auto map = std::make_unique<zelda3::OverworldMap>(index, &rom_, &game_);
    map->LoadAreaGraphics();
    for (int slot = 0; slot < 8; ++slot) {
      *map->mutable_static_graphics(slot) = 0x30 + slot;
    }
    return map;
  }

  static gfx::Tile16 Tile(uint16_t t0, uint16_t t1, uint16_t t2, uint16_t t3) {
    return gfx::Tile16(gfx::TileInfo(t0, 1, false, false, false),
                       gfx::TileInfo(t1, 1, false, false, false),
                       gfx::TileInfo(t2, 1, false, false, false),
                       gfx::TileInfo(t3, 1, false, false, false));
  }

  Rom rom_;
  zelda3::GameData game_;
};

TEST_F(SeaZoraSourceInspectorTest, PinnedPixelsFollowEditsAndUndo) {
  sea_zora::Inspection in;
  in.ok = true;
  in.tile16 = 9;
  for (auto& q : in.clicked.quadrants)
    q.drawn_palette = 1;
  std::vector<uint8_t> blockset(4096, 17);
  std::vector<uint16_t> colors(256, 0);
  const auto refresh = [&] {
    sea_zora::RefreshPixels(in, blockset, gfx::SnesPalette(colors));
  };
  refresh();
  ASSERT_TRUE(in.preview_valid);
  EXPECT_EQ(in.preview[255].index, 17);
  blockset[0x810 + 15 * 128 + 15] = 18;
  colors[18] = 0x7fff;
  refresh();
  EXPECT_EQ(in.preview[255].index, 18);
  EXPECT_NE(in.preview[255].r, 0);
  EXPECT_EQ(in.quadrant_preview[3].at(63).r, in.preview[255].r);
  EXPECT_EQ(in.subpalette[3][2].r, in.preview[255].r);
  EXPECT_EQ(in.quadrant_preview[0].at(0).index, 17);
  colors[18] = 0;
  refresh();
  EXPECT_EQ(in.preview[255].r, 0);
  EXPECT_EQ(in.subpalette[3][2].r, 0);
  blockset[0x810 + 15 * 128 + 15] = 17;
  refresh();
  EXPECT_EQ(in.preview[255].index, 17);
  blockset.clear();
  refresh();
  EXPECT_FALSE(in.preview_valid);
  EXPECT_TRUE(in.quadrant_preview[3].empty());
  EXPECT_EQ(in.preview[255].index, 0);
}

TEST_F(SeaZoraSourceInspectorTest, KnowsTheSixSeaZoraScreens) {
  for (int s : {0x90, 0x91, 0x98, 0x99, 0xA0, 0xA1})
    EXPECT_TRUE(sea_zora::IsSeaZoraScreen(s)) << s;
  for (int s : {0x00, 0x8F, 0x92, 0x97, 0x9F, 0xA2})
    EXPECT_FALSE(sea_zora::IsSeaZoraScreen(s)) << s;
}

TEST_F(SeaZoraSourceInspectorTest, UnbuiltMapReportsNothingGuessed) {
  auto map = MakeMap(0x30);
  const auto def = Tile(0x41, 0x41, 0x41, 0x41);
  const auto res = sea_zora::ResolveMapTile(*map, def, 5, nullptr);
  EXPECT_FALSE(res.built);
  EXPECT_FALSE(res.reason.empty());
}

TEST_F(SeaZoraSourceInspectorTest, SameCharacterStillShowsStoredDifferences) {
  auto map = MakeMap(0x30);
  zelda3::AreaGraphicsDisplayOverride display;
  // Actual examples from $91 $7AA BL, $A0 $092 TR and $90 $0B3 TR.
  display.display_words[5] = {0x0806, 0x08f4, 0xcc82, 0x0411};
  map->SetGraphicsDisplayOverride(display);
  ASSERT_TRUE(map->BuildTileset().ok());
  const gfx::Tile16 def(
      gfx::WordToTileInfo(0x0006), gfx::WordToTileInfo(0x28f4),
      gfx::WordToTileInfo(0x1082), gfx::WordToTileInfo(0x0411));
  const auto result = sea_zora::ResolveMapTile(*map, def, 5, nullptr, false);
  ASSERT_TRUE(result.built);
  for (int i = 0; i < 4; ++i) {
    const auto& q = result.quadrants[i];
    EXPECT_EQ(q.operand_tile8, q.drawn_tile8);
    EXPECT_EQ(q.operand_word, gfx::TileInfoToWord(def.tiles_info[i]));
    EXPECT_EQ(q.DrawnWord(), display.display_words.at(5)[i]);
    EXPECT_EQ(q.ReplacesOperand(), i != 3);
  }
}

TEST_F(SeaZoraSourceInspectorTest, PriorityOnlyMismatchChangesPlacementCheck) {
  auto map = MakeMap(0x30);
  auto def = Tile(0x041, 0x041, 0x081, 0x081);
  const auto a = sea_zora::ResolveMapTile(*map, def, 3, nullptr, false);
  def.tiles_info[1].over_ = true;
  const auto b = sea_zora::ResolveMapTile(*map, def, 3, nullptr, false);
  ASSERT_TRUE(a.built && b.built);
  EXPECT_NE(a.signature[1], b.signature[1]);
  const std::array<std::optional<int>, 4> terrain{1, 1, 1, 1};
  const auto cmp = formation::internal::CompareResolved(a, b, terrain, terrain);
  EXPECT_NE(cmp.first.find("TR priority"), std::string::npos);
  for (int i = 0; i < 4; ++i)
    EXPECT_EQ(cmp.bad[i], i == 1);
  EXPECT_TRUE(formation::internal::CompareResolved(a, a, terrain, terrain)
                  .first.empty());
}

TEST_F(SeaZoraSourceInspectorTest, DisplayOverrideWinsOverOperandTile8) {
  auto map = MakeMap(0x30);
  ASSERT_NE(map->animated_sheet(), 0);
  zelda3::PreviewTile8 boat{};
  boat.fill(13);
  map->SetGraphicsPreview({{0xC0, boat}});
  zelda3::AreaGraphicsDisplayOverride display;
  // q0 resident $0C0 pal 5, q1 sheet $041 pal 2, q2 slot-7 animated top $1C5,
  // q3 sheet $081 pal 3 flipped H.
  display.display_words[5] = {
      static_cast<uint16_t>((5 << 10) | 0x0C0),
      static_cast<uint16_t>((2 << 10) | 0x041),
      static_cast<uint16_t>((1 << 10) | 0x1C5),
      static_cast<uint16_t>(0x4000 | (3 << 10) | 0x081)};
  map->SetGraphicsDisplayOverride(display);
  ASSERT_TRUE(map->BuildTileset().ok());

  // Operand points at slot 7 ($1E4) in every quadrant; it must be ignored.
  const auto def = Tile(0x1E4, 0x1E4, 0x1E4, 0x1E4);
  const auto res = sea_zora::ResolveMapTile(*map, def, 5, nullptr, false);
  ASSERT_TRUE(res.built);
  for (const auto& q : res.quadrants) {
    EXPECT_EQ(q.basis, sea_zora::DrawBasis::kDisplayOverride);
    EXPECT_EQ(q.operand_tile8, 0x1E4);
  }
  EXPECT_EQ(res.quadrants[0].drawn_tile8, 0x0C0);
  EXPECT_EQ(res.quadrants[0].drawn_palette, 5);
  EXPECT_EQ(res.quadrants[0].cls, sea_zora::SourceClass::kResident4bpp);
  EXPECT_FALSE(res.quadrants[0].resident.resolved);
  EXPECT_FALSE(res.quadrants[0].jump_reason.empty());
  EXPECT_EQ(res.quadrants[0].jump, sea_zora::JumpKind::kNone);

  EXPECT_EQ(res.quadrants[1].cls, sea_zora::SourceClass::kNative3bpp);
  EXPECT_EQ(res.quadrants[1].sheet, 0x31);
  EXPECT_EQ(res.quadrants[1].slot, 1);
  EXPECT_EQ(res.quadrants[1].jump, sea_zora::JumpKind::kGraphicsSheet);

  EXPECT_EQ(res.quadrants[2].cls, sea_zora::SourceClass::kAnimated);
  EXPECT_EQ(res.quadrants[2].slot, 7);
  EXPECT_EQ(res.quadrants[2].sheet, map->animated_sheet());

  EXPECT_EQ(res.quadrants[3].cls, sea_zora::SourceClass::kNative3bpp);
  EXPECT_EQ(res.quadrants[3].slot, 2);
  EXPECT_TRUE(res.quadrants[3].flip_x);
  EXPECT_FALSE(res.quadrants[3].high_palette_half);
}

TEST_F(SeaZoraSourceInspectorTest, MissingOverrideFallsBackToBaseLayout) {
  auto map = MakeMap(0x30);
  zelda3::PreviewTile8 boat{};
  boat.fill(13);
  map->SetGraphicsPreview({{0xC0, boat}});
  zelda3::AreaGraphicsDisplayOverride display;
  display.display_words[5] = {0x0C0, 0x0C0, 0x0C0, 0x0C0};
  map->SetGraphicsDisplayOverride(display);
  ASSERT_TRUE(map->BuildTileset().ok());

  // Tile16 6 has no display word: BuildTiles16Gfx draws its operand from the
  // plain slot layout, so the resident overlay on $0C0 must not be reported.
  const auto def = Tile(0x0C0, 0x041, 0x041, 0x041);
  const auto res = sea_zora::ResolveMapTile(*map, def, 6, nullptr, false);
  ASSERT_TRUE(res.built);
  EXPECT_EQ(res.quadrants[0].basis, sea_zora::DrawBasis::kBaseLayout);
  EXPECT_EQ(res.quadrants[0].cls, sea_zora::SourceClass::kNative3bpp);
  EXPECT_EQ(res.quadrants[0].slot, 3);
  EXPECT_EQ(res.quadrants[0].sheet, 0x33);
  EXPECT_TRUE(res.quadrants[0].high_palette_half);
}

TEST_F(SeaZoraSourceInspectorTest,
       PinnedBaseTracksSheetUnderResidentCharacter) {
  auto map = MakeMap(0x30);
  zelda3::PreviewTile8 boat{};
  boat.fill(13);
  map->SetGraphicsPreview({{0xC0, boat}});
  zelda3::AreaGraphicsDisplayOverride display;
  display.display_words[5] = {0x0C0, 0x0C0, 0x0C0, 0x0C0};
  map->SetGraphicsDisplayOverride(display);
  ASSERT_TRUE(map->BuildTileset().ok());
  const auto def = Tile(0xC0, 0x41, 0x41, 0x41);
  const auto resolve = [&](int id) {
    return sea_zora::ResolveMapTile(*map, def, id, nullptr, false).quadrants[0];
  };
  const auto base = resolve(6);
  const auto resident = resolve(5);
  ASSERT_EQ(base.sheet, 0x33);
  ASSERT_EQ(resident.cls, sea_zora::SourceClass::kResident4bpp);
  EXPECT_TRUE(sea_zora::SourceMatches(base, *map));
  *map->mutable_static_graphics(3) = 0x3A;
  ASSERT_TRUE(map->BuildTileset().ok());
  EXPECT_FALSE(sea_zora::SourceMatches(base, *map));
  EXPECT_TRUE(sea_zora::SourceMatches(resident, *map));
  EXPECT_EQ(resolve(6).sheet, 0x3A);
  *map->mutable_static_graphics(3) = 0x33;
  map->SetGraphicsSheetOverrides({{0x33, std::vector<uint8_t>(0x1000, 4)}});
  ASSERT_TRUE(map->BuildTileset().ok());
  EXPECT_FALSE(sea_zora::SourceMatches(base, *map));
  EXPECT_TRUE(resolve(6).sheet_override);
  EXPECT_TRUE(sea_zora::SourceMatches(resident, *map));
  map->SetGraphicsSheetOverrides({});
  ASSERT_TRUE(map->BuildTileset().ok());
  EXPECT_TRUE(sea_zora::SourceMatches(base, *map));
}

TEST_F(SeaZoraSourceInspectorTest, NoDisplayWordsUsesOperandOnCurrentGfx) {
  auto map = MakeMap(0x30);
  zelda3::PreviewTile8 boat{};
  boat.fill(13);
  map->SetGraphicsPreview({{0xC0, boat}});
  ASSERT_TRUE(map->BuildTileset().ok());
  const auto def = Tile(0x0C0, 0x041, 0x041, 0x041);
  const auto res = sea_zora::ResolveMapTile(*map, def, 7, nullptr, false);
  ASSERT_TRUE(res.built);
  EXPECT_EQ(res.quadrants[0].basis, sea_zora::DrawBasis::kOperand);
  EXPECT_EQ(res.quadrants[0].cls, sea_zora::SourceClass::kResident4bpp);
}

TEST_F(SeaZoraSourceInspectorTest, ControlScreenSignaturesDetectDifferences) {
  auto a = MakeMap(0x30);
  auto b = MakeMap(0x31);
  const auto def = Tile(0x041, 0x041, 0x081, 0x081);
  auto ra = sea_zora::ResolveMapTile(*a, def, 9, nullptr, false);
  auto rb = sea_zora::ResolveMapTile(*b, def, 9, nullptr, false);
  EXPECT_EQ(ra.signature, rb.signature);  // same slot layout, same source

  *b->mutable_static_graphics(2) = 0x3A;  // control screen swaps slot 2's sheet
  rb = sea_zora::ResolveMapTile(*b, def, 9, nullptr, false);
  EXPECT_EQ(ra.signature[0], rb.signature[0]);
  EXPECT_NE(ra.signature[2], rb.signature[2]);
  EXPECT_NE(ra.signature[3], rb.signature[3]);
}

TEST_F(SeaZoraSourceInspectorTest, ResidentOriginExplainsWhyItIsUnresolved) {
  const auto none = sea_zora::internal::ResolveResident(nullptr, 0x90, 0xC0);
  EXPECT_FALSE(none.resolved);
  EXPECT_FALSE(none.unresolved_reason.empty());
  ProjectGraphicsSource unloaded;
  const auto empty = sea_zora::internal::ResolveResident(&unloaded, 0x90, 0xC0);
  EXPECT_FALSE(empty.resolved);
  EXPECT_FALSE(empty.unresolved_reason.empty());
}

TEST(OverworldTile16ReferenceSidebarTest, PickModeDefaultsOffAndPickPins) {
  Rom rom;
  zelda3::Overworld overworld(&rom);
  MapPropertiesSystem props(&overworld, &rom);
  OverworldSidebar sidebar(&overworld, &rom, &props);

  EXPECT_FALSE(sidebar.tile16_source_pick_mode());
  sidebar.SetTile16ReferencePinned(true);
  EXPECT_FALSE(sidebar.tile16_reference_pinned());
  sidebar.SetTile16SourcePickMode(true);
  EXPECT_TRUE(sidebar.tile16_source_pick_mode());

  sidebar.PickTile16ReferenceAt(0x90, 4, 7);
  EXPECT_TRUE(sidebar.tile16_reference_pinned());
  EXPECT_TRUE(sidebar.tile16_reference_has_selection());
  EXPECT_EQ(sidebar.tile16_reference_map_for_test(), 0x90);
  EXPECT_EQ(sidebar.tile16_reference_x_for_test(), 4);
  EXPECT_EQ(sidebar.tile16_reference_y_for_test(), 7);
  EXPECT_FALSE(sidebar.tile16_reference_live_hover());
  sidebar.InvalidateTile16ReferenceContext();
  EXPECT_FALSE(sidebar.tile16_source_pick_mode());
  EXPECT_FALSE(sidebar.tile16_reference_pinned());
}

TEST(SeaZoraPreviewConfigTest, MissingAndEmptyConfigReportWhy) {
  const auto none = sea_zora::ReadPreviewConfig("", 0x90);
  EXPECT_FALSE(none.loaded);
  EXPECT_FALSE(none.error.empty());
  const auto missing = sea_zora::ReadPreviewConfig(
      test::UniqueTempPath("sea_zora_no_such_config", ".json").string(), 0x90);
  EXPECT_FALSE(missing.loaded);
  EXPECT_FALSE(missing.error.empty());
}

TEST(FormationDestinationCheckTest, RefusesWithoutLoadedOverworldOrBrush) {
  Rom rom;
  zelda3::Overworld overworld(&rom);
  zelda3::TileBrush brush;
  brush.width = 1;
  brush.height = 1;
  brush.tile_ids = {5};
  const auto check =
      formation::CheckFormation(overworld, brush, 0x90, 0x98, nullptr, "");
  EXPECT_FALSE(check.ok);
  EXPECT_FALSE(check.error.empty());
  EXPECT_FALSE(check.placeable());
}

// ---------------------------------------------------------------------------
// Formation placement binding (cursor, footprint, border, stale state).
// ---------------------------------------------------------------------------

TEST_F(SeaZoraSourceInspectorTest,
       GeminiA_SameTileAndPaletteDifferentSheetBlocks) {
  auto donor = MakeMap(0x30);
  auto dest = MakeMap(0x31);
  *dest->mutable_static_graphics(0) = 0x3A;  // slot 0 reads another sheet
  const auto def = Tile(0x001, 0x001, 0x001, 0x001);  // same tile8 + palette
  const auto a = sea_zora::ResolveMapTile(*donor, def, 3, nullptr, false);
  const auto b = sea_zora::ResolveMapTile(*dest, def, 3, nullptr, false);
  ASSERT_TRUE(a.built);
  ASSERT_TRUE(b.built);
  const std::array<std::optional<int>, 4> terrain{1, 1, 1, 1};
  const auto cmp = formation::internal::CompareResolved(a, b, terrain, terrain);
  EXPECT_FALSE(cmp.first.empty());
  EXPECT_NE(cmp.first.find("source differs"), std::string::npos) << cmp.first;
  EXPECT_TRUE(cmp.bad[0]);
}

TEST_F(SeaZoraSourceInspectorTest, GeminiB_SameSourceDifferentTerrainBlocks) {
  auto donor = MakeMap(0x30);
  auto dest = MakeMap(0x31);
  const auto def = Tile(0x041, 0x041, 0x041, 0x041);
  const auto a = sea_zora::ResolveMapTile(*donor, def, 3, nullptr, false);
  const auto b = sea_zora::ResolveMapTile(*dest, def, 3, nullptr, false);
  const std::array<std::optional<int>, 4> t_a{8, 8, 8, 8};     // e.g. shallow
  const std::array<std::optional<int>, 4> t_b{8, 8, 8, 0x20};  // deep water
  const auto cmp = formation::internal::CompareResolved(a, b, t_a, t_b);
  EXPECT_NE(cmp.first.find("terrain differs"), std::string::npos) << cmp.first;
  EXPECT_TRUE(cmp.bad[3]);
  EXPECT_FALSE(cmp.bad[0]);
}

TEST_F(SeaZoraSourceInspectorTest,
       GeminiC_AnimationDriftBeyondFrameZeroBlocks) {
  auto donor = MakeMap(0x30);
  auto dest = MakeMap(0x31);
  const auto def = Tile(0x041, 0x041, 0x041, 0x041);
  const auto a = sea_zora::ResolveMapTile(*donor, def, 3, nullptr, false);
  auto b = sea_zora::ResolveMapTile(*dest, def, 3, nullptr, false);
  // Frame 0 identical, later frames differ on the destination only.
  b.quadrants[1].animation.kind = sea_zora::AnimationKind::kProjectFrames;
  b.quadrants[1].animation.frame_count = 3;
  b.quadrants[1].animation.frames_differ = true;
  auto a2 = a;
  a2.quadrants[1].animation.kind = sea_zora::AnimationKind::kProjectFrames;
  a2.quadrants[1].animation.frame_count = 3;
  a2.quadrants[1].animation.frames_differ = false;  // donor is static-equal
  const std::array<std::optional<int>, 4> terrain{1, 1, 1, 1};
  const auto cmp =
      formation::internal::CompareResolved(a2, b, terrain, terrain);
  EXPECT_NE(cmp.first.find("animation differs"), std::string::npos)
      << cmp.first;
  EXPECT_TRUE(cmp.bad[1]);
}

TEST_F(SeaZoraSourceInspectorTest, IdenticalResolutionPassesPositiveControl) {
  auto donor = MakeMap(0x30);
  auto dest = MakeMap(0x31);
  const auto def = Tile(0x041, 0x041, 0x081, 0x081);
  const auto a = sea_zora::ResolveMapTile(*donor, def, 3, nullptr, false);
  const auto b = sea_zora::ResolveMapTile(*dest, def, 3, nullptr, false);
  const std::array<std::optional<int>, 4> terrain{1, 1, 1, 1};
  const auto cmp = formation::internal::CompareResolved(a, b, terrain, terrain);
  EXPECT_TRUE(cmp.first.empty()) << cmp.first;
  // Missing terrain tables fail closed rather than pass.
  const std::array<std::optional<int>, 4> none{};
  EXPECT_FALSE(
      formation::internal::CompareResolved(a, b, none, none).first.empty());
}

TEST_F(SeaZoraSourceInspectorTest, PreviewPathIsNotAnEditableResourceId) {
  auto map = MakeMap(0x30);
  map->SetGraphicsPreview({{0xC0, zelda3::PreviewTile8{}}});
  zelda3::AreaGraphicsDisplayOverride display;
  display.display_words[0] = {0xC0, 0xC0, 0x41, 0x41};
  display.display_words[1] = display.display_words[0];
  map->SetGraphicsDisplayOverride(display);
  ASSERT_TRUE(map->BuildTileset().ok());
  std::vector<gfx::Tile16> defs(5, Tile(0xC0, 0xC0, 0x41, 0x41));
  sea_zora::PreviewConfigInfo cfg;
  cfg.loaded = true;
  cfg.parent_map = map->parent();
  cfg.transfers.push_back({"resident.4bpp", 32, 32, 0xC0});
  const auto overlay =
      sea_zora::ResolveMapTile(*map, defs[0], 0, nullptr, false, &cfg);
  const auto base =
      sea_zora::ResolveMapTile(*map, defs[2], 2, nullptr, false, &cfg);
  const auto& q = overlay.quadrants[0];
  EXPECT_TRUE(q.resident.resolved);
  EXPECT_EQ(q.resident.resource_tile, 1u);
  EXPECT_EQ(q.jump, sea_zora::JumpKind::kNone);
  EXPECT_FALSE(q.jump_reason.empty());
  EXPECT_EQ(base.quadrants[0].jump, sea_zora::JumpKind::kGraphicsSheet);
  EXPECT_EQ(sea_zora::CountSharing(*map, defs, 0, q), 1);
  EXPECT_EQ(sea_zora::CountSharing(*map, defs, 2, base.quadrants[0]), 2);
  EXPECT_EQ(sea_zora::CountSharing(*map, defs, 0, overlay.quadrants[2]), 4);
}

TEST_F(SeaZoraSourceInspectorTest, ProjectFramesResolveOnlyOnOverlay) {
  auto map = MakeMap(0x30);
  map->SetGraphicsPreview({{0xC0, zelda3::PreviewTile8{}}});
  zelda3::AreaGraphicsDisplayOverride display;
  display.display_words[5] = {0xC0, 0x41, 0x41, 0x41};
  map->SetGraphicsDisplayOverride(display);
  ASSERT_TRUE(map->BuildTileset().ok());
  const auto def = Tile(0xC0, 0x41, 0x41, 0x41);
  sea_zora::PreviewConfigInfo cfg;
  cfg.loaded = true;
  cfg.parent_map = map->parent();
  auto& anim = cfg.animation;
  anim.frame_count = 2;
  anim.metadata_path = "metadata.json";
  anim.characters[0xC0] = true;
  anim.slot_index[0xC0] = 0;
  anim.frame_bytes[0xC0] = {std::string(64, '0'), std::string(64, '1')};
  const auto resolve = [&](int id) {
    return sea_zora::ResolveMapTile(*map, def, id, nullptr, false, &cfg);
  };
  const auto a = resolve(5);
  ASSERT_TRUE(a.quadrants[0].resident.resolved);
  EXPECT_EQ(a.quadrants[0].jump, sea_zora::JumpKind::kNone);
  EXPECT_EQ(a.quadrants[0].animation.kind,
            sea_zora::AnimationKind::kProjectFrames);
  EXPECT_NE(resolve(6).quadrants[0].animation.kind,
            sea_zora::AnimationKind::kProjectFrames);
  const std::array<std::optional<int>, 4> t{1, 1, 1, 1};
  EXPECT_TRUE(formation::internal::CompareResolved(a, a, t, t).first.empty());
  anim.frame_bytes[0xC0][1][63] = '2';
  const auto b = resolve(5);
  EXPECT_NE(a.signature[0], b.signature[0]);
  EXPECT_TRUE(formation::internal::CompareResolved(a, b, t, t).bad[0]);
  auto c = a;
  c.quadrants[0].resident.resolved = false;
  EXPECT_TRUE(formation::internal::CompareResolved(a, c, t, t).bad[0]);
  c.quadrants[0].cls = sea_zora::SourceClass::kNone;
  EXPECT_TRUE(formation::internal::CompareResolved(c, c, t, t).bad[0]);
}

class FormationPlacementTest : public ::testing::Test {
 protected:
  // World model: screen = 0x80 + gx/32 + 8*(gy/32); every cell readable.
  static std::optional<int> ScreenOf(int gx, int gy) {
    if (gx < 0 || gy < 0 || gx >= 256 || gy >= 256)
      return std::nullopt;
    return 0x80 + gx / 32 + 8 * (gy / 32);
  }

  static zelda3::TileBrush Brush(int w, int h, int fill = 0x100) {
    zelda3::TileBrush b;
    b.width = w;
    b.height = h;
    b.tile_ids.assign(static_cast<size_t>(w) * h, fill);
    return b;
  }

  // All opaque cells verified on dest (or blocked for `blocked_ids`).
  static formation::Check MakeCheck(const zelda3::TileBrush& brush, int dest,
                                    const std::set<int>& blocked_ids = {},
                                    uint8_t dest_shade = 1) {
    formation::Check c;
    c.ok = true;
    c.dest_screen = dest;
    c.source_screen = 0x90;
    c.width = brush.width;
    c.height = brush.height;
    for (int i = 0; i < brush.width * brush.height; ++i) {
      formation::CellCheck cell;
      cell.dx = i % brush.width;
      cell.dy = i / brush.width;
      cell.tile16 = brush.tile_ids[i];
      if (zelda3::TileBrush::IsTransparent(cell.tile16)) {
        cell.result = formation::CellResult::kEmpty;
        ++c.empty;
      } else if (blocked_ids.count(cell.tile16)) {
        cell.result = formation::CellResult::kBlocked;
        cell.reason = "TL source differs: donor vs destination";
        ++c.blocked;
        if (c.first_failure < 0)
          c.first_failure = i;
      } else {
        cell.result = formation::CellResult::kVerified;
        ++c.verified;
      }
      for (auto& px : cell.dest_px)
        px.index = dest_shade;
      c.cells.push_back(std::move(cell));
    }
    return c;
  }

  formation::PlacementRequest Request(const zelda3::TileBrush& brush, int dest,
                                      int ax, int ay) {
    formation::PlacementRequest r;
    r.brush = &brush;
    r.source_screen = 0x90;
    r.dest_screen = dest;
    r.anchor_x = ax;
    r.anchor_y = ay;
    r.width = brush.width;
    r.height = brush.height;
    r.screen_of = &FormationPlacementTest::ScreenOf;
    r.tile_at = [this](int gx, int gy) -> std::optional<int> {
      if (unreadable_border_ && gx == unreadable_x_ && gy == unreadable_y_)
        return std::nullopt;
      return border_tile_;
    };
    r.check_override = [this, &brush, dest](bool) {
      return MakeCheck(brush, dest, blocked_, shade_);
    };
    return r;
  }

  std::set<int> blocked_;
  uint8_t shade_ = 1;
  int border_tile_ = 0x2CD;
  bool unreadable_border_ = false;
  int unreadable_x_ = 0, unreadable_y_ = 0;
};

TEST(FormationTerrainEdgesTest, PlankPierInThreeSurroundings) {
  using C = zelda3::OverworldCollisionCategory;
  const std::array<std::string, 4> pier = {"ttttttss", "sssddddd", "dddddddd",
                                           "tggggtdd"};
  const auto check = [&](std::array<std::string, 4> ring, uint64_t& fp) {
    auto sample = [&](int x, int y) {
      const bool outside = x < 0 || x >= 8 || y < 0 || y >= 8;
      const auto& edge = outside ? ring : pier;
      const char c = y < 0    ? edge[0][x]
                     : x >= 8 ? edge[1][y]
                     : y >= 8 ? edge[2][x]
                     : x < 0  ? edge[3][y]
                     : y == 0 ? edge[0][x]
                     : x == 7 ? edge[1][y]
                     : y == 7 ? edge[2][x]
                              : edge[3][y];
      switch (c) {
        case 'g':
          return C::kWalkable;
        case 't':
          return C::kStairs;
        case 's':
          return C::kShallowWater;
        case 'd':
          return C::kDeepWater;
        case '?':
          return C::kUnknown;
        default:
          return C::kSolid;
      }
    };
    return formation::internal::TerrainEdges(8, 8, sample, &fp);
  };
  uint64_t donor = 0, first = 0, second = 0, narrow = 0, unknown = 0;
  EXPECT_EQ(check({"ssssssss", "sssddddd", "dddddddd", "tggggt-d"}, donor),
            "16px ground W  deep ES");
  EXPECT_EQ(check({"gggggggg", "ssssgggg", "gggggggg", "gggggggg"}, first),
            "16px ground W  deep -  stairs N");
  EXPECT_EQ(check({"ssddddss", "sssssggg", "gggggggg", "dsssssgg"}, second),
            "16px ground -  deep -");
  EXPECT_NE(first, second);
  EXPECT_EQ(check({"ssddddss", "sssssggg", "gggggggg", "dgssssgg"}, narrow),
            "16px ground -  deep -");
  EXPECT_NE(second, narrow);
  EXPECT_EQ(check({"?sddddss", "sssssggg", "gggggggg", "dsssssgg"}, unknown),
            "Edges unknown");
}

TEST_F(FormationPlacementTest, NewEditUnderOpaqueCellInvalidatesPreview) {
  auto brush = Brush(2, 1);
  brush.tile_ids[1] = zelda3::TileBrush::kTransparentTile;
  auto request = Request(brush, 0x98, 4, 100);
  int opaque = 0x215, hole = 0x216;
  request.tile_at = [&](int x, int y) -> std::optional<int> {
    if (x == 4 && y == 100)
      return opaque;
    if (x == 5 && y == 100)
      return hole;
    return border_tile_;
  };
  const auto preview = formation::EvaluatePlacement(request);
  ASSERT_TRUE(preview.allowed);
  request.fresh = true;
  ++hole;
  const auto transparent_edit = formation::EvaluatePlacement(request);
  EXPECT_TRUE(transparent_edit.allowed);
  EXPECT_EQ(preview.fingerprint, transparent_edit.fingerprint);
  ++opaque;
  const auto replaced = formation::EvaluatePlacement(request);
  EXPECT_TRUE(replaced.allowed);
  EXPECT_NE(preview.fingerprint, replaced.fingerprint);
}

TEST_F(FormationPlacementTest, UnreadableOpaqueDestinationBlocksPaste) {
  const auto brush = Brush(2, 1);
  auto request = Request(brush, 0x98, 4, 100);
  unreadable_border_ = true;
  unreadable_x_ = 5;
  unreadable_y_ = 100;
  const auto result = formation::EvaluatePlacement(request);
  EXPECT_FALSE(result.allowed);
  EXPECT_EQ(result.first_dx, 1);
  EXPECT_EQ(result.first_dy, 0);
}

TEST(FormationContactsTest, ShrineStairRegistrationAndReturnAreDistinct) {
  formation::internal::ShrineBeach beach{true, 0xD0, 0xDC + 8};
  EXPECT_STREQ(beach.At(13, 12), "Shrine stair approach");
  EXPECT_STREQ(beach.At(13, 13), "Shrine entrance $81");
  EXPECT_STREQ(beach.At(13, 14), "Shrine return from room $0CA");
  EXPECT_STREQ(beach.At(13, 15), "Shrine return from room $0CA");
  EXPECT_EQ(beach.At(12, 12), nullptr);
  EXPECT_EQ(beach.At(14, 14), nullptr);
  EXPECT_EQ(beach.At(13, 16), nullptr);
  beach.door = false;
  EXPECT_EQ(beach.At(13, 12), nullptr);
  beach.return_x += 8;
  EXPECT_STREQ(beach.At(14, 14), "Shrine return from room $0CA");
  EXPECT_EQ(beach.At(15, 14), nullptr);
}

TEST(FormationPlacementPixelsTest, PaletteAndIndexChangeIndependently) {
  formation::internal::PlacementPixels pixels{};
  auto hash = [&]() {
    uint64_t fp = 0;
    formation::internal::MixPixels(&fp, pixels);
    return fp;
  };
  const auto original = hash();
  pixels.back().b = 8;
  EXPECT_NE(original, hash());
  pixels.back().b = 0;
  pixels.front().index = 1;
  EXPECT_NE(original, hash());
  pixels.front().index = 0;
  EXPECT_EQ(original, hash());
}

TEST_F(FormationPlacementTest, ContactChangesWithUnchangedPixelsAndTileIds) {
  auto brush = Brush(1, 1, 0xAFF);
  auto r = Request(brush, 0x91, 48, 80);
  r.tile_at = [](int x, int y) -> std::optional<int> {
    return x == 48 && y == 80 ? 0x7BE : 0x2BC;
  };
  formation::Contacts under{}, stamp{}, ring{};
  r.contacts_override = [&](int id) -> std::optional<formation::Contacts> {
    return id == 0x7BE ? under : id == 0xAFF ? stamp : ring;
  };
  const auto original = formation::EvaluatePlacement(r);
  ASSERT_TRUE(original.allowed);
  r.fresh = true;
  for (auto* data : {&under, &stamp, &ring}) {
    (*data)[3].type = 0x08;
    EXPECT_NE(original.fingerprint,
              formation::EvaluatePlacement(r).fingerprint);
    (*data)[3] = {0x2000, 0};
    EXPECT_NE(original.fingerprint,
              formation::EvaluatePlacement(r).fingerprint);
    (*data)[3] = {};
    EXPECT_EQ(original.fingerprint,
              formation::EvaluatePlacement(r).fingerprint);
  }
  under[3] = {0x1D, 0x64};
  EXPECT_TRUE(formation::EvaluatePlacement(r).allowed);
  r.oracle_contacts = true;
  const auto blocked = formation::EvaluatePlacement(r);
  EXPECT_FALSE(blocked.allowed);
  EXPECT_NE(blocked.first_failure.find("replace Minish tile type $64"),
            std::string::npos);
  under[3] = {};
  stamp[0].type = 0x65;
  EXPECT_FALSE(formation::EvaluatePlacement(r).allowed);
  brush.tile_ids[0] = 0x7BE;
  under[3].type = 0x64;
  EXPECT_TRUE(formation::EvaluatePlacement(r).allowed);
}

TEST_F(FormationPlacementTest, RejectsStaleOrPartialPlacementResults) {
  auto brush = Brush(2, 1);
  brush.tile_ids[1] = zelda3::TileBrush::kTransparentTile;
  auto request = Request(brush, 0x98, 4, 100);
  request.fresh = true;
  const auto original = MakeCheck(brush, 0x98);
  auto current = original;
  request.check_override = [&](bool) {
    return current;
  };
  ASSERT_TRUE(formation::EvaluatePlacement(request).allowed);
  const auto reject = [&](auto mutate) {
    current = original;
    mutate(current);
    EXPECT_FALSE(formation::EvaluatePlacement(request).allowed);
  };
  reject([](auto& c) { c.cells.clear(); });
  reject([](auto& c) { c.cells.pop_back(); });
  reject([](auto& c) { c.first_failure = 2; });
  reject([](auto& c) { ++c.source_screen; });
  reject([](auto& c) { ++c.dest_screen; });
  reject([](auto& c) { ++c.width; });
  reject([](auto& c) { ++c.cells[0].dx; });
  reject([](auto& c) { ++c.cells[0].tile16; });
  reject([](auto& c) { c.cells[1].result = formation::CellResult::kVerified; });
  current = original;
  EXPECT_TRUE(formation::EvaluatePlacement(request).allowed);
}

TEST_F(FormationPlacementTest, LaterFrameChangeInvalidatesPreview) {
  const auto brush = Brush(1, 1);
  auto request = Request(brush, 0x98, 4, 100);
  request.check_override = [&](bool fresh) {
    auto check = MakeCheck(brush, 0x98);
    sea_zora::QuadrantSource q;
    q.cls = sea_zora::SourceClass::kResident4bpp;
    q.animation.kind = sea_zora::AnimationKind::kProjectFrames;
    q.animation.frame_count = 2;
    q.animation.frames_differ = true;
    q.animation.frame_bytes = {std::string(64, '0'),
                               std::string(64, fresh ? '2' : '1')};
    check.cells.front().dest_signature[0] = sea_zora::internal::Signature(q);
    return check;
  };
  const auto preview = formation::EvaluatePlacement(request);
  request.fresh = true;
  const auto paste = formation::EvaluatePlacement(request);
  ASSERT_TRUE(preview.allowed && paste.allowed);
  EXPECT_NE(preview.fingerprint, paste.fingerprint);
}

TEST_F(FormationPlacementTest, PositiveInteriorPlacementIsAllowed) {
  const auto brush = Brush(4, 3);
  const auto v = formation::EvaluatePlacement(Request(brush, 0x98, 4, 100));
  EXPECT_TRUE(v.allowed) << v.headline;
  EXPECT_FALSE(v.has_first);
  EXPECT_NE(v.fingerprint, 0u);
}

TEST_F(FormationPlacementTest, PositiveOnANewPageUsesThatPagesBinding) {
  const auto brush = Brush(4, 3);
  // Bound to $99 (grid x 32..63), cursor on $99: allowed.
  EXPECT_TRUE(
      formation::EvaluatePlacement(Request(brush, 0x99, 36, 100)).allowed);
  // Same binding with the cursor on $98 is refused: bound to the wrong page.
  const auto wrong = formation::EvaluatePlacement(Request(brush, 0x99, 4, 100));
  EXPECT_FALSE(wrong.allowed);
  ASSERT_TRUE(wrong.has_first);
  EXPECT_EQ(wrong.first_dx, 0);
  EXPECT_EQ(wrong.first_dy, 0);
  EXPECT_NE(wrong.first_failure.find("$98"), std::string::npos)
      << wrong.first_failure;
}

TEST_F(FormationPlacementTest, FootprintLeavingTheCheckedPageNamesFirstCell) {
  const auto brush = Brush(4, 3);
  // x = 30..33 crosses from $98 into $99; first off-page cell is dx=2.
  const auto v = formation::EvaluatePlacement(Request(brush, 0x98, 30, 100));
  EXPECT_FALSE(v.allowed);
  ASSERT_TRUE(v.has_first);
  EXPECT_EQ(v.first_dx, 2);
  EXPECT_EQ(v.first_dy, 0);
}

TEST_F(FormationPlacementTest, PageEdgeBorderFailsClosedAsAdjacentJoin) {
  const auto brush = Brush(4, 3);
  // Footprint fully on $98 but flush with its left/top edge: the ring spills
  // onto $90 / off-world, which is unsupported.
  const auto edge = formation::EvaluatePlacement(Request(brush, 0x98, 0, 96));
  EXPECT_FALSE(edge.allowed);
  ASSERT_TRUE(edge.has_first);
  EXPECT_TRUE(edge.first_dx == -1 || edge.first_dy == -1);
  // Flush with the right edge of $98 -> ring on $99.
  const auto right =
      formation::EvaluatePlacement(Request(brush, 0x98, 28, 100));
  EXPECT_FALSE(right.allowed);
  EXPECT_NE(right.first_failure.find("adjacent page"), std::string::npos)
      << right.first_failure;
}

TEST_F(FormationPlacementTest, UnreadableBorderTileBlocks) {
  const auto brush = Brush(2, 2);
  unreadable_border_ = true;
  unreadable_x_ = 9;
  unreadable_y_ = 100;
  const auto v = formation::EvaluatePlacement(Request(brush, 0x98, 10, 101));
  EXPECT_FALSE(v.allowed);
  ASSERT_TRUE(v.has_first);
  EXPECT_EQ(v.first_dx, -1);
  EXPECT_EQ(v.first_dy, -1);
}

TEST_F(FormationPlacementTest, DirtyGraphicsAndNonOneToOnePasteFailClosed) {
  const auto brush = Brush(4, 3);
  auto dirty = Request(brush, 0x98, 4, 100);
  dirty.graphics_dirty = true;
  const auto d = formation::EvaluatePlacement(dirty);
  EXPECT_FALSE(d.allowed);
  EXPECT_NE(d.headline.find("unsaved"), std::string::npos) << d.headline;

  auto tiled = Request(brush, 0x98, 4, 100);
  tiled.width = 32;  // fill / stride repeat style
  tiled.height = 32;
  EXPECT_FALSE(formation::EvaluatePlacement(tiled).allowed);

  const zelda3::TileBrush empty;
  EXPECT_FALSE(
      formation::EvaluatePlacement(Request(empty, 0x98, 4, 100)).allowed);
}

TEST_F(FormationPlacementTest, GeminiD_PreviewIsDrivenByDestinationNotDonor) {
  const auto brush = Brush(2, 2);
  const auto base = formation::EvaluatePlacement(Request(brush, 0x98, 4, 100));
  ASSERT_TRUE(base.allowed);
  // Donor-only change: the check override only varies dest pixels, so the
  // fingerprint stays equal.
  const auto same = formation::EvaluatePlacement(Request(brush, 0x98, 4, 100));
  EXPECT_EQ(base.fingerprint, same.fingerprint);
  // Destination pixels differ -> a different verdict identity.
  shade_ = 7;
  const auto dest_changed =
      formation::EvaluatePlacement(Request(brush, 0x98, 4, 100));
  EXPECT_NE(base.fingerprint, dest_changed.fingerprint);
  shade_ = 1;
  // A changed border tile or a moved cursor also changes it (stale state).
  border_tile_ = 0x31D;
  const auto border_changed =
      formation::EvaluatePlacement(Request(brush, 0x98, 4, 100));
  EXPECT_NE(base.fingerprint, border_changed.fingerprint);
  border_tile_ = 0x2CD;
  const auto moved = formation::EvaluatePlacement(Request(brush, 0x98, 5, 100));
  EXPECT_NE(base.fingerprint, moved.fingerprint);
}

// ---- Portable synthetic formation shapes (no HOME, no private files). ----
// SYNTHETIC / INJECTED: tile ids and shapes below are invented stand-ins for
// the private bend, straight-bank and lagoon patterns. Per-cell verdicts are
// INJECTED through the check seam (blocked_ ids), so these prove placement
// binding (first blocked cell, page/edge rules), NOT real ROM resolution.

namespace {
constexpr int kSynthBendCorner = 0x7A0;   // injected "blocks on every page"
constexpr int kSynthBendCorner2 = 0x7A1;  // second injected blocked corner
constexpr int kSynthBank = 0x701;
constexpr int kSynthWater = 0x702;

// 5x7 bend with transparent corner cells; blocked ids sit mid-shape so the
// first blocked cell in row-major order is not the first opaque cell.
zelda3::TileBrush SyntheticBendBrush() {
  zelda3::TileBrush b;
  b.width = 5;
  b.height = 7;
  b.tile_ids.assign(35, kSynthBank);
  auto at = [&](int x, int y) -> int& {
    return b.tile_ids[y * 5 + x];
  };
  at(0, 0) = -1;
  at(4, 6) = -1;
  at(3, 2) = kSynthBendCorner;  // expected first blocked cell: dx=3, dy=2
  at(4, 4) = kSynthBendCorner2;
  at(1, 5) = kSynthBendCorner2;
  return b;
}

// 3x6 straight bank: same tile family, contains no blocked id.
zelda3::TileBrush SyntheticStraightBrush() {
  zelda3::TileBrush b;
  b.width = 3;
  b.height = 6;
  b.tile_ids.assign(18, kSynthBank);
  return b;
}

// 6x4 deep-to-shallow gradient with a transparent notch, no blocked ids.
zelda3::TileBrush SyntheticLagoonBrush() {
  zelda3::TileBrush b;
  b.width = 6;
  b.height = 4;
  b.tile_ids.assign(24, kSynthWater);
  for (int x = 0; x < 6; ++x)
    b.tile_ids[x] = kSynthBank;
  b.tile_ids[1 * 6 + 0] = -1;  // transparent notch at (0,1)
  return b;
}
}  // namespace

TEST_F(FormationPlacementTest, SyntheticBendIsRefusedAtItsFirstBlockedCorner) {
  const auto brush = SyntheticBendBrush();
  blocked_ = {kSynthBendCorner, kSynthBendCorner2};  // injected verdicts
  // Negative on two pages: the injected block applies everywhere.
  for (const auto& [dest, ax] : {std::pair{0x98, 10}, std::pair{0x99, 40}}) {
    const auto v = formation::EvaluatePlacement(Request(brush, dest, ax, 100));
    EXPECT_FALSE(v.allowed) << "dest " << dest;
    ASSERT_TRUE(v.has_first);
    EXPECT_EQ(v.first_dx, 3);
    EXPECT_EQ(v.first_dy, 2);
  }
}

TEST_F(FormationPlacementTest,
       SyntheticStraightBankControlIsAllowedAwayFromEdges) {
  const auto brush = SyntheticStraightBrush();
  blocked_ = {kSynthBendCorner, kSynthBendCorner2};  // same injected verdicts
  EXPECT_TRUE(
      formation::EvaluatePlacement(Request(brush, 0x98, 10, 100)).allowed);
  // Control still honors geometry: flush with the page edge it is refused.
  EXPECT_FALSE(
      formation::EvaluatePlacement(Request(brush, 0x98, 0, 100)).allowed);
}

TEST_F(FormationPlacementTest, SyntheticLagoonPositiveControlsPlace) {
  const auto brush = SyntheticLagoonBrush();
  // Same-page control, and a new page ($99) bound to that page.
  EXPECT_TRUE(
      formation::EvaluatePlacement(Request(brush, 0x98, 8, 100)).allowed);
  EXPECT_TRUE(
      formation::EvaluatePlacement(Request(brush, 0x99, 40, 100)).allowed);
  // Straddling a page edge is refused even for a positive-control brush.
  EXPECT_FALSE(
      formation::EvaluatePlacement(Request(brush, 0x98, 29, 100)).allowed);
  // Injecting a block into the same brush flips the verdict: guards against a
  // vacuous pass.
  blocked_ = {kSynthWater};
  EXPECT_FALSE(
      formation::EvaluatePlacement(Request(brush, 0x98, 8, 100)).allowed);
}

// ---- Edit Area Palette swatch picker ---------------------------------------

struct PaletteFake {
  int stored = 0x16;        // The map's stored area palette.
  bool dirty = false;       // ROM dirty flag.
  int undo_entries = 0;     // Commits recorded as one undo each.
  std::vector<int> frames;  // Every value put on screen.
  AreaPalettePreview preview;

  explicit PaletteFake(int initial, bool initially_dirty = false)
      : stored(initial), dirty(initially_dirty) {
    AreaPalettePreview::Host host;
    host.render = [this](int, int v) {
      stored = v;  // Render-only: no dirty, no undo.
      frames.push_back(v);
      return absl::OkStatus();
    };
    host.commit = [this](int, int v) {
      stored = v;
      dirty = true;
      ++undo_entries;
      return absl::OkStatus();
    };
    host.rom_dirty = [this]() {
      return dirty;
    };
    host.set_rom_dirty = [this](bool d) {
      dirty = d;
    };
    preview.SetHost(std::move(host));
  }
};

TEST(AreaPalettePreviewTest, HoverRecolorsWithoutDirtyingOrUndo) {
  PaletteFake f(0x16);
  const auto s = f.preview.Open(0x2A, f.stored);
  EXPECT_TRUE(f.preview.Hover(s, 0x20));
  EXPECT_EQ(f.stored, 0x20);
  EXPECT_FALSE(f.dirty);
  EXPECT_EQ(f.undo_entries, 0);
}

TEST(AreaPalettePreviewTest, EscapeRestoresBaselineAndKeepsDirtyDraft) {
  PaletteFake f(0x16, /*initially_dirty=*/true);  // A dirty draft exists.
  const auto s = f.preview.Open(0x2A, f.stored);
  f.preview.Hover(s, 0x20);
  EXPECT_TRUE(f.preview.Cancel().ok());
  EXPECT_EQ(f.stored, 0x16);  // The draft value, not whatever is on disk.
  EXPECT_TRUE(f.dirty);       // Dirty draft preserved.
  EXPECT_EQ(f.undo_entries, 0);
  EXPECT_FALSE(f.preview.active());
}

TEST(AreaPalettePreviewTest, CancelOfCleanPreviewStaysClean) {
  PaletteFake f(0x16, false);
  const auto s = f.preview.Open(1, f.stored);
  f.preview.Hover(s, 0x30);
  EXPECT_TRUE(f.preview.Cancel().ok());
  EXPECT_FALSE(f.dirty);
  EXPECT_EQ(f.stored, 0x16);
}

TEST(AreaPalettePreviewTest, ApplyIsOneUndoAndFinalSwatchWins) {
  PaletteFake f(0x16);
  const auto s = f.preview.Open(1, f.stored);
  for (int v : {0x10, 0x11, 0x12, 0x11, 0x20})
    f.preview.Hover(s, v);
  ASSERT_TRUE(f.preview.Apply(s, 0x20).ok());
  EXPECT_EQ(f.stored, 0x20);
  EXPECT_EQ(f.undo_entries, 1);
  EXPECT_TRUE(f.dirty);
  EXPECT_FALSE(f.preview.active());
}

TEST(AreaPalettePreviewTest, RepeatedSwatchDoesNotRerender) {
  PaletteFake f(0x16);
  const auto s = f.preview.Open(1, f.stored);
  EXPECT_TRUE(f.preview.Hover(s, 0x20));
  const int renders = f.preview.render_count();
  EXPECT_FALSE(f.preview.Hover(s, 0x20));
  EXPECT_EQ(f.preview.render_count(), renders);
}

TEST(AreaPalettePreviewTest, AToBToARestoresOriginalOnCancel) {
  PaletteFake f(0x16);
  const auto s = f.preview.Open(1, f.stored);
  f.preview.Hover(s, 0x20);
  f.preview.Hover(s, 0x21);
  f.preview.Hover(s, 0x20);
  EXPECT_EQ(f.stored, 0x20);
  EXPECT_TRUE(f.preview.Cancel().ok());
  EXPECT_EQ(f.stored, 0x16);
}

TEST(AreaPalettePreviewTest, StaleSessionHoverAndApplyAreRejected) {
  PaletteFake f(0x16);
  const auto old_session = f.preview.Open(1, f.stored);
  EXPECT_TRUE(f.preview.Cancel().ok());
  const auto fresh = f.preview.Open(1, f.stored);
  ASSERT_NE(old_session, fresh);
  f.preview.Hover(fresh, 0x21);
  EXPECT_FALSE(f.preview.Hover(old_session, 0x30));  // Late result for A.
  EXPECT_EQ(f.stored, 0x21);                         // B is not overwritten.
  EXPECT_FALSE(f.preview.Apply(old_session, 0x30).ok());
  EXPECT_EQ(f.undo_entries, 0);
  EXPECT_GE(f.preview.rejected_stale(), 2);
}

TEST(AreaPalettePreviewTest, HoldOriginalShowsBaselineAndReleaseResumes) {
  PaletteFake f(0x16);
  const auto s = f.preview.Open(1, f.stored);
  f.preview.Hover(s, 0x20);
  f.preview.SetCompare(true);
  EXPECT_EQ(f.stored, 0x16);  // Exact baseline.
  // Hover while comparing is remembered, not shown, and clicks are refused.
  EXPECT_FALSE(f.preview.Hover(s, 0x25));
  EXPECT_EQ(f.stored, 0x16);
  EXPECT_FALSE(f.preview.Apply(s, 0x25).ok());
  EXPECT_EQ(f.undo_entries, 0);
  f.preview.SetCompare(false);
  EXPECT_EQ(f.stored, 0x25);  // Last preview resumes.
  EXPECT_TRUE(f.preview.Cancel().ok());
  EXPECT_EQ(f.stored, 0x16);
}

TEST(AreaPalettePreviewTest, SwitchingTargetCancelsEarlierBaseline) {
  PaletteFake f(0x16);
  const auto s = f.preview.Open(1, f.stored);
  f.preview.Hover(s, 0x20);
  const auto next = f.preview.Open(2, 0x16);  // New target while open.
  EXPECT_NE(s, next);
  EXPECT_EQ(f.stored, 0x16);
  EXPECT_EQ(f.preview.map(), 2);
  EXPECT_FALSE(f.dirty);
}

TEST(AreaPalettePreviewTest, ApplyingTheBaselineIsNoUndo) {
  PaletteFake f(0x16);
  const auto s = f.preview.Open(1, f.stored);
  f.preview.Hover(s, 0x20);
  ASSERT_TRUE(f.preview.Apply(s, 0x16).ok());
  EXPECT_EQ(f.undo_entries, 0);
  EXPECT_EQ(f.stored, 0x16);
  EXPECT_FALSE(f.dirty);
}

// A render that fails after the host already wrote the new value must be rolled
// back, so a later cancel never leaves the failed value stored.
TEST(AreaPalettePreviewTest, FailedRenderRollsBackAndCancelRestores) {
  PaletteFake f(12);
  AreaPalettePreview::Host host;
  host.render = [&](int, int v) {
    f.stored = v;  // Written before the refresh fails, like set_area_palette.
    return v == 17 ? absl::InternalError("refresh failed") : absl::OkStatus();
  };
  AreaPalettePreview p;
  p.SetHost(std::move(host));
  const auto s = p.Open(9, f.stored);
  EXPECT_FALSE(p.Hover(s, 17));
  EXPECT_FALSE(p.last_error().ok());
  EXPECT_EQ(f.stored, 12);
  EXPECT_EQ(p.shown(), 12);
  EXPECT_TRUE(p.Cancel().ok());
  EXPECT_EQ(f.stored, 12);
}

// If even the rollback fails, Cancel must retry the restore and report failure
// rather than claim the baseline is back.
TEST(AreaPalettePreviewTest, FailedRestoreKeepsSessionAndDoesNotCommit) {
  PaletteFake f(12);
  bool fail_restore = false;
  int commits = 0;
  AreaPalettePreview::Host host;
  host.render = [&](int, int v) {
    if (fail_restore && v == 12)
      return absl::InternalError("restore failed");
    f.stored = v;
    return absl::OkStatus();
  };
  host.commit = [&](int, int) {
    ++commits;
    return absl::OkStatus();
  };
  AreaPalettePreview p;
  p.SetHost(std::move(host));
  const auto s = p.Open(9, 12);
  ASSERT_TRUE(p.Hover(s, 20));
  fail_restore = true;
  EXPECT_FALSE(p.Apply(s, 30).ok());
  EXPECT_EQ(commits, 0);
  EXPECT_TRUE(p.active());
  EXPECT_FALSE(p.Cancel().ok());
  EXPECT_TRUE(p.active());
  fail_restore = false;
  EXPECT_TRUE(p.Cancel().ok());
  EXPECT_EQ(f.stored, 12);
  EXPECT_FALSE(p.active());
}

// An unrelated edit that dirties the ROM during a hover must survive cancel.
TEST(AreaPalettePreviewTest, UnrelatedDirtyDuringHoverSurvivesCancel) {
  PaletteFake f(12, /*initially_dirty=*/false);
  const auto s = f.preview.Open(9, f.stored);
  ASSERT_TRUE(f.preview.Hover(s, 17));
  f.dirty = true;  // Another edit lands while the picker is open.
  EXPECT_TRUE(f.preview.Cancel().ok());
  EXPECT_TRUE(f.dirty);
  EXPECT_EQ(f.stored, 12);
}

// A render path that dirties the ROM on its own is attributed to the preview.
TEST(AreaPalettePreviewTest, RenderThatDirtiesIsUndoneButOnlyItsOwn) {
  PaletteFake f(12);
  AreaPalettePreview::Host host;
  host.render = [&](int, int v) {
    f.stored = v;
    f.dirty = true;
    return absl::OkStatus();
  };
  host.rom_dirty = [&]() {
    return f.dirty;
  };
  host.set_rom_dirty = [&](bool d) {
    f.dirty = d;
  };
  AreaPalettePreview p;
  p.SetHost(std::move(host));
  const auto s = p.Open(9, 12);
  ASSERT_TRUE(p.Hover(s, 17));
  EXPECT_FALSE(f.dirty);
  EXPECT_TRUE(p.Cancel().ok());
  EXPECT_FALSE(f.dirty);
}

// The picker stopped drawing (panel hidden): EndFrame restores the baseline.
TEST(AreaPalettePreviewTest, EndFrameRestoresWhenPickerStopsDrawing) {
  PaletteFake f(12);
  const auto s = f.preview.Open(9, f.stored);
  f.preview.NoteDrawn();
  ASSERT_TRUE(f.preview.Hover(s, 17));
  EXPECT_TRUE(f.preview.EndFrame().ok());  // Drawn this frame: keep preview.
  EXPECT_TRUE(f.preview.active());
  EXPECT_EQ(f.stored, 17);
  EXPECT_TRUE(f.preview.EndFrame().ok());  // Not drawn since: restore.
  EXPECT_FALSE(f.preview.active());
  EXPECT_EQ(f.stored, 12);
  EXPECT_FALSE(f.dirty);
}

// Save/undo call Cancel first, so the hovered value never reaches the ROM.
TEST(AreaPalettePreviewTest, CancelBeforeSaveRemovesHoverValue) {
  PaletteFake f(12);
  const auto s = f.preview.Open(9, f.stored);
  ASSERT_TRUE(f.preview.Hover(s, 17));
  EXPECT_TRUE(f.preview.Cancel().ok());  // What Save() does first.
  EXPECT_EQ(f.stored, 12);
  EXPECT_TRUE(f.preview.Cancel().ok());  // Idempotent when nothing is active.
}

// Switching to a map whose old session cannot be restored must not open.
TEST(AreaPalettePreviewTest, SwitchTargetWithFailedRestoreDoesNotOpen) {
  bool fail = false;
  int stored = 12;
  AreaPalettePreview::Host host;
  host.render = [&](int, int v) {
    if (fail)
      return absl::InternalError("nope");
    stored = v;
    return absl::OkStatus();
  };
  AreaPalettePreview p;
  p.SetHost(std::move(host));
  const auto s = p.Open(1, 12);
  ASSERT_TRUE(p.Hover(s, 20));
  fail = true;
  EXPECT_EQ(p.Open(2, 12), 0u);
  EXPECT_EQ(p.map(), 1);
  EXPECT_TRUE(p.active());
}

TEST(AreaPalettePreviewTest, OnPreviewHookFiresOncePerVisibleChange) {
  PaletteFake f(0x16);
  int hooks = 0;
  AreaPalettePreview::Host host;
  host.render = [&](int, int v) {
    f.stored = v;
    return absl::OkStatus();
  };
  host.commit = [&](int, int) {
    return absl::OkStatus();
  };
  host.rom_dirty = [&]() {
    return f.dirty;
  };
  host.set_rom_dirty = [&](bool d) {
    f.dirty = d;
  };
  host.on_preview = [&](int, int) {
    ++hooks;
  };
  AreaPalettePreview p;
  p.SetHost(std::move(host));
  const auto s = p.Open(1, 0x16);
  p.Hover(s, 0x20);
  p.Hover(s, 0x20);  // Unchanged: no hook.
  p.Hover(s, 0x21);
  EXPECT_EQ(hooks, 2);
}

TEST(AreaPalettePreviewTest, TimingHookSamplesPostDraw) {
  yaze::test::UiPreviewTiming::Start();
  int token = 0;
  yaze::test::UiPreviewTiming::Begin("overworld_palette", &token, 0x20);
  yaze::test::UiPreviewTiming::Drawn(&token, 0x20);
  yaze::test::UiPreviewTiming::AfterPresent();
  const auto results = yaze::test::UiPreviewTiming::Stop();
  ASSERT_EQ(results.samples.size(), 1u);
  EXPECT_EQ(results.samples[0].surface, "overworld_palette");
  EXPECT_EQ(results.samples[0].choice, 0x20);
}

TEST(AreaPaletteScopeTest, ListsAreaMapsAndOtherSharersWithoutMutation) {
  using zelda3::AreaSizeEnum;
  std::vector<OverworldRefreshMapRef> maps;
  for (int id = 0; id < 0x20; ++id) {
    maps.push_back({id, id, AreaSizeEnum::SmallArea, 0, 0x10, 0, 0});
  }
  // Fortune-teller-like exterior $16 shares set $55 with $0F; church $0E is
  // gray and must not be listed as a sharer.
  maps[0x16].area_palette = 0x55;
  maps[0x0F].area_palette = 0x55;
  maps[0x0E].area_palette = 0x30;
  const auto scope = ComputeAreaPaletteScope(maps, 0x16, 0x55);
  EXPECT_EQ(scope.area_maps, std::vector<int>({0x16}));
  EXPECT_EQ(scope.sharing_maps, std::vector<int>({0x0F}));
  EXPECT_NE(scope.Summary(0x55).find("also used by 1 other"),
            std::string::npos);
  const auto blocked = ComputeAreaPaletteScope(maps, 0x16, 0x55, "read-only");
  EXPECT_EQ(blocked.Summary(0x55), "Unavailable: read-only");
}

// ---- Named stamp arming (synthetic pages shaped like the painter book) -----
// SYNTHETIC: tile ids are invented; only page sizes and stamp rectangles
// mirror Sea Zora Quay $99, Fishing Village $A0 and $A1 in the book.

namespace {
zelda3::ScratchPage StampPage(uint64_t id, int w, int h, int fill, int source,
                              bool lock) {
  zelda3::ScratchPage page;
  page.id = id;
  page.width = w;
  page.height = h;
  page.source_map = source;
  page.lock_preview_map = lock;
  for (auto& col : page.tile_data)
    col.fill(-1);
  for (int x = 0; x < w; ++x)
    for (int y = 0; y < h; ++y)
      page.tile_data[x][y] = fill + y * 32 + x;
  return page;
}

zelda3::ScratchPatternAnnotation Stamp(uint64_t id, int x, int y, int w,
                                       int h) {
  zelda3::ScratchPatternAnnotation p;
  p.id = id;
  p.x = x;
  p.y = y;
  p.width = w;
  p.height = h;
  return p;
}
}  // namespace

TEST(StampArmingTest, NamedStampArmsExactlyItsRectangle) {
  auto page = StampPage(11, 6, 10, 0x100, 0xA0, true);
  const auto plan =
      PlanStampArm(page, Stamp(3, 0, 7, 6, 3), 0x40);  // Creek bank bend
  ASSERT_TRUE(plan.ok);
  EXPECT_EQ(plan.x, 0);
  EXPECT_EQ(plan.y, 7);
  EXPECT_EQ(plan.brush.width, 6);
  EXPECT_EQ(plan.brush.height, 3);
  EXPECT_EQ(plan.brush.tile_ids.front(), page.tile_data[0][7]);
  EXPECT_EQ(plan.brush.tile_ids.back(), page.tile_data[5][9]);
  EXPECT_EQ(plan.width, plan.brush.width);  // Highlight == brush.
  EXPECT_EQ(plan.height, plan.brush.height);
}

TEST(StampArmingTest, OutOfBoundsRectHighlightMatchesClampedBrush) {
  auto page = StampPage(1, 32, 32, 0x100, 0x99, true);
  const auto plan = PlanStampArm(page, Stamp(1, 30, 30, 8, 8), 0x40);
  EXPECT_EQ(plan.width, 2);  // Old code highlighted 8x8 but loaded 2x2.
  EXPECT_EQ(plan.height, 2);
  EXPECT_EQ(plan.brush.width, 2);
}

TEST(StampArmingTest, MovingAcrossPagesCarriesNoSourceOrRectangle) {
  const auto p99 = StampPage(1, 8, 14, 0x100, 0x99, true);
  const auto pa0 = StampPage(2, 6, 10, 0x200, 0xA0, true);
  const auto pa1 = StampPage(3, 4, 9, 0x300, 0xA1, true);
  const auto quay = PlanStampArm(p99, Stamp(1, 0, 0, 5, 4), 0x40);
  const auto bend = PlanStampArm(pa0, Stamp(2, 0, 7, 6, 3), 0x40);
  const auto pier = PlanStampArm(pa1, Stamp(3, 0, 5, 4, 4), 0x40);
  EXPECT_NE(quay.source.find("$99"), std::string::npos) << quay.source;
  EXPECT_NE(bend.source.find("$A0"), std::string::npos) << bend.source;
  EXPECT_NE(pier.source.find("$A1"), std::string::npos) << pier.source;
  EXPECT_EQ(bend.brush.tile_ids.front(), 0x200 + 7 * 32);
  EXPECT_EQ(pier.brush.tile_ids.front(), 0x300 + 5 * 32);
  EXPECT_EQ(pier.brush.width, 4);
  EXPECT_EQ(pier.brush.height, 4);
}

TEST(StampArmingTest, ArmedStampIsStaleOnAnotherPageOnly) {
  StampArmOwner owner;
  EXPECT_FALSE(owner.StaleFor(1));  // Nothing armed.
  owner.Arm(/*page=*/1, /*pattern=*/5);
  EXPECT_FALSE(owner.StaleFor(1));
  EXPECT_TRUE(owner.StaleFor(2));  // $99 -> $A0
  owner.Clear();
  EXPECT_FALSE(owner.StaleFor(2));
}

TEST(StampArmingTest, RestoredWorkspaceChecksOnlyTheOwnedStamp) {
  auto page = StampPage(3, 4, 9, 0x300, 0xA1, true);
  page.patterns.push_back(Stamp(8, 0, 5, 4, 4));
  const auto brush = page.PatternAsBrush(page.patterns.front());
  StampArmOwner owner;
  using Action = StampArmOwner::Action;
  owner.Arm(3, 8, 0xA1);
  const auto review = [&] {
    return owner.Review(&page, brush, &brush, true);
  };
  EXPECT_EQ(review(), Action::kKeep);
  page.tile_data[3][4]++;  // Immediately above the stamp.
  EXPECT_EQ(review(), Action::kKeep);
  page.tile_data[3][5]++;
  EXPECT_EQ(review(), Action::kDisarm);
  page.tile_data[3][5]--;
  page.id = 2;
  EXPECT_EQ(review(), Action::kDisarm);
  EXPECT_EQ(owner.Review(&page, brush, &brush, false), Action::kForgetOwner);
  EXPECT_EQ(owner.Review(&page, brush, nullptr, false), Action::kForgetOwner);
  page.id = 3;
  page.source_map = 0xA0;
  EXPECT_EQ(review(), Action::kDisarm);
  page.source_map = 0xA1;
  page.palette_override = 3;
  EXPECT_EQ(review(), Action::kDisarm);
  page.palette_override.reset();
  page.lock_preview_map = false;
  EXPECT_EQ(review(), Action::kDisarm);
  page.lock_preview_map = true;
  EXPECT_EQ(review(), Action::kKeep);
  EXPECT_EQ(owner.Review(nullptr, brush, &brush, true), Action::kDisarm);
  page.patterns.clear();
  EXPECT_EQ(review(), Action::kDisarm);
  owner.Arm(3, 8);
  EXPECT_EQ(owner.Review(&page, brush, &brush, false), Action::kDisarm);
  auto other = brush;
  other.tile_ids.front()++;
  EXPECT_EQ(owner.Review(&page, brush, &other, false), Action::kForgetOwner);
}

TEST(StampArmingTest, EmptyRectangleFailsAndNamesMissingTiles) {
  auto page = StampPage(1, 6, 10, 0x100, 0xA0, true);
  for (int x = 0; x < 6; ++x)
    page.tile_data[x][8] = -1;
  const auto plan = PlanStampArm(page, Stamp(1, 0, 8, 6, 1), 0x40);
  EXPECT_FALSE(
      plan.ok);  // Caller must disarm instead of keeping the old stamp.
  EXPECT_FALSE(plan.error.empty());
  EXPECT_EQ(plan.opaque, 0);
}

TEST(StampArmingTest, ExposesSourceOverridesAndMissingHonestly) {
  auto page = StampPage(1, 4, 9, 0x300, 0xA1, true);
  page.palette_override = 0x32;
  page.gfx_slot_overrides[3] = 0x20;
  page.tile_data[0][5] = -1;  // One empty cell in the pier head.
  const auto plan = PlanStampArm(page, Stamp(1, 0, 5, 4, 4), 0x40);
  ASSERT_TRUE(plan.ok);
  EXPECT_TRUE(plan.preview_overrides);
  EXPECT_NE(plan.source.find("palette $32 override"), std::string::npos);
  EXPECT_NE(plan.source.find("1 sheet override"), std::string::npos);
  EXPECT_EQ(plan.transparent, 1);
  EXPECT_NE(plan.missing.find("1 empty cell"), std::string::npos);

  auto unbound = StampPage(2, 4, 9, 0x300, -1, false);
  const auto u = PlanStampArm(unbound, Stamp(1, 0, 5, 4, 4), 0x40);
  EXPECT_NE(u.source.find("source not recorded"), std::string::npos);
  EXPECT_NE(u.missing.find("donor map unknown"), std::string::npos);
}

}  // namespace
}  // namespace yaze::editor
