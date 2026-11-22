// dungeon-room-diff: what changed in a room between a baseline ROM and the
// current ROM. The matching rules are pure functions over plain snapshots;
// one fixture runs the handler on a synthetic ROM to prove the shared Room
// loaders feed it.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "app/editor/dungeon/dungeon_proposal_overlay.h"
#include "cli/handlers/game/dungeon_room_diff_commands.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "unit/zelda3/dungeon/room_census_test_rom.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"

namespace yaze::cli {
namespace {

using handlers::DiffRoomSnapshots;
using handlers::RoomDiffDoor;
using handlers::RoomDiffJson;
using handlers::RoomDiffObject;
using handlers::RoomDiffOverlayJson;
using handlers::RoomDiffResult;
using handlers::RoomDiffSentences;
using handlers::RoomDiffSnapshot;
using handlers::RoomDiffSprite;

RoomDiffObject Obj(int id, int x, int y, int size = 0, int layer = 0) {
  RoomDiffObject object;
  object.id = id;
  object.x = x;
  object.y = y;
  object.size = size;
  object.layer = layer;
  return object;
}

RoomDiffSprite Spr(int id, int x, int y, int key_drop = 0) {
  RoomDiffSprite sprite;
  sprite.id = id;
  sprite.x = x;
  sprite.y = y;
  sprite.key_drop = key_drop;
  return sprite;
}

RoomDiffDoor Door(int position, int direction, int type) {
  RoomDiffDoor door;
  door.position = position;
  door.direction = direction;
  door.type = type;
  door.direction_name = "north";
  door.tile_x = 10 + position;
  door.tile_y = 4;
  return door;
}

RoomDiffSnapshot Snapshot(int room_id = 0x25) {
  RoomDiffSnapshot snapshot;
  snapshot.room_id = room_id;
  return snapshot;
}

bool Contains(const std::vector<std::string>& lines, const std::string& line) {
  return std::find(lines.begin(), lines.end(), line) != lines.end();
}

// ---------------------------------------------------------------------------
// Objects
// ---------------------------------------------------------------------------

TEST(DungeonRoomDiffObjectsTest, IdenticalListsAreNoChange) {
  RoomDiffSnapshot before = Snapshot();
  before.objects = {Obj(0x135, 12, 40), Obj(0x21, 5, 5, 3, 1)};
  const RoomDiffSnapshot after = before;

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  EXPECT_FALSE(diff.HasChanges());
  EXPECT_FALSE(diff.HasObjectChanges());
  EXPECT_TRUE(diff.ChangedCategories().empty());
  EXPECT_TRUE(RoomDiffSentences(diff).empty());
  EXPECT_EQ(diff.objects_before, 2);
  EXPECT_EQ(diff.objects_after, 2);

  const auto json = nlohmann::json::parse(RoomDiffJson(diff));
  EXPECT_EQ(json.at("room"), "0x25");
  EXPECT_EQ(json.at("changed"), false);
  EXPECT_TRUE(json.at("objects").at("added").empty());
  EXPECT_TRUE(json.at("objects").at("removed").empty());
  EXPECT_TRUE(json.at("objects").at("moved").empty());
}

TEST(DungeonRoomDiffObjectsTest, AddedObjectIsReported) {
  RoomDiffSnapshot before = Snapshot();
  before.objects = {Obj(0x21, 5, 5)};
  RoomDiffSnapshot after = before;
  after.objects.push_back(Obj(0x135, 12, 40));

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  ASSERT_EQ(diff.objects_added.size(), 1u);
  EXPECT_TRUE(diff.objects_removed.empty());
  EXPECT_TRUE(diff.objects_moved.empty());
  EXPECT_EQ(diff.objects_added[0].index, 1);
  EXPECT_EQ(diff.objects_added[0].object.id, 0x135);
  EXPECT_EQ(diff.ChangedCategories(), std::vector<std::string>{"objects"});
  EXPECT_EQ(RoomDiffSentences(diff),
            std::vector<std::string>{
                "object 0x135 added at (12,40) layer 0 size 0x00"});
}

TEST(DungeonRoomDiffObjectsTest, RemovedObjectIsReported) {
  RoomDiffSnapshot before = Snapshot();
  before.objects = {Obj(0x21, 5, 5), Obj(0x135, 12, 40)};
  RoomDiffSnapshot after = Snapshot();
  after.objects = {Obj(0x21, 5, 5)};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  ASSERT_EQ(diff.objects_removed.size(), 1u);
  EXPECT_TRUE(diff.objects_added.empty());
  EXPECT_TRUE(diff.objects_moved.empty());
  EXPECT_EQ(diff.objects_removed[0].index, 1);
  EXPECT_EQ(RoomDiffSentences(diff),
            std::vector<std::string>{
                "object 0x135 removed from (12,40) layer 0 size 0x00"});
}

TEST(DungeonRoomDiffObjectsTest, MovedObjectReportsFromAndTo) {
  RoomDiffSnapshot before = Snapshot();
  before.objects = {Obj(0x21, 5, 5), Obj(0x135, 12, 40)};
  RoomDiffSnapshot after = Snapshot();
  after.objects = {Obj(0x21, 5, 5), Obj(0x135, 12, 42)};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  EXPECT_TRUE(diff.objects_added.empty());
  EXPECT_TRUE(diff.objects_removed.empty());
  ASSERT_EQ(diff.objects_moved.size(), 1u);
  EXPECT_EQ(diff.objects_moved[0].before.object.y, 40);
  EXPECT_EQ(diff.objects_moved[0].after.object.y, 42);
  EXPECT_FALSE(diff.object_order_changed);
  EXPECT_EQ(
      RoomDiffSentences(diff),
      std::vector<std::string>{"object 0x135 moved from (12,40) to (12,42)"});

  const auto json = nlohmann::json::parse(RoomDiffJson(diff));
  const auto& moved = json.at("objects").at("moved");
  ASSERT_EQ(moved.size(), 1u);
  EXPECT_EQ(moved[0].at("id"), "0x135");
  EXPECT_EQ(moved[0].at("from").at("x"), 12);
  EXPECT_EQ(moved[0].at("from").at("y"), 40);
  EXPECT_EQ(moved[0].at("to").at("x"), 12);
  EXPECT_EQ(moved[0].at("to").at("y"), 42);
  EXPECT_EQ(json.at("categories"), nlohmann::json::array({"objects"}));
}

TEST(DungeonRoomDiffObjectsTest, LayerChangeIsAMoveThatNamesBothLayers) {
  RoomDiffSnapshot before = Snapshot();
  before.objects = {Obj(0x21, 5, 5, 0, 0)};
  RoomDiffSnapshot after = Snapshot();
  after.objects = {Obj(0x21, 5, 5, 0, 1)};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  ASSERT_EQ(diff.objects_moved.size(), 1u);
  EXPECT_EQ(RoomDiffSentences(diff),
            std::vector<std::string>{
                "object 0x21 moved from (5,5) layer 0 to (5,5) layer 1"});
}

TEST(DungeonRoomDiffObjectsTest, SizeChangeInPlaceIsAResize) {
  RoomDiffSnapshot before = Snapshot();
  before.objects = {Obj(0x21, 5, 5, 0)};
  RoomDiffSnapshot after = Snapshot();
  after.objects = {Obj(0x21, 5, 5, 3)};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  EXPECT_TRUE(diff.objects_added.empty());
  EXPECT_TRUE(diff.objects_removed.empty());
  EXPECT_TRUE(diff.objects_moved.empty());
  ASSERT_EQ(diff.objects_resized.size(), 1u);
  EXPECT_EQ(RoomDiffSentences(diff),
            std::vector<std::string>{
                "object 0x21 at (5,5) resized from 0x00 to 0x03"});
}

// Two identical objects both move: nothing says which went where, so neither
// is called "moved".
TEST(DungeonRoomDiffObjectsTest, AmbiguousMovesAreRemovedAndAdded) {
  RoomDiffSnapshot before = Snapshot();
  before.objects = {Obj(0x21, 1, 1), Obj(0x21, 2, 2)};
  RoomDiffSnapshot after = Snapshot();
  after.objects = {Obj(0x21, 3, 3), Obj(0x21, 4, 4)};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  EXPECT_TRUE(diff.objects_moved.empty());
  EXPECT_EQ(diff.objects_removed.size(), 2u);
  EXPECT_EQ(diff.objects_added.size(), 2u);
}

// One of two identical objects stays put: the exact pass pairs it first, and
// the remaining one is then a unique candidate, so it is a move.
TEST(DungeonRoomDiffObjectsTest, ExactMatchesResolveBeforeMoves) {
  RoomDiffSnapshot before = Snapshot();
  before.objects = {Obj(0x21, 1, 1), Obj(0x21, 2, 2)};
  RoomDiffSnapshot after = Snapshot();
  after.objects = {Obj(0x21, 1, 1), Obj(0x21, 9, 9)};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  EXPECT_TRUE(diff.objects_added.empty());
  EXPECT_TRUE(diff.objects_removed.empty());
  ASSERT_EQ(diff.objects_moved.size(), 1u);
  EXPECT_EQ(diff.objects_moved[0].before.index, 1);
  EXPECT_EQ(diff.objects_moved[0].before.object.x, 2);
  EXPECT_EQ(diff.objects_moved[0].after.object.x, 9);
}

TEST(DungeonRoomDiffObjectsTest, ReorderedListReportsDrawOrder) {
  RoomDiffSnapshot before = Snapshot();
  before.objects = {Obj(0x21, 1, 1), Obj(0x22, 2, 2)};
  RoomDiffSnapshot after = Snapshot();
  after.objects = {Obj(0x22, 2, 2), Obj(0x21, 1, 1)};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  EXPECT_TRUE(diff.objects_added.empty());
  EXPECT_TRUE(diff.objects_removed.empty());
  EXPECT_TRUE(diff.objects_moved.empty());
  EXPECT_TRUE(diff.object_order_changed);
  EXPECT_TRUE(diff.HasObjectChanges());
  EXPECT_EQ(RoomDiffSentences(diff),
            std::vector<std::string>{"object draw order changed"});
}

TEST(DungeonRoomDiffObjectsTest, TorchesAndBlocksAreNamedByKind) {
  RoomDiffObject torch = Obj(0x150, 10, 10);
  torch.kind = "torch";
  RoomDiffObject moved_torch = torch;
  moved_torch.x = 14;
  RoomDiffSnapshot before = Snapshot();
  before.objects = {torch};
  RoomDiffSnapshot after = Snapshot();
  after.objects = {moved_torch};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  EXPECT_EQ(RoomDiffSentences(diff),
            std::vector<std::string>{"torch moved from (10,10) to (14,10)"});
}

// ---------------------------------------------------------------------------
// Sprites
// ---------------------------------------------------------------------------

TEST(DungeonRoomDiffSpritesTest, IdenticalListsAreNoChange) {
  RoomDiffSnapshot before = Snapshot();
  before.sprites = {Spr(0x8F, 5, 6), Spr(0x41, 9, 8, 2)};
  const RoomDiffSnapshot after = before;

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  EXPECT_FALSE(diff.HasSpriteChanges());
  EXPECT_FALSE(diff.HasChanges());
  EXPECT_TRUE(RoomDiffSentences(diff).empty());
}

TEST(DungeonRoomDiffSpritesTest, AddedSpriteIsReported) {
  RoomDiffSnapshot before = Snapshot();
  RoomDiffSnapshot after = Snapshot();
  after.sprites = {Spr(0x8F, 5, 6)};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  ASSERT_EQ(diff.sprites_added.size(), 1u);
  EXPECT_EQ(diff.ChangedCategories(), std::vector<std::string>{"sprites"});
  EXPECT_EQ(RoomDiffSentences(diff),
            std::vector<std::string>{"sprite 0x8F added at (5,6) layer 0"});

  const auto json = nlohmann::json::parse(RoomDiffJson(diff));
  const auto& added = json.at("sprites").at("added");
  ASSERT_EQ(added.size(), 1u);
  EXPECT_EQ(added[0].at("id"), "0x8F");
  EXPECT_EQ(added[0].at("x"), 5);
  EXPECT_EQ(added[0].at("y"), 6);
  // The same place in 8px room tiles.
  EXPECT_EQ(added[0].at("tile_x"), 10);
  EXPECT_EQ(added[0].at("tile_y"), 12);
}

TEST(DungeonRoomDiffSpritesTest, RemovedSpriteIsReportedWithItsName) {
  RoomDiffSprite named = Spr(0x41, 9, 8, 1);
  named.name = "Soldier";
  RoomDiffSnapshot before = Snapshot();
  before.sprites = {named};
  const RoomDiffSnapshot after = Snapshot();

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  ASSERT_EQ(diff.sprites_removed.size(), 1u);
  EXPECT_EQ(RoomDiffSentences(diff),
            std::vector<std::string>{"sprite 0x41 (Soldier) removed from "
                                     "(9,8) layer 0 with small key drop"});
}

TEST(DungeonRoomDiffSpritesTest, MovedSpriteReportsFromAndTo) {
  RoomDiffSnapshot before = Snapshot();
  before.sprites = {Spr(0x8F, 5, 6), Spr(0x41, 9, 8)};
  RoomDiffSnapshot after = Snapshot();
  after.sprites = {Spr(0x8F, 7, 6), Spr(0x41, 9, 8)};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  EXPECT_TRUE(diff.sprites_added.empty());
  EXPECT_TRUE(diff.sprites_removed.empty());
  ASSERT_EQ(diff.sprites_moved.size(), 1u);
  EXPECT_EQ(RoomDiffSentences(diff),
            std::vector<std::string>{"sprite 0x8F moved from (5,6) to (7,6)"});
}

TEST(DungeonRoomDiffSpritesTest, AmbiguousMovesAreRemovedAndAdded) {
  RoomDiffSnapshot before = Snapshot();
  before.sprites = {Spr(0x8F, 1, 1), Spr(0x8F, 2, 2)};
  RoomDiffSnapshot after = Snapshot();
  after.sprites = {Spr(0x8F, 3, 3), Spr(0x8F, 4, 4)};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  EXPECT_TRUE(diff.sprites_moved.empty());
  EXPECT_EQ(diff.sprites_removed.size(), 2u);
  EXPECT_EQ(diff.sprites_added.size(), 2u);
}

// ---------------------------------------------------------------------------
// Doors, header, custom collision
// ---------------------------------------------------------------------------

TEST(DungeonRoomDiffDoorsTest, AddRemoveAndTypeChange) {
  RoomDiffSnapshot before = Snapshot();
  before.doors = {Door(1, 0, 0x00), Door(3, 0, 0x1B)};
  RoomDiffSnapshot after = Snapshot();
  after.doors = {Door(1, 0, 0x02), Door(5, 0, 0x00)};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  ASSERT_EQ(diff.doors_changed.size(), 1u);
  ASSERT_EQ(diff.doors_removed.size(), 1u);
  ASSERT_EQ(diff.doors_added.size(), 1u);
  EXPECT_EQ(diff.doors_changed[0].before.door.type, 0x00);
  EXPECT_EQ(diff.doors_changed[0].after.door.type, 0x02);
  EXPECT_EQ(diff.doors_removed[0].door.position, 3);
  EXPECT_EQ(diff.doors_added[0].door.position, 5);
  EXPECT_EQ(diff.ChangedCategories(), std::vector<std::string>{"doors"});

  const std::vector<std::string> lines = RoomDiffSentences(diff);
  EXPECT_TRUE(
      Contains(lines, "door added on north wall position 5, type 0x00"));
  EXPECT_TRUE(
      Contains(lines, "door removed from north wall position 3, type 0x1B"));
  EXPECT_TRUE(Contains(
      lines, "door on north wall position 1 changed type from 0x00 to 0x02"));
}

TEST(DungeonRoomDiffHeaderTest, ChangedFieldsAreReported) {
  RoomDiffSnapshot before = Snapshot();
  before.header = {{"palette", 0x10, 2}, {"blockset", 0x05, 2}};
  RoomDiffSnapshot after = Snapshot();
  after.header = {{"palette", 0x10, 2}, {"blockset", 0x07, 2}};

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  ASSERT_EQ(diff.header_changed.size(), 1u);
  EXPECT_EQ(diff.header_changed[0].field, "blockset");
  EXPECT_EQ(diff.ChangedCategories(), std::vector<std::string>{"header"});
  EXPECT_EQ(
      RoomDiffSentences(diff),
      std::vector<std::string>{"header blockset changed from 0x05 to 0x07"});
}

TEST(DungeonRoomDiffCollisionTest, ChangedCellsMergeIntoRuns) {
  const RoomDiffSnapshot before = Snapshot();  // no custom collision
  RoomDiffSnapshot after = Snapshot();
  after.collision.assign(64 * 64, -1);
  after.collision[4 * 64 + 10] = 0x08;
  after.collision[4 * 64 + 11] = 0x08;
  after.collision[4 * 64 + 12] = 0x08;
  after.collision[9 * 64 + 20] = 0x1C;

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  ASSERT_EQ(diff.collision_changed.size(), 4u);
  EXPECT_EQ(diff.collision_changed[0].x, 10);
  EXPECT_EQ(diff.collision_changed[0].y, 4);
  EXPECT_EQ(diff.collision_changed[0].before, -1);
  EXPECT_EQ(diff.collision_changed[0].after, 0x08);
  EXPECT_EQ(diff.ChangedCategories(), std::vector<std::string>{"collision"});
  EXPECT_EQ(RoomDiffSentences(diff),
            (std::vector<std::string>{
                "custom collision at (10,4) through (12,4) changed from none "
                "to 0x08",
                "custom collision at (20,9) changed from none to 0x1C"}));
}

TEST(DungeonRoomDiffCollisionTest, SameCellsAreNoChange) {
  RoomDiffSnapshot before = Snapshot();
  before.collision.assign(64 * 64, -1);
  before.collision[100] = 0x08;
  const RoomDiffSnapshot after = before;

  EXPECT_FALSE(DiffRoomSnapshots(before, after).HasChanges());
}

// ---------------------------------------------------------------------------
// JSON and overlay
// ---------------------------------------------------------------------------

TEST(DungeonRoomDiffJsonTest, OutputIsStableAndOrdered) {
  RoomDiffSnapshot before = Snapshot();
  before.objects = {Obj(0x135, 12, 40)};
  RoomDiffSnapshot after = Snapshot();
  after.objects = {Obj(0x135, 12, 42)};
  const RoomDiffResult diff = DiffRoomSnapshots(before, after);

  const std::string first = RoomDiffJson(diff);
  EXPECT_EQ(first, RoomDiffJson(DiffRoomSnapshots(before, after)));
  // Keys come out in a fixed order, not alphabetical.
  EXPECT_EQ(first.rfind(R"({"room":"0x25","changed":true,"categories":)", 0),
            0u)
      << first;
}

TEST(DungeonRoomDiffOverlayTest, EmitsShapesTheEditorParserAccepts) {
  RoomDiffSnapshot before = Snapshot();
  before.objects = {Obj(0x135, 12, 40), Obj(0x22, 30, 30)};
  before.sprites = {Spr(0x8F, 5, 6), Spr(0x41, 9, 8)};
  before.doors = {Door(1, 0, 0x00)};
  before.header = {{"blockset", 0x05, 2}};
  RoomDiffSnapshot after = Snapshot();
  RoomDiffObject added = Obj(0x33, 20, 20);
  added.bounds_x = 20;
  added.bounds_y = 20;
  added.bounds_w = 4;
  added.bounds_h = 2;
  after.objects = {Obj(0x135, 12, 42), added};
  after.sprites = {Spr(0x8F, 7, 6)};
  after.doors = {Door(1, 0, 0x02)};
  after.header = {{"blockset", 0x07, 2}};
  after.collision.assign(64 * 64, -1);
  after.collision[4 * 64 + 10] = 0x08;
  after.collision[4 * 64 + 11] = 0x08;

  const RoomDiffResult diff = DiffRoomSnapshots(before, after);
  const std::string text =
      RoomDiffOverlayJson({diff}, {0x25}, "before.sfc", "after.sfc");

  const auto overlay = editor::ParseDungeonProposalOverlay(text);
  ASSERT_TRUE(overlay.ok()) << overlay.status();
  EXPECT_EQ(overlay->title, "Room diff: before.sfc to after.sfc");
  ASSERT_EQ(overlay->rooms.size(), 1u);
  EXPECT_EQ(overlay->rooms[0].room_id, 0x25);
  ASSERT_EQ(overlay->layers.size(), 5u);
  EXPECT_EQ(overlay->layers[0].id, "added");
  EXPECT_EQ(overlay->layers[1].id, "removed");
  EXPECT_EQ(overlay->layers[2].id, "moved");
  EXPECT_EQ(overlay->layers[3].id, "doors");
  EXPECT_EQ(overlay->layers[4].id, "collision");

  // Added: object 0x33 as a rect over its bounds.
  const auto& added_shapes = overlay->layers[0].shapes;
  ASSERT_EQ(added_shapes.size(), 1u);
  EXPECT_EQ(added_shapes[0].type, editor::ProposalShapeType::kRect);
  ASSERT_EQ(added_shapes[0].tiles.size(), 2u);
  EXPECT_EQ(added_shapes[0].tiles[0], (editor::ProposalTile{20, 20}));
  EXPECT_EQ(added_shapes[0].tiles[1], (editor::ProposalTile{23, 21}));
  EXPECT_EQ(added_shapes[0].label, "object 0x33");

  // Removed: object 0x22 (rect + cross) and sprite 0x41 (cross at 8px tiles).
  const auto& removed_shapes = overlay->layers[1].shapes;
  ASSERT_EQ(removed_shapes.size(), 3u);
  EXPECT_EQ(removed_shapes[0].type, editor::ProposalShapeType::kRect);
  EXPECT_EQ(removed_shapes[1].type, editor::ProposalShapeType::kRemove);
  EXPECT_EQ(removed_shapes[2].type, editor::ProposalShapeType::kRemove);
  ASSERT_EQ(removed_shapes[2].tiles.size(), 1u);
  EXPECT_EQ(removed_shapes[2].tiles[0], (editor::ProposalTile{18, 16}));

  // Moved: object 0x135 (rect at the new place + marker at the old one) and
  // sprite 0x8F (two markers).
  const auto& moved_shapes = overlay->layers[2].shapes;
  ASSERT_EQ(moved_shapes.size(), 4u);
  EXPECT_EQ(moved_shapes[0].type, editor::ProposalShapeType::kRect);
  EXPECT_EQ(moved_shapes[0].tiles[0], (editor::ProposalTile{12, 42}));
  EXPECT_EQ(moved_shapes[0].detail, "moved from (12,40)");
  EXPECT_EQ(moved_shapes[1].type, editor::ProposalShapeType::kMarker);
  EXPECT_EQ(moved_shapes[1].tiles[0], (editor::ProposalTile{12, 40}));
  EXPECT_EQ(moved_shapes[2].type, editor::ProposalShapeType::kMarker);
  EXPECT_EQ(moved_shapes[2].tiles[0], (editor::ProposalTile{14, 12}));
  EXPECT_EQ(moved_shapes[3].tiles[0], (editor::ProposalTile{10, 12}));

  ASSERT_EQ(overlay->layers[3].shapes.size(), 1u);
  EXPECT_EQ(overlay->layers[3].shapes[0].label, "door type changed");

  const auto& collision_shapes = overlay->layers[4].shapes;
  ASSERT_EQ(collision_shapes.size(), 1u);
  EXPECT_EQ(collision_shapes[0].tiles[0], (editor::ProposalTile{10, 4}));
  EXPECT_EQ(collision_shapes[0].tiles[1], (editor::ProposalTile{11, 4}));

  // A header change has no place in the room, so it is a note.
  EXPECT_TRUE(Contains(overlay->notes,
                       "Room 0x25: header blockset changed from 0x05 to 0x07"));
}

TEST(DungeonRoomDiffOverlayTest, NoChangeStillListsTheRequestedRooms) {
  const RoomDiffSnapshot same = Snapshot(0x34);
  const RoomDiffResult diff = DiffRoomSnapshots(same, same);
  const std::string text = RoomDiffOverlayJson({diff}, {0x35, 0x34}, "a", "b");

  const auto overlay = editor::ParseDungeonProposalOverlay(text);
  ASSERT_TRUE(overlay.ok()) << overlay.status();
  ASSERT_EQ(overlay->rooms.size(), 2u);
  EXPECT_EQ(overlay->rooms[0].room_id, 0x34);
  EXPECT_EQ(overlay->rooms[1].room_id, 0x35);
  for (const auto& layer : overlay->layers) {
    EXPECT_TRUE(layer.shapes.empty()) << layer.id;
  }
  EXPECT_TRUE(Contains(overlay->notes, "No placed differences found."));
}

// ---------------------------------------------------------------------------
// Handler on a synthetic ROM pair
// ---------------------------------------------------------------------------

constexpr int kObjectRoom = 0x25;
constexpr int kSpriteRoom = 0x72;
constexpr uint16_t kObjectRoomHeader = 0x9040;
constexpr int kObjectStreamPc = zelda3::test::kTestObjectDataPc + 0x200;

void SetSpriteList(std::vector<uint8_t>& data, int room,
                   const std::vector<uint8_t>& list) {
  const int list_pc = zelda3::kSpritesData + 0x20;
  std::copy(list.begin(), list.end(), data.begin() + list_pc);
  const uint16_t list_word = static_cast<uint16_t>(PcToSnes(list_pc));
  const int pointer_pc = zelda3::test::kTestSpritePointerTablePc + room * 2;
  data[pointer_pc] = list_word & 0xFF;
  data[pointer_pc + 1] = list_word >> 8;
}

// Baseline. Room 0x25: objects 0x135 (12,40), 0x21 (5,5), 0x22 (30,30);
// tag1 0x00. Room 0x72: sprites 0x8F (5,6) and 0x41 (9,8).
std::vector<uint8_t> BuildBaselineRom() {
  auto data = zelda3::test::BuildRoomCensusTestRom();
  zelda3::test::SetTestRoom(data, kObjectRoom, kObjectStreamPc,
                            zelda3::test::TestRoomStream(
                                {zelda3::test::TestObjectBytes(0x135, 12, 40),
                                 zelda3::test::TestObjectBytes(0x21, 5, 5),
                                 zelda3::test::TestObjectBytes(0x22, 30, 30)}),
                            kObjectRoomHeader, std::array<uint8_t, 14>{});
  SetSpriteList(data, kSpriteRoom,
                {0x00,              // sort mode
                 0x06, 0x05, 0x8F,  // y, x, id
                 0x08, 0x09, 0x41, 0xFF});
  return data;
}

// After. Room 0x25: 0x135 moved to (12,42), 0x22 removed, 0x33 added at
// (20,20); tag1 0x08. Room 0x72: 0x8F moved to (7,6), 0x41 removed, 0x53
// added at (10,10).
std::vector<uint8_t> BuildAfterRom() {
  auto data = zelda3::test::BuildRoomCensusTestRom();
  std::array<uint8_t, 14> header{};
  header[zelda3::test::kTestHeaderTag1] = 0x08;
  zelda3::test::SetTestRoom(data, kObjectRoom, kObjectStreamPc,
                            zelda3::test::TestRoomStream(
                                {zelda3::test::TestObjectBytes(0x135, 12, 42),
                                 zelda3::test::TestObjectBytes(0x21, 5, 5),
                                 zelda3::test::TestObjectBytes(0x33, 20, 20)}),
                            kObjectRoomHeader, header);
  SetSpriteList(data, kSpriteRoom,
                {0x00, 0x06, 0x07, 0x8F, 0x0A, 0x0A, 0x53, 0xFF});
  return data;
}

std::vector<std::string> NonEmptyLines(const std::string& text) {
  std::vector<std::string> lines;
  std::istringstream stream(text);
  std::string line;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (!line.empty()) {
      lines.push_back(line);
    }
  }
  return lines;
}

class DungeonRoomDiffCommandTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto nonce =
        std::chrono::steady_clock::now().time_since_epoch().count();
    dir_ = std::filesystem::temp_directory_path() /
           ("yaze_room_diff_" + std::to_string(nonce));
    std::filesystem::create_directories(dir_);
    baseline_path_ = dir_ / "baseline.sfc";
    const auto baseline = BuildBaselineRom();
    std::ofstream file(baseline_path_, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(baseline.data()),
               static_cast<std::streamsize>(baseline.size()));
    file.close();
    ASSERT_TRUE(file.good());
    ASSERT_TRUE(rom_.LoadFromData(BuildAfterRom()).ok());
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  absl::Status Run(std::vector<std::string> args, std::string* output) {
    handlers::DungeonRoomDiffCommandHandler handler;
    args.push_back("--baseline=" + baseline_path_.string());
    return handler.Run(args, &rom_, output);
  }

