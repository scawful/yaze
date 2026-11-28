// Unit tests for DungeonMinecartAuditCommandHandler.
//
// These tests exercise the audit logic using a synthetic 0x200000 ROM. Collision
// data is injected via DungeonImportCustomCollisionJsonCommandHandler so the
// full audit read-path (LoadCustomCollisionMap) exercises real ROM data.
//
// SAFE ROOM NOTE: Rooms 0x00–0x03 produce infinite/slow object-parse loops on
// a blank ROM (ParseObjectsFromLocation follows zero-filled pointers). All tests
// use room 0x25, 0xA8, 0xB8, 0xD8, or 0xDA — rooms confirmed safe under blank
// data within the 45 s CI timeout. Never add --room=0x00 or --all here.
//
// D6 Goron Mines collision tile reference:
//  - Track tiles:  0xB0–0xB6, 0xBB–0xBE
//  - Stop tiles:   0xB7–0xBA  (cart spawn point)
//  - Switch tiles: 0xD0–0xD3

#include "cli/handlers/game/minecart_commands.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <random>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "cli/handlers/game/dungeon_collision_commands.h"
#include "cli/service/resources/command_context.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::cli {
namespace {

using ::testing::HasSubstr;

constexpr int kRomSize = 0x200000;
constexpr int kObjectPointerTablePc = 0x070000;
constexpr int kObjectDataPc = 0x060000;
constexpr int kSpritePointerTablePc = 0x048000;

void WriteWord(Rom* rom, int address, uint16_t value) {
  rom->mutable_data()[address] = value & 0xFF;
  rom->mutable_data()[address + 1] = (value >> 8) & 0xFF;
}

void WriteLong(Rom* rom, int address, uint32_t value) {
  rom->mutable_data()[address] = value & 0xFF;
  rom->mutable_data()[address + 1] = (value >> 8) & 0xFF;
  rom->mutable_data()[address + 2] = (value >> 16) & 0xFF;
}

void WriteTrackObjectRoom(Rom* rom, int room_id, int subtype) {
  WriteLong(rom, zelda3::kRoomObjectPointer, PcToSnes(kObjectPointerTablePc));
  WriteLong(rom, kObjectPointerTablePc + room_id * 3, PcToSnes(kObjectDataPc));
  const zelda3::RoomObject object(0x31, 10, 10, subtype, 0);
  const auto encoded = object.EncodeObjectToBytes();
  ASSERT_TRUE(rom->WriteVector(kObjectDataPc,
                               {0x00, 0x00, encoded.b1, encoded.b2, encoded.b3,
                                0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF})
                  .ok());
}

void WriteRoomObjects(Rom* rom, int room_id, int data_pc,
                      const std::vector<zelda3::RoomObject>& objects) {
  WriteLong(rom, zelda3::kRoomObjectPointer, PcToSnes(kObjectPointerTablePc));
  WriteLong(rom, kObjectPointerTablePc + room_id * 3, PcToSnes(data_pc));
  std::vector<uint8_t> bytes = {0x00, 0x00};
  for (const auto& obj : objects) {
    const auto encoded = obj.EncodeObjectToBytes();
    bytes.push_back(encoded.b1);
    bytes.push_back(encoded.b2);
    bytes.push_back(encoded.b3);
  }
  const std::vector<uint8_t> trailer = {0xFF, 0xFF, 0xFF, 0xFF,
                                        0xF0, 0xFF, 0xFF, 0xFF};
  bytes.insert(bytes.end(), trailer.begin(), trailer.end());
  ASSERT_TRUE(rom->WriteVector(data_pc, bytes).ok());
}

void WriteMinecartSpriteRoom(Rom* rom, int room_id, int route_slot) {
  WriteWord(rom, zelda3::kRoomsSpritePointer,
            static_cast<uint16_t>(PcToSnes(kSpritePointerTablePc)));
  WriteWord(rom, kSpritePointerTablePc + room_id * 2,
            static_cast<uint16_t>(PcToSnes(zelda3::kSpritesData)));
  const uint8_t b1 = static_cast<uint8_t>(5 | ((route_slot & 0x18) << 2));
  const uint8_t b2 = static_cast<uint8_t>(4 | ((route_slot & 0x07) << 5));
  ASSERT_TRUE(
      rom->WriteVector(zelda3::kSpritesData, {0x00, b1, b2, 0xA3, 0xFF}).ok());
}

std::filesystem::path MakeUniqueTempPath(const std::string& base_name) {
  static std::atomic<uint64_t> counter{0};
  std::random_device rd;
  const uint64_t entropy =
      (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());
  const uint64_t stamp = static_cast<uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
  const uint64_t sequence = counter.fetch_add(1, std::memory_order_relaxed);
  return std::filesystem::temp_directory_path() /
         absl::StrFormat("%s_%016llX_%016llX_%016llX.json", base_name,
                         static_cast<unsigned long long>(stamp),
                         static_cast<unsigned long long>(entropy),
                         static_cast<unsigned long long>(sequence));
}

// Injects a single tile into `room_id` at collision offset `offset` via the
// real import handler (exercises the full write path).
absl::Status InjectCollisionTile(Rom* rom, int room_id, int offset,
                                 int tile_value) {
  const std::string json = absl::StrFormat(
      R"({"version":1,"rooms":[{"room_id":"0x%02X","tiles":[[%d,%d]]}]})",
      room_id, offset, tile_value);
  const auto tmp_path = MakeUniqueTempPath("yaze_minecart_inject_collision");
  const auto tmp = tmp_path.string();
  {
    std::ofstream f(tmp, std::ios::out | std::ios::binary | std::ios::trunc);
    f << json;
  }
  handlers::DungeonImportCustomCollisionJsonCommandHandler handler;
  std::string out;
  const auto status =
      handler.Run({"--in", tmp, "--mock-rom", "--format=json"}, rom, &out);
  std::filesystem::remove(tmp_path);
  return status;
}

absl::Status InjectCollisionTiles(
    Rom* rom, int room_id, const std::vector<std::pair<int, int>>& entries) {
  std::string tile_pairs;
  for (size_t i = 0; i < entries.size(); ++i) {
    if (i > 0) {
      tile_pairs += ",";
    }
    tile_pairs +=
        absl::StrFormat("[%d,%d]", entries[i].first, entries[i].second);
  }

  const std::string json = absl::StrFormat(
      R"({"version":1,"rooms":[{"room_id":"0x%02X","tiles":[%s]}]})", room_id,
      tile_pairs);
  const auto tmp_path =
      MakeUniqueTempPath("yaze_minecart_inject_collision_many");
  const auto tmp = tmp_path.string();
  {
    std::ofstream f(tmp, std::ios::out | std::ios::binary | std::ios::trunc);
    f << json;
  }
  handlers::DungeonImportCustomCollisionJsonCommandHandler handler;
  std::string out;
  const auto status =
      handler.Run({"--in", tmp, "--mock-rom", "--format=json"}, rom, &out);
  std::filesystem::remove(tmp_path);
  return status;
}

// ---------------------------------------------------------------------------
// ValidateArgs tests  (no room scanning — just argument parsing)
// ---------------------------------------------------------------------------

TEST(DungeonMinecartAuditTest, ValidateArgsMissingArgsReturnsInvalidArgument) {
  // No room selector: must fail before executing any room I/O.
  handlers::DungeonMinecartAuditCommandHandler handler;
  const resources::ArgumentParser parser({"--format=json"});
  EXPECT_FALSE(handler.ValidateArgs(parser).ok());
  EXPECT_EQ(handler.ValidateArgs(parser).code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(DungeonMinecartAuditTest, ValidateArgsAllFlagAccepted) {
  // --all must satisfy ValidateArgs without scanning any rooms.
  handlers::DungeonMinecartAuditCommandHandler handler;
  const resources::ArgumentParser parser({"--all"});
  EXPECT_TRUE(handler.ValidateArgs(parser).ok());
}

TEST(DungeonMinecartAuditTest, ValidateArgsSingleRoomAccepted) {
  handlers::DungeonMinecartAuditCommandHandler handler;
  const resources::ArgumentParser parser({"--room=0x25"});
  EXPECT_TRUE(handler.ValidateArgs(parser).ok());
}

TEST(DungeonMinecartAuditTest, ValidateArgsRoomsListAccepted) {
  handlers::DungeonMinecartAuditCommandHandler handler;
  const resources::ArgumentParser parser({"--rooms=0xA8,0xB8,0xD8,0xDA"});
  EXPECT_TRUE(handler.ValidateArgs(parser).ok());
}

// ---------------------------------------------------------------------------
// Audit logic tests  (room 0x25 and D6 rooms — confirmed safe on blank ROM)
// ---------------------------------------------------------------------------

TEST(DungeonMinecartAuditTest, BlankRoomReportsNoIssues) {
  // Room 0x25 with no collision, objects, or sprites → no audit issues.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());

  handlers::DungeonMinecartAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run({"--room=0x25", "--format=json"}, &rom, &out).ok());
  EXPECT_THAT(out, HasSubstr("\"rooms_with_issues\": 0"));
}

TEST(DungeonMinecartAuditTest, StopTileWithoutTrackObjectsReportsIssue) {
  // Stop tile 0xB7 in room 0x25 with no track objects → issue reported.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());

  // Offset 1000 = y=15, x=40 in the 64×64 collision grid.
  ASSERT_TRUE(InjectCollisionTile(&rom, 0x25, 1000, 0xB7).ok());

  handlers::DungeonMinecartAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run({"--room=0x25", "--format=json"}, &rom, &out).ok());

  EXPECT_THAT(out, HasSubstr("\"rooms_with_issues\": 1"));
  EXPECT_THAT(out, HasSubstr("no track objects"));
}

TEST(DungeonMinecartAuditTest, TrackTileWithoutStopTilesReportsBothIssues) {
  // Track tile 0xB0 in room 0xA8 with no stop tiles → two issues reported.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());

  ASSERT_TRUE(InjectCollisionTile(&rom, 0xA8, 500, 0xB0).ok());

  handlers::DungeonMinecartAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run({"--room=0xA8", "--format=json"}, &rom, &out).ok());

