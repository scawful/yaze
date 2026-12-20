#include "app/editor/overworld/minish_terrain.h"

#include <gtest/gtest.h>
#include "unique_temp_path.h"

namespace yaze::editor {
namespace {

using Tier = project::ProjectCapabilityTier;

TEST(MinishTerrainTest, RequiresActiveExpandedProjectAndCompatibleSource) {
  project::YazeProject p;
  p.name = "Example";
  EXPECT_FALSE(MinishTerrain::Available(nullptr, true));
  project::ApplyCapabilityTier(Tier::kYazeExpanded, &p.feature_flags);
  EXPECT_FALSE(MinishTerrain::Available(&p, true));
  p.filepath = "example.yaze";
  EXPECT_TRUE(MinishTerrain::Available(&p, true));
  EXPECT_FALSE(MinishTerrain::Available(&p, false));
  p.feature_flags.kEnableExpandedGraphicsSheets = false;
  EXPECT_FALSE(MinishTerrain::Available(&p, true));
  for (auto tier : {Tier::kVanilla, Tier::kZScreamCompatible}) {
    project::ApplyCapabilityTier(tier, &p.feature_flags);
    EXPECT_FALSE(MinishTerrain::Available(&p, true));
  }
}

TEST(MinishTerrainTest, OracleCanDraftWithoutEnablingProductionRows) {
  project::YazeProject p;
  p.name = "Draft";
  p.filepath = "draft.yaze";
  ASSERT_TRUE(
      p.hack_manifest
          .LoadFromString(
              R"({"manifest_version":3,"hack_name":"Oracle of Secrets"})")
          .ok());
  project::ApplyCapabilityTier(Tier::kYazeExpanded, &p.feature_flags);
  EXPECT_TRUE(MinishTerrain::Available(&p, false));
  p.feature_flags.overworld.kEnableSpecialWorldExpansion = false;
  EXPECT_FALSE(MinishTerrain::Available(&p, false));
  project::ApplyCapabilityTier(Tier::kYazeExpanded, &p.feature_flags);
  MinishTerrain d;
  d.Create({});
  ASSERT_NE(d.page(), nullptr);
  EXPECT_FALSE(d.page()->look.dark);
  d.Select(1);
  EXPECT_EQ(d.page(), nullptr);
}

TEST(MinishTerrainTest, SharedPointersAreReadOnlyAndRowsExpandInQuadrantOrder) {
  std::vector<uint8_t> bytes(0x100000, 0);
  // Long byte repeats, 256 bytes per stream.
  for (int pc : {0x8000, 0x8100, 0x8200}) {
    bytes[pc] = 0xe4;
    bytes[pc + 1] = 0xff;
    bytes[pc + 2] = (pc == 0x8200);
    bytes[pc + 3] = 0xff;
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  const std::array<gfx::Tile32, 2> defs = {gfx::Tile32(4, 5, 6, 7),
                                           gfx::Tile32(9, 10, 11, 12)};
  zelda3::MinishArea row{};
  row.map32_high_snes = 0x018000;
  row.map32_low_snes = 0x018100;
  auto first = MinishTerrain::ReadNative(rom, row, defs);
  ASSERT_TRUE(first.ok()) << first.status();
  EXPECT_EQ(first->tiles[0], 4);
  EXPECT_EQ(first->tiles[1], 5);
  EXPECT_EQ(first->tiles[32], 6);
  EXPECT_EQ(first->tiles.back(), 7);
  MinishTerrain d;
  d.Create(*first);
  d.Paint(0, 0, {1, 1, {77}});
  d.Select(15);
  auto shared = MinishTerrain::ReadNative(rom, row, defs);
  ASSERT_TRUE(shared.ok());
  EXPECT_EQ(shared->tiles[0], 4);
  row.map32_low_snes = 0x018200;
  auto end = MinishTerrain::ReadNative(rom, row, defs);
  ASSERT_TRUE(end.ok());
  d.Create(*end);
  EXPECT_EQ(d.page()->tiles[0], 9);
  EXPECT_EQ(d.page()->tiles.back(), 12);
  EXPECT_EQ(rom.vector(), bytes);
  EXPECT_FALSE(
      MinishTerrain::ReadNative(rom, row, std::span(defs).first(1)).ok());
}

TEST(MinishTerrainTest, ClipsStampAndUndoesOneGestureOnItsOwnPage) {
  MinishTerrain d;
  d.Create({});
  d.Paint(31, 31, {2, 2, {2, 3, 4, 5}});
  d.Paint(30, 31, {2, 1, {7, -1}});
  d.Paint(0, 0, {2, 1, {4, 4096}});
  EXPECT_EQ(d.page()->tiles.front(), 0);
  EXPECT_EQ(d.page()->tiles.back(), 2);
  EXPECT_EQ(d.page()->tiles[1022], 7);
  d.Select(1);
  ASSERT_TRUE(d.Undo().ok());
  EXPECT_EQ(d.index(), 0);
  EXPECT_EQ(d.page()->tiles.back(), 0);
  EXPECT_EQ(d.page()->tiles[1022], 0);
  ASSERT_TRUE(d.Redo().ok());
  EXPECT_EQ(d.page()->tiles.back(), 2);
  ASSERT_TRUE(d.Undo().ok());
  ASSERT_TRUE(d.Undo().ok());
  EXPECT_FALSE(d.dirty());
  EXPECT_FALSE(d.page());
}

TEST(MinishTerrainTest, FastDragFillsGapsAndBreaksOutsideCanvas) {
  MinishTerrain d;
  d.Create({});
  const zelda3::TileBrush brush{1, 1, {0x12}};
  d.Drag(0, 0, brush);
  d.Drag(31, 0, brush);
  d.Drag(-1, -1, brush);
  d.Drag(31, 31, brush);
  d.Finish();
  for (int x = 0; x < 32; ++x)
    EXPECT_EQ(d.page()->tiles[x], 0x12);
  EXPECT_EQ(d.page()->tiles[63], 0);
  EXPECT_EQ(d.page()->tiles.back(), 0x12);
  ASSERT_TRUE(d.Undo().ok());
  EXPECT_EQ(d.page()->tiles.front(), 0);
  EXPECT_EQ(d.page()->tiles.back(), 0);
}

TEST(MinishTerrainTest, CoordinatedCandidateIsNotCommittedOnFailure) {
  project::YazeProject owner;
  owner.name = "Expanded";
  owner.filepath = "Example.yaze";
  MinishTerrain d;
  d.Create({});
  auto candidate = owner;
  ASSERT_TRUE(d.Prepare(&candidate).ok());
  EXPECT_TRUE(owner.minish_terrain.empty());
  d.Committed(&owner);
  EXPECT_TRUE(d.dirty());
  d.Paint(1, 1, {1, 1, {0x111}});
  auto retry = owner;
  ASSERT_TRUE(d.Prepare(&retry).ok());
  EXPECT_NE(candidate.minish_terrain, retry.minish_terrain);
  owner = std::move(retry);
  d.Committed(&owner);
  EXPECT_FALSE(d.dirty());
  EXPECT_EQ(owner.minish_terrain, d.Serialize());
}

TEST(MinishTerrainTest, ProjectSaveReopenPreservesPagesAndDisabledDrafts) {
  const auto path = test::UniqueTempPath("minish", ".yaze");
  project::YazeProject p;
  p.name = "Minish project";
  p.filepath = path.string();
  project::ApplyCapabilityTier(Tier::kYazeExpanded, &p.feature_flags);
  MinishTerrain d;
  for (int i = 0; i < 16; ++i) {
    d.Select(i);
    d.Create({});
    auto look = d.page()->look;
    look.dark = i == 3;
    look.sheets[1] = 0xdf + i;
    look.palette_set = 1 + i;
    d.SetLook(look);
    d.Paint(i, 31, {1, 1, {0xf00 + i}});
  }
  ASSERT_TRUE(d.Prepare(&p).ok());
  ASSERT_TRUE(d.dirty());
  ASSERT_TRUE(p.Save().ok());
  d.Committed(&p);
  EXPECT_FALSE(d.dirty());
  project::YazeProject loaded;
  ASSERT_TRUE(loaded.Open(path.string()).ok());
  EXPECT_TRUE(MinishTerrain::Available(&loaded, true));
  ASSERT_EQ(loaded.minish_terrain, d.Serialize());
  project::ApplyCapabilityTier(Tier::kVanilla, &loaded.feature_flags);
  ASSERT_TRUE(loaded.Save().ok());
  project::YazeProject disabled;
  ASSERT_TRUE(disabled.Open(path.string()).ok());
  EXPECT_FALSE(MinishTerrain::Available(&disabled, true));
  project::ApplyCapabilityTier(Tier::kYazeExpanded, &disabled.feature_flags);
  EXPECT_TRUE(MinishTerrain::Available(&disabled, true));
  MinishTerrain reopened;
  ASSERT_TRUE(reopened.Load(disabled.minish_terrain).ok());
  for (int i = 0; i < 16; ++i) {
    reopened.Select(i);
    ASSERT_NE(reopened.page(), nullptr);
    EXPECT_EQ(reopened.page()->tiles[992 + i], 0xf00 + i);
    EXPECT_EQ(reopened.page()->look.sheets[1], 0xdf + i);
    EXPECT_EQ(reopened.page()->look.palette_set, 1 + i);
    EXPECT_EQ(reopened.page()->look.dark, i == 3);
  }
  std::filesystem::remove(path);
}

TEST(MinishTerrainTest, MalformedOrConflictingProjectCannotReplaceDraft) {
  MinishTerrain d;
  d.Create({});
  auto before = d.Serialize();
  EXPECT_FALSE(d.Load(before + "A").ok());
  EXPECT_FALSE(d.Load(before + before.substr(2)).ok());
  EXPECT_FALSE(d.Load("M2").ok());
  EXPECT_EQ(d.Serialize(), before);
  project::YazeProject p;
  p.name = "test";
  p.filepath = "test.yaze";
  p.minish_terrain = "newer";
  EXPECT_FALSE(d.Prepare(&p).ok());
  EXPECT_EQ(p.minish_terrain, "newer");
  p.minish_terrain.clear();
  ASSERT_TRUE(d.Prepare(&p).ok());
  ASSERT_TRUE(d.Undo().ok());
  EXPECT_TRUE(d.dirty());
  ASSERT_TRUE(d.Prepare(&p).ok());
  EXPECT_TRUE(p.minish_terrain.empty());
  d.Committed(&p);
  EXPECT_FALSE(d.dirty());
}
}  // namespace
}  // namespace yaze::editor