  nlohmann::json RunJson(std::vector<std::string> args) {
    args.push_back("--format=json");
    std::string output;
    const auto status = Run(args, &output);
    EXPECT_TRUE(status.ok()) << status;
    if (!status.ok()) {
      return {};
    }
    return nlohmann::json::parse(output);
  }

  std::filesystem::path dir_;
  std::filesystem::path baseline_path_;
  Rom rom_;
};

TEST_F(DungeonRoomDiffCommandTest, RoomReportsObjectAddRemoveMoveAndHeader) {
  const auto json = RunJson({"--room=0x25"});
  ASSERT_FALSE(json.is_null());
  EXPECT_EQ(json.at("mode"), "room");
  EXPECT_EQ(json.at("compared"), 1);
  EXPECT_EQ(json.at("changed_rooms"), nlohmann::json::array({"0x25"}));
  ASSERT_EQ(json.at("rooms").size(), 1u);
  const auto& room = json.at("rooms")[0];
  EXPECT_EQ(room.at("room"), "0x25");
  EXPECT_EQ(room.at("categories"),
            nlohmann::json::array({"objects", "header"}));

  const auto& objects = room.at("objects");
  EXPECT_EQ(objects.at("before_count"), 3);
  EXPECT_EQ(objects.at("after_count"), 3);
  ASSERT_EQ(objects.at("moved").size(), 1u);
  EXPECT_EQ(objects.at("moved")[0].at("id"), "0x135");
  EXPECT_EQ(objects.at("moved")[0].at("from").at("y"), 40);
  EXPECT_EQ(objects.at("moved")[0].at("to").at("y"), 42);
  ASSERT_EQ(objects.at("added").size(), 1u);
  EXPECT_EQ(objects.at("added")[0].at("id"), "0x33");
  EXPECT_EQ(objects.at("added")[0].at("x"), 20);
  ASSERT_EQ(objects.at("removed").size(), 1u);
  EXPECT_EQ(objects.at("removed")[0].at("id"), "0x22");

  ASSERT_EQ(room.at("header").size(), 1u);
  EXPECT_EQ(room.at("header")[0].at("field"), "tag1");
  EXPECT_EQ(room.at("header")[0].at("before"), "0x00");
  EXPECT_EQ(room.at("header")[0].at("after"), "0x08");
}