  EXPECT_THAT(out, HasSubstr("\"rooms_with_issues\": 1"));
  EXPECT_THAT(out, HasSubstr("no stop tiles"));
  EXPECT_THAT(out, HasSubstr("no track objects"));
}

TEST(DungeonMinecartAuditTest, OnlyIssuesFlagEmitsIssueRooms) {
  // --only-issues on a room with a stop-tile issue → room IS emitted.
  // Implicitly verifies the filter path: rooms without issues are not emitted
  // (confirmed by BlankRoomReportsNoIssues returning rooms_with_issues=0).
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());

  ASSERT_TRUE(InjectCollisionTile(&rom, 0x25, 1000, 0xB7).ok());

  handlers::DungeonMinecartAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(
      handler.Run({"--room=0x25", "--only-issues", "--format=json"}, &rom, &out)
          .ok());

  EXPECT_THAT(out, HasSubstr("\"rooms_emitted\": 1"));
  EXPECT_THAT(out, HasSubstr("\"rooms_with_issues\": 1"));
}

TEST(DungeonMinecartAuditTest, JsonOutputContainsExpectedTopLevelFields) {
  // Structural check: the JSON report must include all top-level fields that
  // Oracle tooling depends on.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());

  handlers::DungeonMinecartAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run({"--room=0x25", "--format=json"}, &rom, &out).ok());

  EXPECT_THAT(out, HasSubstr("\"total_rooms_requested\""));
  EXPECT_THAT(out, HasSubstr("\"track_object_id\""));
  EXPECT_THAT(out, HasSubstr("\"minecart_sprite_id\""));
  EXPECT_THAT(out, HasSubstr("\"rooms_emitted\""));
  EXPECT_THAT(out, HasSubstr("\"rooms_with_issues\""));
  EXPECT_THAT(out, HasSubstr("\"status\": \"success\""));
}

