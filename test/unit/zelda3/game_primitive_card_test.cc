#include "zelda3/game_primitive_card.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <string>

#include "nlohmann/json.hpp"
#include "unique_temp_path.h"
#include "unit/zelda3/game_primitive_fixture_rom.h"
#include "zelda3/gfx_sheet_consumers.h"

namespace yaze::test {
namespace {

TEST(GamePrimitiveCardTest, NormalizeKindRejectsUnknown) {
  EXPECT_TRUE(zelda3::NormalizePrimitiveKind("tile16").ok());
  EXPECT_TRUE(zelda3::NormalizePrimitiveKind("SHEET").ok());
  EXPECT_FALSE(zelda3::NormalizePrimitiveKind("biome").ok());
}

TEST(GamePrimitiveCardTest, Tile16EmitsCollisionAndPortalHardStop) {
  const auto report = MakeCliffTile16Report();
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "tile16";
  opts.id = 0x064;
  opts.tile16_report = &report;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  EXPECT_EQ(card->kind, "tile16");
  EXPECT_EQ(card->id, "0x064");
  EXPECT_FALSE(card->safe_to_edit);
  EXPECT_NE(std::find(card->hard_stops.begin(), card->hard_stops.end(),
                      "tile_type_64"),
            card->hard_stops.end());
  EXPECT_EQ(std::find(card->hard_stops.begin(), card->hard_stops.end(),
                      "world2_inactive"),
            card->hard_stops.end());
  EXPECT_TRUE(card->collision.present);
  EXPECT_FALSE(card->sources.empty());
}

TEST(GamePrimitiveCardTest, Tile16CliffIsStandableWithoutWorld2StopOnLwBank) {
  const auto report = MakeCliffTile16Report();
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "tile16";
  opts.id = 0x10D;
  opts.map_id = 0x00;
  opts.tile16_report = &report;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  EXPECT_TRUE(card->collision.standable);
  EXPECT_EQ(card->label, "cliff_face");
  EXPECT_EQ(std::find(card->hard_stops.begin(), card->hard_stops.end(),
                      "world2_inactive"),
            card->hard_stops.end());
  EXPECT_TRUE(card->safe_to_edit);
}

TEST(GamePrimitiveCardTest, Tile16SpecialMapStopsWhenWorld2Inactive) {
  auto report = MakeCliffTile16Report();
  report.target_world = 2;
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "tile16";
  opts.id = 0x10D;
  opts.map_id = 0x91;
  opts.tile16_report = &report;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  EXPECT_NE(std::find(card->hard_stops.begin(), card->hard_stops.end(),
                      "world2_inactive"),
            card->hard_stops.end());
  EXPECT_FALSE(card->safe_to_edit);
}

TEST(GamePrimitiveCardTest, SheetJoinsConsumersAndSharedDomainStop) {
  auto inventory = MakeSharedSheetInventory();
  auto catalog = MakeChrCatalogForSheet90();
  zelda3::GfxSheetObjectHit pot;
  pot.room_id = 0x012;
  pot.object_id = 0xFAF;
  pot.role = "liftable-pot";

  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "sheet";
  opts.id = 0x90;
  opts.inventory = &inventory;
  opts.tile16_catalog = &catalog;
  opts.include_tile16_on_sheet = true;
  // object hits are collected only via include_room_objects + ROM; inject via
  // BuildGfxSheetConsumerReport path by calling card after attaching catalog.
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  EXPECT_EQ(card->kind, "sheet");
  EXPECT_EQ(card->id, "0x90");
  EXPECT_GE(card->collision.free_16x16_blocks, 0);
  EXPECT_NE(std::find(card->hard_stops.begin(), card->hard_stops.end(),
                      "shared_sheet_domains"),
            card->hard_stops.end());
  EXPECT_FALSE(card->safe_to_edit);
  EXPECT_FALSE(card->consumers.empty());
  (void)pot;
}

TEST(GamePrimitiveCardTest, ChrFiltersLocalChrIntoTile16Consumers) {
  auto inventory = MakeSharedSheetInventory();
  auto catalog = MakeChrCatalogForSheet90();
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "chr";
  opts.id = 0x90;
  opts.local_chr = 7;
  opts.inventory = &inventory;
  opts.tile16_catalog = &catalog;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  EXPECT_EQ(card->id, "0x90:7");
  EXPECT_TRUE(card->collision.present);
  EXPECT_TRUE(card->collision.high_palette_half);
  ASSERT_FALSE(card->consumers.empty());
  EXPECT_TRUE(card->consumers.front().has_tile16);
  EXPECT_NE(std::find(card->hard_stops.begin(), card->hard_stops.end(),
                      "shared_sheet_domains"),
            card->hard_stops.end());
}

TEST(GamePrimitiveCardTest, ObjectMarksLiftableFaf) {
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "object";
  opts.id = 0xFAF;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  EXPECT_EQ(card->id, "0xFAF");
  EXPECT_TRUE(card->interaction.liftable);
  EXPECT_EQ(card->interaction.role, "liftable-pot");
  ASSERT_FALSE(card->consumers.empty());
  EXPECT_EQ(card->consumers.front().kind, "dungeon_liftable");
}

TEST(GamePrimitiveCardTest, ObjectWithoutRoomLeavesSheetRiskUnknown) {
  auto inventory = MakeSharedSheetInventory();
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "object";
  opts.id = 0xFAF;
  opts.inventory = &inventory;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  EXPECT_NE(std::find(card->hard_stops.begin(), card->hard_stops.end(),
                      "sheet_risk_unknown"),
            card->hard_stops.end());
  EXPECT_FALSE(card->safe_to_edit);
}

TEST(GamePrimitiveCardTest, ObjectRoomJoinFlagsSharedSheetsOnly) {
  auto inventory = MakeSharedSheetInventory();
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "object";
  opts.id = 0xFAF;
  opts.room_id = 0x012;
  opts.inventory = &inventory;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  ASSERT_EQ(card->sheet_ids.size(), 1u);
  EXPECT_EQ(card->sheet_ids[0], 0x90);
  EXPECT_NE(std::find(card->hard_stops.begin(), card->hard_stops.end(),
                      "shared_sheet_domains"),
            card->hard_stops.end());
}

TEST(GamePrimitiveCardTest, ObjectIgnoresUnrelatedSharedSheet) {
  auto inventory = MakePrivateRoomSheetInventory();
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "object";
  opts.id = 0x100;
  opts.room_id = 0x012;
  opts.inventory = &inventory;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  EXPECT_EQ(std::find(card->hard_stops.begin(), card->hard_stops.end(),
                      "shared_sheet_domains"),
            card->hard_stops.end());
  EXPECT_TRUE(card->safe_to_edit);
}

TEST(GamePrimitiveCardTest, SpriteJoinsSpritesetAndAreaRows) {
  auto inventory = MakeSharedSheetInventory();
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "sprite";
  opts.id = 0x90;
  opts.inventory = &inventory;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  EXPECT_GE(card->consumers.size(), 2u);
  EXPECT_EQ(card->interaction.role, "fixture-sprite");
}

TEST(GamePrimitiveCardTest, PaletteFingerprintIsHardStop) {
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "palette";
  opts.id = 0x12;
  opts.map_id = 0x91;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  ASSERT_EQ(card->hard_stops.size(), 1u);
  EXPECT_EQ(card->hard_stops[0], "verify_profile_fingerprint");
  EXPECT_FALSE(card->safe_to_edit);
}

TEST(GamePrimitiveCardTest, OverlayPinsTile16Users) {
  std::map<uint16_t, std::set<std::string>> overlay_users;
  overlay_users[0x10D].insert("ov40");
  overlay_users[0x302].insert("ov40");
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "overlay";
  opts.id = 0x40;
  opts.overlay_users = &overlay_users;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  EXPECT_EQ(card->id, "ov40");
  EXPECT_EQ(card->consumers.size(), 2u);
  EXPECT_NE(std::find(card->hard_stops.begin(), card->hard_stops.end(),
                      "pin_overlay"),
            card->hard_stops.end());
  EXPECT_FALSE(card->safe_to_edit);
}

TEST(GamePrimitiveCardTest, ExamplesMergeFromIndexFile) {
  const auto path = UniqueTempPath("examples", ".json");
  {
    std::ofstream out(path);
    out << R"({
      "examples": [
        {
          "kind": "tile16",
          "id": "0x10D",
          "map_or_room": "0x91",
          "rect_or_pos": "cliff_face brush",
          "artifact_path": ".context/scratchpad/tile16-content-campaign/scratch/abyss_brushes.json",
          "note": "Abyss cliff rim"
        },
        {
          "kind": "sheet",
          "id": "0x3B",
          "map_or_room": "",
          "rect_or_pos": "",
          "artifact_path": ".context/scratchpad/tile16-content-campaign/sheets/FORK_REQUIRED.md",
          "note": "Fork before Abyss CHR edits"
        }
      ]
    })";
  }
  auto loaded = zelda3::LoadPrimitiveExamplesFromFile(path.string());
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_EQ(loaded->size(), 2u);