TEST_F(DungeonRoomDiffCommandTest, RoomReportsSpriteAddRemoveMove) {
  const auto json = RunJson({"--room=0x72"});
  ASSERT_FALSE(json.is_null());
  const auto& room = json.at("rooms")[0];
  EXPECT_EQ(room.at("categories"), nlohmann::json::array({"sprites"}));
  const auto& sprites = room.at("sprites");
  ASSERT_EQ(sprites.at("moved").size(), 1u);
  EXPECT_EQ(sprites.at("moved")[0].at("id"), "0x8F");
  EXPECT_EQ(sprites.at("moved")[0].at("from").at("x"), 5);
  EXPECT_EQ(sprites.at("moved")[0].at("to").at("x"), 7);
  ASSERT_EQ(sprites.at("added").size(), 1u);
  EXPECT_EQ(sprites.at("added")[0].at("id"), "0x53");
  ASSERT_EQ(sprites.at("removed").size(), 1u);
  EXPECT_EQ(sprites.at("removed")[0].at("id"), "0x41");
}

TEST_F(DungeonRoomDiffCommandTest, TextModePrintsOneSentencePerChange) {
  std::string output;
  ASSERT_TRUE(Run({"--room=0x25"}, &output).ok());
  const auto lines = NonEmptyLines(output);
  EXPECT_TRUE(Contains(lines, "object 0x135 moved from (12,40) to (12,42)"))
      << output;
  EXPECT_TRUE(Contains(lines, "header tag1 changed from 0x00 to 0x08"))
      << output;
  EXPECT_EQ(lines.size(), 4u) << output;
}