TEST(DungeonMinecartAuditTest, MultipleD6RoomsCollisionOnOneIsolatesIssue) {
  // Inject stop tile into room 0xD8 only. Audit all four D6 flagged rooms.
  // Only 0xD8 should report an issue.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());

  ASSERT_TRUE(InjectCollisionTile(&rom, 0xD8, 100, 0xB7).ok());

  handlers::DungeonMinecartAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(
      handler.Run({"--rooms=0xA8,0xB8,0xD8,0xDA", "--format=json"}, &rom, &out)
          .ok());

  EXPECT_THAT(out, HasSubstr("\"rooms_with_issues\": 1"));
}

TEST(DungeonMinecartAuditTest,
     CanonicalDecorativeObjectSubtypeIsNotReportedAsTrack) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());
  WriteTrackObjectRoom(&rom, 0x25, 13);

  handlers::DungeonMinecartAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--room=0x25", "--include-track-objects",
                        "--only-matches", "--format=json"},
                       &rom, &out)
                  .ok());

  EXPECT_THAT(out, HasSubstr("\"rooms_emitted\": 0"));
  EXPECT_THAT(out, HasSubstr("\"rooms_with_issues\": 0"));
}

TEST(DungeonMinecartAuditTest,
     SpriteRouteSlotIsNotComparedWithVisualPieceSubtype) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());
  WriteTrackObjectRoom(&rom, 0x25, 4);
  WriteMinecartSpriteRoom(&rom, 0x25, 7);

  handlers::DungeonMinecartAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(
      handler
          .Run({"--room=0x25", "--include-track-objects", "--format=json"},
               &rom, &out)
          .ok());

  EXPECT_THAT(out, HasSubstr("\"track_object_subtypes\": ["));
  EXPECT_THAT(out, HasSubstr("\"subtype\": 7"));
  EXPECT_THAT(out, ::testing::Not(HasSubstr("not referenced by any track")));
}

