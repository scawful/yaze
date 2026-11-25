#include "zelda3/dungeon/graphics_kit_index.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <vector>

#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "zelda3/dungeon/abyss_gbc_style.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"

namespace yaze::zelda3 {
namespace {

TEST(GraphicsKitIndexTest, EmptySourcesYieldEmptyIndexAndVanillaRoomSummary) {
  const auto index = GraphicsKitIndex::Build({});
  EXPECT_TRUE(index.ListKits().empty());
  EXPECT_EQ(index.FindKit("missing"), nullptr);
  EXPECT_TRUE(index.KitsForRoom(0x12).empty());
  EXPECT_TRUE(index.RoomsUsingSheet(0x10).empty());

  Room room(0x12, nullptr);
  room.mutable_blocks()[0] = 0x20;
  room.mutable_blocks()[15] = 113;  // compressed 2bpp sheet
  const auto summary = index.SummarizeRoom(room);
  EXPECT_EQ(summary.room_id, 0x12);
  EXPECT_EQ(summary.slots[0].sheet_id, 0x20);
  EXPECT_EQ(summary.slots[0].bpp, 3);
  EXPECT_EQ(summary.slots[0].source, RoomGraphicsSlotSource::kVanilla);
  EXPECT_EQ(summary.slots[15].sheet_id, 113);
  EXPECT_EQ(summary.slots[15].bpp, 2);
}

TEST(GraphicsKitIndexTest, MergesWallKitsAndAlternateStylesBidirectionally) {
  const auto root = yaze::test::UniqueTempPath("graphics-kit-index-test");
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root / "Dungeons/Data/wall_profiles");
  std::filesystem::create_directories(root / "Dungeons/Data/kits");

  // Create minimal wall_profiles.json + sample words/kit files.
  {
    std::ofstream out(root / "Dungeons/Data/wall_profiles/wall_profiles.json");
    out << R"json({
      "profiles": [
        {"id": 1, "name": "stone_keep", "words": "stone_keep", "kit": "StoneKit"}
      ],
      "groups": [
        {"name": "Keep North", "profile": "stone_keep", "rooms": ["0x010", "0x011"]}
      ]
    })json";
  }
  {
    std::ofstream out(root /
                      "Dungeons/Data/wall_profiles/stone_keep.words.json");
    out << R"json({"profile": "stone_keep", "classes": {"100": ["$1453"]}})json";
  }
  {
    std::ofstream out(root / "Dungeons/Data/kits/StoneKit.kit.json");
    out << R"json({"name": "StoneKit", "sheet_overrides": {}})json";
  }

  auto manifest = DungeonStyleManifest::LoadFromFile(
      root / "Dungeons/Data/wall_profiles/wall_profiles.json");
  ASSERT_TRUE(manifest.ok()) << manifest.status();
  auto wall_kits = ProjectWallKitResolver::LoadFromCodeFolder(root);
  ASSERT_TRUE(wall_kits.ok()) << wall_kits.status();
  ASSERT_TRUE(wall_kits->has_value());

  auto style_cfg = abyss_gbc::StyleConfig::Parse(R"json({
    "schema_version": 1,
    "styles": [
      {"name": "moss_crypt", "rooms": ["010"], "more_rooms": ["022"]}
    ]
  })json");
  ASSERT_TRUE(style_cfg.ok()) << style_cfg.status();

  auto coverage = abyss_gbc::Coverage::Parse(R"json({
    "styles": {
      "moss_crypt": {
        "rooms": ["010", "022"],
        "sheets": {
          "18": {"slot": 3, "remapped": true, "stream": "moss_crypt.24"}
        }
      }
    }
  })json");
  ASSERT_TRUE(coverage.ok()) << coverage.status();

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  GameData game_data;
  game_data.graphics_buffer.assign(223 * 4096, 0);
  game_data.main_blockset_ids[0][0] = 0x18;  // 24 decimal

  GraphicsKitIndex::Sources sources;
  sources.wall_kits = &(**wall_kits);
  sources.style_manifest = &(*manifest);
  sources.alternate_styles = &(*style_cfg);
  sources.alternate_coverage = &(*coverage);
  sources.rom = &rom;
  sources.game_data = &game_data;

  const auto index = GraphicsKitIndex::Build(sources);
  const auto* stone = index.FindKit("StoneKit");
  ASSERT_NE(stone, nullptr);
  EXPECT_EQ(stone->source_kind, GraphicsKitSourceKind::kProjectWallKit);
  EXPECT_TRUE(stone->HasPart(kPartWalls));
  EXPECT_EQ(stone->rooms, (std::vector<int>{0x10, 0x11}));

  const auto* moss = index.FindKit("style:moss_crypt");
  ASSERT_NE(moss, nullptr);
  EXPECT_EQ(moss->source_kind, GraphicsKitSourceKind::kAlternateStyle);
  EXPECT_TRUE(moss->HasPart(kPartSheets));
  EXPECT_TRUE(moss->HasPart(kPartPalette));
  EXPECT_EQ(moss->rooms, (std::vector<int>{0x10, 0x22}));
  EXPECT_EQ(moss->overridden_sheets, (std::vector<uint16_t>{24}));

  EXPECT_EQ(index.KitsForRoom(0x10).size(), 2u);
  EXPECT_EQ(index.KitsForRoom(0x22).size(), 1u);

  Room room(0x10, &rom, &game_data);
  room.mutable_blocks()[3] = 24;
  room.mutable_blocks()[4] = 30;
  std::map<uint16_t, std::vector<uint8_t>> overrides;
  overrides[30] = std::vector<uint8_t>(4096, 3);
  room.SetGraphicsSheetOverrides(std::move(overrides));

  const auto summary = index.SummarizeRoom(room);
  EXPECT_EQ(summary.active_kit_ids.size(), 2u);
  EXPECT_EQ(summary.slots[3].source, RoomGraphicsSlotSource::kAlternateStyle);
  EXPECT_EQ(summary.slots[3].source_label, "moss_crypt");
  EXPECT_EQ(summary.slots[4].source, RoomGraphicsSlotSource::kOverride);
  EXPECT_EQ(summary.slots[4].source_label, "Room override");

  std::filesystem::remove_all(root);
}

}  // namespace
}  // namespace yaze::zelda3