TEST_F(DungeonRoomDiffCommandTest, UnchangedRoomSaysNoChanges) {
  std::string output;
  ASSERT_TRUE(Run({"--room=0x10"}, &output).ok());
  EXPECT_EQ(NonEmptyLines(output),
            std::vector<std::string>{"room 0x10: no changes"});

  const auto json = RunJson({"--room=0x10"});
  ASSERT_FALSE(json.is_null());
  EXPECT_TRUE(json.at("changed_rooms").empty());
  EXPECT_EQ(json.at("rooms")[0].at("changed"), false);
}

TEST_F(DungeonRoomDiffCommandTest, RoomsListIsSortedAndPrefixed) {
  std::string output;
  ASSERT_TRUE(Run({"--rooms=0x72,0x10,0x25"}, &output).ok());
  const auto lines = NonEmptyLines(output);
  ASSERT_FALSE(lines.empty());
  EXPECT_EQ(lines.front(), "room 0x10: no changes") << output;
  EXPECT_TRUE(
      Contains(lines, "room 0x25: object 0x135 moved from (12,40) to (12,42)"))
      << output;

  const auto json = RunJson({"--rooms=0x72,0x10,0x25"});
  ASSERT_FALSE(json.is_null());
  EXPECT_EQ(json.at("mode"), "rooms");
  EXPECT_EQ(json.at("changed_rooms"), nlohmann::json::array({"0x25", "0x72"}));
  ASSERT_EQ(json.at("rooms").size(), 3u);
  EXPECT_EQ(json.at("rooms")[0].at("room"), "0x10");
  EXPECT_EQ(json.at("rooms")[2].at("room"), "0x72");
}