TEST(DungeonMinecartAuditTest,
     CleanTrackWithSolidBumpersReportsZeroIssuesEndToEnd) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());

  std::vector<zelda3::RoomObject> objects;
  for (int x = 10; x <= 18; x += 2) {
    objects.emplace_back(0x31, x, 48, 7, 0);
  }
  objects.emplace_back(0x5E, 8, 48, 0, 0);   // west bumper block
  objects.emplace_back(0x5E, 20, 48, 0, 0);  // east bumper block
  WriteRoomObjects(&rom, 0x97, kObjectDataPc, objects);

  std::vector<std::pair<int, int>> tiles = {{48 * 64 + 10, 0xB9},
                                            {48 * 64 + 19, 0xBA}};
  for (int x = 11; x <= 18; ++x) {
    tiles.push_back({48 * 64 + x, 0xB0});
  }
  ASSERT_TRUE(InjectCollisionTiles(&rom, 0x97, tiles).ok());

  handlers::DungeonMinecartAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(
      handler
          .Run({"--room=0x97", "--include-track-objects", "--format=json"},
               &rom, &out)
          .ok());
  EXPECT_THAT(out, HasSubstr("\"rooms_with_issues\": 0"));
  EXPECT_THAT(out, HasSubstr("\"track_component_count\": 1"));
  EXPECT_THAT(out, HasSubstr("\"finding_count\": 0"));
}

TEST(DungeonMinecartAuditTest,
     BrokenRoomReportsRailPastStopMissingBumperAndDisconnectedInJsonAndText) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());

  std::vector<zelda3::RoomObject> objects;
  // Component 1: (10..20, 48) with stray rail behind East stop at (21,48)
  for (int x = 10; x <= 20; x += 2) {
    objects.emplace_back(0x31, x, 48, 7, 0);
  }
  // Component 2 (disconnected): (30..36, 48) missing East stop
  for (int x = 30; x <= 36; x += 2) {
    objects.emplace_back(0x31, x, 48, 7, 0);
  }
  WriteRoomObjects(&rom, 0x97, kObjectDataPc, objects);

  std::vector<std::pair<int, int>> tiles = {
      {48 * 64 + 10, 0xB9},  // StopWest (no bumper)
      {48 * 64 + 20, 0xBA},  // StopEast (no bumper)
      {48 * 64 + 21, 0xB0},  // stray rail past StopEast
      {48 * 64 + 30, 0xB9},  // StopWest on component 2
  };
  for (int x = 11; x <= 19; ++x)
    tiles.push_back({48 * 64 + x, 0xB0});
  for (int x = 31; x <= 37; ++x)
    tiles.push_back({48 * 64 + x, 0xB0});
  ASSERT_TRUE(InjectCollisionTiles(&rom, 0x97, tiles).ok());

  handlers::DungeonMinecartAuditCommandHandler handler;
  std::string json_out;
  ASSERT_TRUE(
      handler
          .Run({"--room=0x97", "--include-track-objects", "--format=json"},
               &rom, &json_out)
          .ok());
  EXPECT_THAT(json_out, HasSubstr("\"rooms_with_issues\": 1"));
  EXPECT_THAT(json_out, HasSubstr("\"code\": \"rail_past_stop_bumper\""));
  EXPECT_THAT(json_out, HasSubstr("\"code\": \"missing_stop_visual_bumper\""));
  EXPECT_THAT(json_out, HasSubstr("\"code\": \"unterminated_track_end\""));
  EXPECT_THAT(json_out,
              HasSubstr("\"code\": \"disconnected_track_component\""));

  std::string text_out;
  ASSERT_TRUE(
      handler
          .Run({"--room=0x97", "--include-track-objects", "--format=text"},
               &rom, &text_out)
          .ok());
  EXPECT_THAT(text_out, HasSubstr("rail_past_stop_bumper"));
  EXPECT_THAT(text_out, HasSubstr("missing_stop_visual_bumper"));
  EXPECT_THAT(text_out, HasSubstr("unterminated_track_end"));
  EXPECT_THAT(text_out, HasSubstr("disconnected_track_component"));

  // --ignore-disconnected-rooms suppresses disconnected_track_component.
  std::string ignored_out;
  ASSERT_TRUE(handler
                  .Run({"--room=0x97", "--include-track-objects",
                        "--ignore-disconnected-rooms=0x97", "--format=json"},
                       &rom, &ignored_out)
                  .ok());
  EXPECT_THAT(
      ignored_out,
      ::testing::Not(HasSubstr("\"code\": \"disconnected_track_component\"")));
}

