// overworld-map-diff: what changed on an overworld screen between a baseline
// ROM and the current ROM. The compare rules are pure functions over plain
// snapshots, so these tests need no ROM.

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "cli/handlers/game/overworld_map_diff_commands.h"
#include "rom/rom.h"

namespace yaze::cli {
namespace {

using handlers::DiffMapEntities;
using handlers::DiffMapSnapshots;
using handlers::DiffTile16Grids;
using handlers::kMapDiffScreenTiles;
using handlers::MapDiffEntity;
using handlers::MapDiffEntityResult;
using handlers::MapDiffJson;
using handlers::MapDiffNotes;
using handlers::MapDiffResult;
using handlers::MapDiffSentences;
using handlers::MapDiffSnapshot;
using handlers::MapDiffStateName;
using handlers::MapDiffTileChange;

MapDiffEntity Entity(const std::string& kind, int id, int x, int y,
                     const std::string& detail = "") {
  MapDiffEntity entity;
  entity.kind = kind;
  entity.id = id;
  entity.x = x;
  entity.y = y;
  entity.detail = detail;
  return entity;
}

MapDiffEntity Sprite(int id, int x, int y) {
  return Entity("sprite", id, x, y);
}

// A present screen with a full 32x32 grid of one Tile16.
MapDiffSnapshot Screen(int map_id = 0x19, uint16_t fill = 0x0034) {
  MapDiffSnapshot snapshot;
  snapshot.map_id = map_id;
  snapshot.parent = map_id;
  snapshot.tiles.assign(kMapDiffScreenTiles * kMapDiffScreenTiles, fill);
  return snapshot;
}

bool Contains(const std::vector<std::string>& lines, const std::string& line) {
  return std::find(lines.begin(), lines.end(), line) != lines.end();
}

// ---------------------------------------------------------------------------
// Tile16 cells
// ---------------------------------------------------------------------------

TEST(OverworldMapDiffTile16Test, IdenticalGridsAreNoChange) {
  const std::vector<uint16_t> grid = {1, 2, 3, 4, 5, 6};
  EXPECT_TRUE(DiffTile16Grids(grid, grid, 3).empty());
}

TEST(OverworldMapDiffTile16Test, ChangedCellsReportPositionBeforeAndAfter) {
  const std::vector<uint16_t> before = {1, 2, 3, 4, 5, 6};
  const std::vector<uint16_t> after = {1, 9, 3, 4, 5, 7};

  const std::vector<MapDiffTileChange> changes =
      DiffTile16Grids(before, after, 3);
  ASSERT_EQ(changes.size(), 2u);
  EXPECT_EQ(changes[0].x, 1);
  EXPECT_EQ(changes[0].y, 0);
  EXPECT_EQ(changes[0].before, 2);
  EXPECT_EQ(changes[0].after, 9);
  EXPECT_EQ(changes[1].x, 2);
  EXPECT_EQ(changes[1].y, 1);
  EXPECT_EQ(changes[1].before, 6);
  EXPECT_EQ(changes[1].after, 7);
}

TEST(OverworldMapDiffTile16Test, CellsMissingFromOneGridAreSkipped) {
  const std::vector<uint16_t> before = {1, 2, 3, 4};
  const std::vector<uint16_t> after = {1, 2};
  EXPECT_TRUE(DiffTile16Grids(before, after, 2).empty());
  EXPECT_TRUE(DiffTile16Grids(before, before, 0).empty());
}

// A Tile16 that was placed (added), cleared back (removed) or swapped is the
// same kind of change at this level: one cell, before and after.
TEST(OverworldMapDiffTile16Test, SnapshotDiffReportsOneSentencePerCell) {
  const MapDiffSnapshot before = Screen();
  MapDiffSnapshot after = Screen();
  after.tiles[2 * kMapDiffScreenTiles + 3] = 0x0122;
  after.tiles[31 * kMapDiffScreenTiles + 31] = 0x0001;

  const MapDiffResult diff = DiffMapSnapshots(before, after);
  EXPECT_TRUE(diff.HasChanges());
  EXPECT_EQ(diff.ChangedCategories(), std::vector<std::string>{"tile16"});
  ASSERT_EQ(diff.tiles.size(), 2u);
  EXPECT_EQ(MapDiffSentences(diff),
            (std::vector<std::string>{
                "tile16 at (3,2) changed from 0x0034 to 0x0122",
                "tile16 at (31,31) changed from 0x0034 to 0x0001"}));

  const auto json = nlohmann::json::parse(MapDiffJson(diff));
  EXPECT_EQ(json.at("map"), "0x19");
  EXPECT_EQ(json.at("changed"), true);
  EXPECT_EQ(json.at("categories"), nlohmann::json::array({"tile16"}));
  const auto& tile16 = json.at("tile16");
  EXPECT_EQ(tile16.at("compared"), true);
  EXPECT_EQ(tile16.at("changed_cells"), 2);
  ASSERT_EQ(tile16.at("cells").size(), 2u);
  EXPECT_EQ(tile16.at("cells")[0].at("x"), 3);
  EXPECT_EQ(tile16.at("cells")[0].at("y"), 2);
  EXPECT_EQ(tile16.at("cells")[0].at("before"), "0x0034");
  EXPECT_EQ(tile16.at("cells")[0].at("after"), "0x0122");
}

TEST(OverworldMapDiffTile16Test, IdenticalScreensAreNoChange) {
  const MapDiffSnapshot before = Screen();
  const MapDiffSnapshot after = Screen();

  const MapDiffResult diff = DiffMapSnapshots(before, after);
  EXPECT_FALSE(diff.HasChanges());
  EXPECT_TRUE(diff.ChangedCategories().empty());
  EXPECT_TRUE(MapDiffSentences(diff).empty());
  EXPECT_TRUE(MapDiffNotes(diff).empty());

  const auto json = nlohmann::json::parse(MapDiffJson(diff));
  EXPECT_EQ(json.at("changed"), false);
  EXPECT_EQ(json.at("tile16").at("changed_cells"), 0);
}

// Cells that could not be read are not "unchanged": the diff says they were
// not compared.
TEST(OverworldMapDiffTile16Test, UnreadableCellsAreNotedNotCompared) {
  MapDiffSnapshot before = Screen();
  before.tiles.clear();
  before.tile_error = "map32 data is out of range";
  MapDiffSnapshot after = Screen();
  after.tiles[5] = 0x0200;

  const MapDiffResult diff = DiffMapSnapshots(before, after);
  EXPECT_TRUE(diff.tiles.empty());
  EXPECT_EQ(diff.tile_note, "baseline ROM: map32 data is out of range");
  EXPECT_TRUE(diff.ChangedCategories().empty());
  EXPECT_TRUE(Contains(MapDiffNotes(diff),
                       "tile16 cells were not compared: baseline ROM: map32 "
                       "data is out of range"));

  const auto json = nlohmann::json::parse(MapDiffJson(diff));
  EXPECT_EQ(json.at("tile16").at("compared"), false);
}

// ---------------------------------------------------------------------------
// Entities: sprites, entrances, exits, items
// ---------------------------------------------------------------------------

TEST(OverworldMapDiffEntitiesTest, IdenticalListsAreNoChange) {
  const std::vector<MapDiffEntity> list = {Sprite(0x08, 4, 5),
                                           Sprite(0x41, 10, 12)};
  const MapDiffEntityResult diff = DiffMapEntities(list, list);
  EXPECT_FALSE(diff.HasChanges());
  EXPECT_EQ(diff.before_count, 2);
  EXPECT_EQ(diff.after_count, 2);
}

TEST(OverworldMapDiffEntitiesTest, AddedEntityIsReported) {
  const std::vector<MapDiffEntity> before = {Sprite(0x08, 4, 5)};
  const std::vector<MapDiffEntity> after = {Sprite(0x08, 4, 5),
                                            Sprite(0x41, 10, 12)};
  const MapDiffEntityResult diff = DiffMapEntities(before, after);
  ASSERT_EQ(diff.added.size(), 1u);
  EXPECT_TRUE(diff.removed.empty());
  EXPECT_TRUE(diff.moved.empty());
  EXPECT_EQ(diff.added[0].index, 1);
  EXPECT_EQ(diff.added[0].entity.id, 0x41);
}

TEST(OverworldMapDiffEntitiesTest, RemovedEntityIsReported) {
  const std::vector<MapDiffEntity> before = {Sprite(0x08, 4, 5),
                                             Sprite(0x41, 10, 12)};
  const std::vector<MapDiffEntity> after = {Sprite(0x41, 10, 12)};
  const MapDiffEntityResult diff = DiffMapEntities(before, after);
  ASSERT_EQ(diff.removed.size(), 1u);
  EXPECT_TRUE(diff.added.empty());
  EXPECT_TRUE(diff.moved.empty());
  EXPECT_EQ(diff.removed[0].index, 0);
  EXPECT_EQ(diff.removed[0].entity.id, 0x08);
}

TEST(OverworldMapDiffEntitiesTest, MovedEntityReportsFromAndTo) {
  const std::vector<MapDiffEntity> before = {Sprite(0x08, 4, 5),
                                             Sprite(0x41, 10, 12)};
  const std::vector<MapDiffEntity> after = {Sprite(0x08, 6, 5),
                                            Sprite(0x41, 10, 12)};
  const MapDiffEntityResult diff = DiffMapEntities(before, after);
  EXPECT_TRUE(diff.added.empty());
  EXPECT_TRUE(diff.removed.empty());
  ASSERT_EQ(diff.moved.size(), 1u);
  EXPECT_EQ(diff.moved[0].before.entity.x, 4);
  EXPECT_EQ(diff.moved[0].after.entity.x, 6);
}

TEST(OverworldMapDiffEntitiesTest, DetailChangeInPlaceIsChangedNotMoved) {
  const std::vector<MapDiffEntity> before = {Entity("item", 0x86, 7, 9, "bg1")};
  const std::vector<MapDiffEntity> after = {Entity("item", 0x86, 7, 9, "bg2")};
  const MapDiffEntityResult diff = DiffMapEntities(before, after);
  EXPECT_TRUE(diff.moved.empty());
  ASSERT_EQ(diff.changed.size(), 1u);
  EXPECT_EQ(diff.changed[0].before.entity.detail, "bg1");
  EXPECT_EQ(diff.changed[0].after.entity.detail, "bg2");
}

// Two identical sprites both move: nothing says which went where.
TEST(OverworldMapDiffEntitiesTest, AmbiguousMovesAreRemovedAndAdded) {
  const std::vector<MapDiffEntity> before = {Sprite(0x08, 1, 1),
                                             Sprite(0x08, 2, 2)};
  const std::vector<MapDiffEntity> after = {Sprite(0x08, 3, 3),
                                            Sprite(0x08, 4, 4)};
  const MapDiffEntityResult diff = DiffMapEntities(before, after);
  EXPECT_TRUE(diff.moved.empty());
  EXPECT_EQ(diff.removed.size(), 2u);
  EXPECT_EQ(diff.added.size(), 2u);
}

TEST(OverworldMapDiffEntitiesTest, KindsDoNotMatchEachOther) {
  const std::vector<MapDiffEntity> before = {Entity("entrance", 0x12, 4, 5)};
  const std::vector<MapDiffEntity> after = {Entity("hole", 0x12, 4, 5)};
  const MapDiffEntityResult diff = DiffMapEntities(before, after);
  EXPECT_EQ(diff.removed.size(), 1u);
  EXPECT_EQ(diff.added.size(), 1u);
}

// ---------------------------------------------------------------------------
// Whole-screen diff
// ---------------------------------------------------------------------------

TEST(OverworldMapDiffSnapshotTest, SpritesAreComparedPerGameState) {
  MapDiffSnapshot before = Screen();
  before.sprites[0] = {Sprite(0x08, 4, 5)};
  before.sprites[1] = {Sprite(0x08, 4, 5), Sprite(0x41, 10, 12)};
  before.sprites[2] = {Sprite(0x41, 10, 12)};
  MapDiffSnapshot after = Screen();
  after.sprites[0] = {Sprite(0x08, 4, 5)};                        // no change
  after.sprites[1] = {Sprite(0x08, 6, 5), Sprite(0x41, 10, 12)};  // one moved
  after.sprites[2] = {Sprite(0x53, 20, 20)};  // one removed, one added

  const MapDiffResult diff = DiffMapSnapshots(before, after);
  EXPECT_TRUE(diff.HasSpriteChanges());
  EXPECT_EQ(diff.ChangedCategories(), std::vector<std::string>{"sprites"});
  EXPECT_FALSE(diff.sprites[0].HasChanges());
  ASSERT_EQ(diff.sprites[1].moved.size(), 1u);
  ASSERT_EQ(diff.sprites[2].removed.size(), 1u);
  ASSERT_EQ(diff.sprites[2].added.size(), 1u);

  EXPECT_EQ(MapDiffSentences(diff),
            (std::vector<std::string>{
                "sprite 0x08 moved from (4,5) to (6,5) in game state " +
                    MapDiffStateName(1),
                "sprite 0x41 removed from (10,12) in game state " +
                    MapDiffStateName(2),
                "sprite 0x53 added at (20,20) in game state " +
                    MapDiffStateName(2)}));

  const auto json = nlohmann::json::parse(MapDiffJson(diff));
  const auto& states = json.at("sprites");
  ASSERT_EQ(states.size(), 3u);
  EXPECT_EQ(states[0].at("state_index"), 0);
  EXPECT_EQ(states[1].at("state"), MapDiffStateName(1));
  ASSERT_EQ(states[1].at("moved").size(), 1u);
  EXPECT_EQ(states[1].at("moved")[0].at("id"), "0x08");
  EXPECT_EQ(states[1].at("moved")[0].at("from").at("x"), 4);
  EXPECT_EQ(states[1].at("moved")[0].at("to").at("x"), 6);
  EXPECT_EQ(states[2].at("added")[0].at("id"), "0x53");
  EXPECT_EQ(states[2].at("removed")[0].at("id"), "0x41");
}

TEST(OverworldMapDiffSnapshotTest, EntrancesExitsAndItemsAreReported) {
  MapDiffSnapshot before = Screen();
  before.entrances = {Entity("entrance", 0x12, 4, 5)};
  MapDiffEntity exit_before = Entity("exit", 0x0112, 8, 9, "door A");
  exit_before.id_width = 4;
  before.exits = {exit_before};
  MapDiffEntity item_before = Entity("item", 0x86, 7, 9, "bg1");
  item_before.name = "Heart";
  before.items = {item_before};

  MapDiffSnapshot after = Screen();
  after.entrances = {Entity("entrance", 0x12, 4, 7),
                     Entity("hole", 0x30, 20, 20)};
  MapDiffEntity exit_after = exit_before;
  exit_after.detail = "door B";
  after.exits = {exit_after};
  after.items = {};

  const MapDiffResult diff = DiffMapSnapshots(before, after);
  EXPECT_EQ(diff.ChangedCategories(),
            (std::vector<std::string>{"entrances", "exits", "items"}));

  const std::vector<std::string> lines = MapDiffSentences(diff);
  EXPECT_TRUE(Contains(lines, "entrance 0x12 moved from (4,5) to (4,7)"));
  EXPECT_TRUE(Contains(lines, "hole 0x30 added at (20,20)"));
  EXPECT_TRUE(Contains(
      lines, "exit to room 0x0112 at (8,9) changed from door A to door B"));
  EXPECT_TRUE(Contains(lines, "item 0x86 (Heart) removed from (7,9), bg1"));
  EXPECT_EQ(lines.size(), 4u);
}

TEST(OverworldMapDiffSnapshotTest, AreaParentChangeIsReported) {
  MapDiffSnapshot before = Screen(0x19);
  before.parent = 0x18;
  const MapDiffSnapshot after = Screen(0x19);

  const MapDiffResult diff = DiffMapSnapshots(before, after);
  EXPECT_EQ(diff.ChangedCategories(), std::vector<std::string>{"area"});
  EXPECT_EQ(MapDiffSentences(diff),
            std::vector<std::string>{"area parent changed from 0x18 to 0x19"});
}

TEST(OverworldMapDiffSnapshotTest, ChildScreenNotesWhereItsSpritesLive) {
  MapDiffSnapshot before = Screen(0x19);
  before.parent = 0x18;
  const MapDiffSnapshot after = before;

  const MapDiffResult diff = DiffMapSnapshots(before, after);
  EXPECT_FALSE(diff.HasChanges());
  const std::vector<std::string> notes = MapDiffNotes(diff);
  ASSERT_EQ(notes.size(), 1u);
  EXPECT_NE(notes[0].find("area 0x18"), std::string::npos) << notes[0];
}

TEST(OverworldMapDiffSnapshotTest, MapMissingFromOneRomIsAPresenceChange) {
  MapDiffSnapshot before;
  before.map_id = 0xA5;
  before.present = false;
  MapDiffSnapshot after = Screen(0xA5);
  after.sprites[0] = {Sprite(0x08, 4, 5)};

  const MapDiffResult diff = DiffMapSnapshots(before, after);
  EXPECT_TRUE(diff.HasChanges());
  EXPECT_EQ(diff.ChangedCategories(), std::vector<std::string>{"presence"});
  EXPECT_EQ(MapDiffSentences(diff),
            std::vector<std::string>{"map exists only in the after ROM"});

  const MapDiffResult reverse = DiffMapSnapshots(after, before);
  EXPECT_EQ(MapDiffSentences(reverse),
            std::vector<std::string>{"map exists only in the baseline ROM"});

  const auto json = nlohmann::json::parse(MapDiffJson(diff));
  EXPECT_EQ(json.at("presence").at("before"), false);
  EXPECT_EQ(json.at("presence").at("after"), true);
}

TEST(OverworldMapDiffJsonTest, OutputIsStableAndOrdered) {
  const MapDiffSnapshot before = Screen();
  MapDiffSnapshot after = Screen();
  after.tiles[0] = 0x0100;
  after.sprites[0] = {Sprite(0x08, 4, 5)};

  const std::string first = MapDiffJson(DiffMapSnapshots(before, after));
  EXPECT_EQ(first, MapDiffJson(DiffMapSnapshots(before, after)));
  // Keys come out in a fixed order, not alphabetical.
  EXPECT_EQ(first.rfind(R"({"map":"0x19","changed":true,"categories":)", 0), 0u)
      << first;
  const auto json = nlohmann::json::parse(first);
  EXPECT_EQ(json.at("categories"),
            nlohmann::json::array({"tile16", "sprites"}));
}

// ---------------------------------------------------------------------------
// Handler argument checks (no overworld data needed)
// ---------------------------------------------------------------------------

TEST(OverworldMapDiffCommandTest, RejectsMissingBaselineAndBadSelectors) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  handlers::OverworldMapDiffCommandHandler handler;
  std::string output;

  EXPECT_FALSE(handler.Run({"--map=0x19"}, &rom, &output).ok());
  EXPECT_FALSE(handler.Run({"--baseline=before.sfc"}, &rom, &output).ok());
  EXPECT_FALSE(
      handler
          .Run({"--baseline=before.sfc", "--map=0x19", "--all"}, &rom, &output)
          .ok());
}

}  // namespace
}  // namespace yaze::cli