TEST_F(DungeonRoomDiffCommandTest, AllPrintsOnlyTheRoomsThatDiffer) {
  std::string output;
  ASSERT_TRUE(Run({"--all"}, &output).ok());
  EXPECT_EQ(NonEmptyLines(output), (std::vector<std::string>{"0x25", "0x72"}));

  const auto json = RunJson({"--all"});
  ASSERT_FALSE(json.is_null());
  EXPECT_EQ(json.at("mode"), "all");
  EXPECT_EQ(json.at("compared"), zelda3::kNumberOfRooms);
  EXPECT_EQ(json.at("changed_rooms"), nlohmann::json::array({"0x25", "0x72"}));
  ASSERT_EQ(json.at("details").size(), 2u);
  EXPECT_EQ(json.at("details")[0].at("categories"),
            nlohmann::json::array({"objects", "header"}));
  EXPECT_EQ(json.at("details")[1].at("categories"),
            nlohmann::json::array({"sprites"}));
}

TEST_F(DungeonRoomDiffCommandTest, EmitOverlayWritesAParseableFile) {
  const auto overlay_path = dir_ / "overlay.json";
  const auto json =
      RunJson({"--room=0x25", "--emit-overlay=" + overlay_path.string()});
  ASSERT_FALSE(json.is_null());
  // Moved rect + old-place marker, added rect, removed rect + cross.
  EXPECT_EQ(json.at("overlay_shapes"), 5);

  std::ifstream file(overlay_path, std::ios::binary);
  ASSERT_TRUE(file.good());
  std::stringstream buffer;
  buffer << file.rdbuf();
  const auto overlay = editor::ParseDungeonProposalOverlay(buffer.str());
  ASSERT_TRUE(overlay.ok()) << overlay.status();
  ASSERT_EQ(overlay->rooms.size(), 1u);
  EXPECT_EQ(overlay->rooms[0].room_id, kObjectRoom);
  ASSERT_EQ(overlay->layers.size(), 5u);
  EXPECT_EQ(overlay->layers[0].shapes.size(), 1u);
  EXPECT_EQ(overlay->layers[1].shapes.size(), 2u);
  EXPECT_EQ(overlay->layers[2].shapes.size(), 2u);
  EXPECT_TRUE(Contains(overlay->notes,
                       "Room 0x25: header tag1 changed from 0x00 to 0x08"));
}

TEST_F(DungeonRoomDiffCommandTest, RejectsBadSelectors) {
  handlers::DungeonRoomDiffCommandHandler handler;
  std::string output;
  // No baseline.
  EXPECT_FALSE(handler.Run({"--room=0x25"}, &rom_, &output).ok());
  // No selector, two selectors, a bad ID and an out-of-range ID.
  EXPECT_FALSE(Run({}, &output).ok());
  EXPECT_FALSE(Run({"--room=0x25", "--all"}, &output).ok());
  EXPECT_FALSE(Run({"--room=zz"}, &output).ok());
  EXPECT_FALSE(Run({"--room=0x200"}, &output).ok());
  // A baseline that does not exist.
  EXPECT_FALSE(
      handler
          .Run({"--room=0x25", "--baseline=" + (dir_ / "missing.sfc").string()},
               &rom_, &output)
          .ok());
}

}  // namespace
}  // namespace yaze::cli