TEST(DungeonMinecartAuditTest, AdjacentRoomsDetectMisalignedRoomSeamEndToEnd) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());

  // Room 0x97: east border track at y=48 (both visual and collision).
  std::vector<zelda3::RoomObject> objs97;
  for (int x = 50; x <= 62; x += 2)
    objs97.emplace_back(0x31, x, 48, 7, 0);
  objs97.emplace_back(0x5E, 48, 48, 0, 0);
  WriteRoomObjects(&rom, 0x97, kObjectDataPc, objs97);

  // Room 0x98: west border visual track at y=49 while collision is at y=48.
  std::vector<zelda3::RoomObject> objs98;
  for (int x = 0; x <= 10; x += 2)
    objs98.emplace_back(0x31, x, 49, 7, 0);
  objs98.emplace_back(0x5E, 12, 48, 0, 0);
  WriteRoomObjects(&rom, 0x98, kObjectDataPc + 0x200, objs98);

  std::vector<std::pair<int, int>> tiles97 = {{48 * 64 + 50, 0xB9}};
  for (int x = 51; x <= 63; ++x)
    tiles97.push_back({48 * 64 + x, 0xB0});
  ASSERT_TRUE(InjectCollisionTiles(&rom, 0x97, tiles97).ok());

  std::vector<std::pair<int, int>> tiles98;
  for (int x = 0; x <= 10; ++x)
    tiles98.push_back({48 * 64 + x, 0xB0});
  tiles98.push_back({48 * 64 + 11, 0xBA});
  ASSERT_TRUE(InjectCollisionTiles(&rom, 0x98, tiles98).ok());

  handlers::DungeonMinecartAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--rooms=0x97,0x98", "--include-track-objects",
                        "--format=json"},
                       &rom, &out)
                  .ok());
  EXPECT_THAT(out, HasSubstr("\"rooms_with_issues\": 2"));
  EXPECT_THAT(out, HasSubstr("\"code\": \"misaligned_room_seam\""));
}

TEST(DungeonMinecartAuditTest,
     ResizableTrack59WithStopsAndBumpersReportsZeroIssues) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());

  // 0x59 (horizontal floor track), size=4 => x=10..19, y=48..49
  std::vector<zelda3::RoomObject> objs = {
      zelda3::RoomObject(0x59, 10, 48, 4, 0),
      zelda3::RoomObject(0x5E, 8, 48, 0, 0),
      zelda3::RoomObject(0x5E, 20, 48, 0, 0),
  };
  WriteRoomObjects(&rom, 0x97, kObjectDataPc, objs);
  ASSERT_TRUE(InjectCollisionTiles(&rom, 0x97,
                                   {{48 * 64 + 10, 0xB9}, {48 * 64 + 19, 0xBA}})
                  .ok());

  handlers::DungeonMinecartAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(
      handler
          .Run({"--room=0x97", "--include-track-objects", "--format=json"},
               &rom, &out)
          .ok());
  EXPECT_THAT(out, HasSubstr("\"resizable_track_object_count\": 1"));
  EXPECT_THAT(out, HasSubstr("\"rooms_with_issues\": 0"));
}