  auto report = MakeCliffTile16Report();
  report.oost_present = false;  // avoid world2 stop dominating
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "tile16";
  opts.id = 0x10D;
  opts.tile16_report = &report;
  opts.examples_index = &*loaded;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  ASSERT_EQ(card->examples.size(), 1u);
  EXPECT_EQ(card->examples[0].map_or_room, "0x91");
  EXPECT_TRUE(card->safe_to_edit);

  const auto json = zelda3::GamePrimitiveCardToJson(*card);
  EXPECT_EQ(json["kind"], "tile16");
  EXPECT_TRUE(json.contains("examples"));
  EXPECT_TRUE(json.contains("hard_stops"));
  EXPECT_TRUE(json.contains("collision"));
}

TEST(GamePrimitiveCardTest, OverlayWithoutConsumersIsUnverified) {
  std::map<uint16_t, std::set<std::string>> overlay_users;
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "overlay";
  opts.id = 0x91;
  opts.overlay_users = &overlay_users;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  EXPECT_NE(std::find(card->hard_stops.begin(), card->hard_stops.end(),
                      "overlay_usage_unverified"),
            card->hard_stops.end());
  EXPECT_FALSE(card->safe_to_edit);
}

TEST(GamePrimitiveCardTest, SheetConsumersSummarizeUnlessFullList) {
  auto inventory = MakeSharedSheetInventory();
  auto catalog = MakeChrCatalogForSheet90();
  zelda3::GamePrimitiveCardOptions opts;
  opts.kind = "sheet";
  opts.id = 0x90;
  opts.inventory = &inventory;
  opts.tile16_catalog = &catalog;
  opts.include_tile16_on_sheet = true;
  auto card = zelda3::BuildGamePrimitiveCard(opts);
  ASSERT_TRUE(card.ok()) << card.status();
  EXPECT_GE(card->consumer_count, static_cast<int>(card->consumers.size()));
  const auto json = zelda3::GamePrimitiveCardToJson(*card);
  EXPECT_TRUE(json.contains("consumer_counts"));
  EXPECT_FALSE(json["collision"].contains("standable"));
}

TEST(GamePrimitiveCardTest, CollectPrimitiveHardStopsHelperIsIdempotent) {
  zelda3::GamePrimitiveCard partial;
  partial.kind = "sheet";
  partial.hard_stops = {"shared_sheet_domains"};
  zelda3::GamePrimitiveCardOptions opts;
  auto stops = zelda3::CollectPrimitiveHardStops(opts, partial);
  EXPECT_EQ(stops.size(), 1u);
  EXPECT_EQ(stops[0], "shared_sheet_domains");
}

}  // namespace
}  // namespace yaze::test