// ---------------------------------------------------------------------------
// Minecart map command tests (tile enumeration + bounded ASCII grid)
// ---------------------------------------------------------------------------

TEST(DungeonMinecartMapTest, ValidateArgsMissingRoomReturnsInvalidArgument) {
  handlers::DungeonMinecartMapCommandHandler handler;
  const resources::ArgumentParser parser({"--format=json"});
  const auto status = handler.ValidateArgs(parser);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
}

TEST(DungeonMinecartMapTest, BlankRoomReportsNoCustomCollisionData) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());

  handlers::DungeonMinecartMapCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run({"--room=0x25", "--format=json"}, &rom, &out).ok());

  EXPECT_THAT(out, HasSubstr("\"has_custom_collision_data\": false"));
  EXPECT_THAT(out, HasSubstr("\"tile_count\": 0"));
}

TEST(DungeonMinecartMapTest, EnumeratesTrackTilesAndAsciiGrid) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());

  // Three minecart tiles in room 0x25:
  //  - offset 0   -> (0,0)   track straight (0xB0)
  //  - offset 1   -> (1,0)   stop north    (0xB7)
  //  - offset 64  -> (0,1)   switch TL     (0xD0)
  ASSERT_TRUE(
      InjectCollisionTiles(&rom, 0x25, {{0, 0xB0}, {1, 0xB7}, {64, 0xD0}})
          .ok());

  handlers::DungeonMinecartMapCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run({"--room=0x25", "--format=json"}, &rom, &out).ok());

  EXPECT_THAT(out, HasSubstr("\"has_custom_collision_data\": true"));
  EXPECT_THAT(out, HasSubstr("\"tile_count\": 3"));
  EXPECT_THAT(out, HasSubstr("\"category\": \"track\""));
  EXPECT_THAT(out, HasSubstr("\"category\": \"stop\""));
  EXPECT_THAT(out, HasSubstr("\"category\": \"switch\""));
  EXPECT_THAT(out, HasSubstr("\"ascii_grid\""));
}

TEST(DungeonMinecartRouteCliTest, AttachMoveDrawAndLinkCommandsWorkEndToEnd) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kRomSize, 0)).ok());
  constexpr int kSpriteTablePc = 0x048000;
  constexpr int kEmptySpritesPc = 0x049000;
  constexpr int kRoom98SpritesPc = 0x049100;
  constexpr int kRoom99SpritesPc = 0x049200;
  ASSERT_TRUE(rom.WriteWord(zelda3::kRoomsSpritePointer,
                            PcToSnes(kSpriteTablePc) & 0xFFFF)
                  .ok());
  for (int id = 0; id < 0x128; ++id) {
    ASSERT_TRUE(rom.WriteWord(kSpriteTablePc + id * 2,
                              PcToSnes(kEmptySpritesPc) & 0xFFFF)
                    .ok());
  }
  ASSERT_TRUE(rom.WriteWord(kSpriteTablePc + 0x98 * 2,
                            PcToSnes(kRoom98SpritesPc) & 0xFFFF)
                  .ok());
  ASSERT_TRUE(rom.WriteWord(kSpriteTablePc + 0x99 * 2,
                            PcToSnes(kRoom99SpritesPc) & 0xFFFF)
                  .ok());
  ASSERT_TRUE(rom.WriteByte(kEmptySpritesPc, 0x00).ok());
  ASSERT_TRUE(rom.WriteByte(kEmptySpritesPc + 1, 0xFF).ok());
  ASSERT_TRUE(rom.WriteByte(kRoom98SpritesPc, 0x00).ok());
  ASSERT_TRUE(rom.WriteByte(kRoom98SpritesPc + 1, 0xFF).ok());
  ASSERT_TRUE(rom.WriteByte(kRoom99SpritesPc, 0x00).ok());
  ASSERT_TRUE(rom.WriteByte(kRoom99SpritesPc + 1, 0xFF).ok());

  // Object pointer table for room 0x99 (writeable stream slot for draw-rail).
  constexpr int kObjPtrPc = 0x087000;
  constexpr int kEmptyObjPc = 0x088000;
  constexpr int kRoom99ObjPc = 0x088100;
  ASSERT_TRUE(
      rom.WriteLong(zelda3::kRoomObjectPointer, PcToSnes(kObjPtrPc)).ok());
  for (int id = 0; id < 0x128; ++id) {
    ASSERT_TRUE(rom.WriteLong(kObjPtrPc + id * 3, PcToSnes(kEmptyObjPc)).ok());
  }
  ASSERT_TRUE(rom.WriteLong(kObjPtrPc + 0x99 * 3, PcToSnes(kRoom99ObjPc)).ok());
  ASSERT_TRUE(rom.WriteByte(kEmptyObjPc, 0x00).ok());
  ASSERT_TRUE(rom.WriteByte(kEmptyObjPc + 1, 0x00).ok());
  ASSERT_TRUE(rom.WriteByte(kEmptyObjPc + 2, 0xFF).ok());
  ASSERT_TRUE(rom.WriteByte(kEmptyObjPc + 3, 0xFF).ok());
  ASSERT_TRUE(rom.WriteByte(kRoom99ObjPc, 0x00).ok());
  ASSERT_TRUE(rom.WriteByte(kRoom99ObjPc + 1, 0x00).ok());
  ASSERT_TRUE(rom.WriteByte(kRoom99ObjPc + 2, 0xFF).ok());
  ASSERT_TRUE(rom.WriteByte(kRoom99ObjPc + 3, 0xFF).ok());

  const auto starts_path = MakeUniqueTempPath("yaze_minecart_starts");
  {
    std::ofstream sf(starts_path,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    sf << ".TrackStartingRooms\n";
    for (int i = 0; i < 8; ++i) {
      sf << (i == 0 ? "  dw $0098, $0000, $0000, $0000\n"
                    : "  dw $0000, $0000, $0000, $0000\n");
    }
    sf << ".TrackStartingRoomsEnd\n.TrackStartingX\n";
    for (int i = 0; i < 8; ++i) {
      sf << (i == 0 ? "  dw $1100, $0000, $0000, $0000\n"
                    : "  dw $0000, $0000, $0000, $0000\n");
    }
    sf << ".TrackStartingXEnd\n.TrackStartingY\n";
    for (int i = 0; i < 8; ++i) {
      sf << (i == 0 ? "  dw $1280, $0000, $0000, $0000\n"
                    : "  dw $0000, $0000, $0000, $0000\n");
    }
    sf << ".TrackStartingYEnd\n";
  }

  // Draw rail stroke across room 0x99: (10,16)->(16,16).
  handlers::DungeonMinecartDrawRailCommandHandler draw_handler;
  std::string out;
  ASSERT_TRUE(draw_handler
                  .Run({"--room=0x99", "--path=10,16;16,16", "--cap-endpoints",
                        "--write", "--format=json"},
                       &rom, &out)
                  .ok())
      << out;
  EXPECT_THAT(out, HasSubstr("\"status\": \"success\""));

  // Attach a return dock for route 0 in room 0x99 at (16,16) facing West.
  handlers::DungeonMinecartAttachDockCommandHandler dock_handler;
  out.clear();
  ASSERT_TRUE(dock_handler
                  .Run({"--room=0x99", "--route-id=0", "--x=16", "--y=16",
                        "--stop=west", "--starts-file=" + starts_path.string(),
                        "--write", "--format=json"},
                       &rom, &out)
                  .ok())
      << out;
  EXPECT_THAT(out, HasSubstr("\"mode\": \"attach\""));

  // Move that return dock from (16,16) to (14,16).
  out.clear();
  ASSERT_TRUE(dock_handler
                  .Run({"--room=0x99", "--route-id=0", "--move-from=16,16",
                        "--x=14", "--y=16", "--stop=west",
                        "--starts-file=" + starts_path.string(), "--write",
                        "--format=json"},
                       &rom, &out)
                  .ok())
      << out;
  EXPECT_THAT(out, HasSubstr("\"mode\": \"move\""));

  // Trace route in room 0x99.
  handlers::DungeonMinecartRouteCommandHandler route_handler;
  out.clear();
  ASSERT_TRUE(route_handler
                  .Run({"--room=0x99", "--starts-file=" + starts_path.string(),
                        "--trace", "--format=json"},
                       &rom, &out)
                  .ok())
      << out;
  EXPECT_THAT(out, HasSubstr("\"outcome\": \"reached_dock\""));

  std::filesystem::remove(starts_path);
}

}  // namespace
}  // namespace yaze::cli
