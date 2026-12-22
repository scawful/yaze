#include "zelda3/dungeon/dungeon_room_diagnostics.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/dungeon_wall_profile.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/game_data.h"

namespace yaze::zelda3 {
namespace {

constexpr uint32_t LoRomPc(uint32_t snes) {
  return ((snes >> 16) & 0x7Fu) * 0x8000u + (snes & 0x7FFFu);
}

void PutLe(std::vector<uint8_t>& buf, uint32_t pc, uint32_t val, int bytes) {
  for (int i = 0; i < bytes; ++i) {
    buf[pc + static_cast<size_t>(i)] =
        static_cast<uint8_t>((val >> (8 * i)) & 0xFFu);
  }
}

void PutSnesLe(std::vector<uint8_t>& buf, uint32_t snes, uint32_t val,
               int bytes) {
  PutLe(buf, LoRomPc(snes), val, bytes);
}

std::vector<uint8_t> BuildSyntheticWallKitRomTwoProfiles() {
  std::vector<uint8_t> buf(0x200000, 0);
  constexpr uint8_t kBank = 0x30;
  auto addr = [](uint16_t off) -> uint32_t {
    return (static_cast<uint32_t>(kBank) << 16) | off;
  };
  constexpr uint16_t kRooms = 0x128;
  constexpr uint8_t kClasses = 4;
  constexpr uint8_t kProfiles = 2;
  constexpr uint8_t kKitBase = 0x19;
  constexpr uint8_t kRoutedKits = 2;

  const uint32_t hook_entry = addr(0x8700);
  const uint32_t descriptor = addr(0x8600);
  const uint32_t room_profile = addr(0x8000);
  const uint32_t sub1_class = addr(0x8200);
  const uint32_t sub2_class = addr(0x8300);
  const uint32_t profile_base = addr(0x8340);
  const uint32_t slot_src = addr(0x8360);
  const uint32_t slot_len = addr(0x8420);
  const uint32_t data = addr(0x8500);
  const uint32_t profile_blockset = addr(0x85C0);
  const uint32_t profile_palette = addr(0x85D0);
  const uint32_t kit_high_palette = addr(0x8800);

  PutLe(buf, DungeonWallKitMetadata::kDispatchPc, 0x5C, 1);
  PutLe(buf, DungeonWallKitMetadata::kDispatchPc + 1, hook_entry, 3);

  PutSnesLe(buf, hook_entry, 0x0880, 2);
  std::copy_n("WKPM", 4, buf.begin() + LoRomPc(hook_entry + 2));
  PutSnesLe(buf, hook_entry + 6, 1, 1);
  PutSnesLe(buf, hook_entry + 7, descriptor, 3);

  std::copy_n("WSR1", 4, buf.begin() + LoRomPc(descriptor));
  PutSnesLe(buf, descriptor + 4, kRooms, 2);
  PutSnesLe(buf, descriptor + 6, kClasses, 1);
  PutSnesLe(buf, descriptor + 7, kProfiles, 1);
  PutSnesLe(buf, descriptor + 8, kKitBase, 1);
  PutSnesLe(buf, descriptor + 9, kRoutedKits, 1);

  const std::array<uint32_t, 10> ptrs = {
      room_profile,    sub1_class,       sub2_class, profile_base,
      slot_src,        slot_len,         data,       profile_blockset,
      profile_palette, kit_high_palette,
  };
  for (size_t i = 0; i < ptrs.size(); ++i) {
    PutSnesLe(buf, descriptor + 10 + static_cast<uint32_t>(i) * 3, ptrs[i], 3);
  }

  std::fill_n(buf.begin() + LoRomPc(sub1_class),
              DungeonWallKitMetadata::kSub1ClassCount, 0xFF);
  std::fill_n(buf.begin() + LoRomPc(sub2_class),
              DungeonWallKitMetadata::kSub2ClassCount, 0xFF);
  std::fill_n(buf.begin() + LoRomPc(slot_src), kProfiles * kClasses * 2, 0xFF);
  std::fill_n(buf.begin() + LoRomPc(slot_len), kProfiles * kClasses * 2, 0xFF);

  for (uint8_t p = 0; p < kProfiles; ++p) {
    PutSnesLe(buf, profile_base + p * 2, p * kClasses * 2, 2);
  }

  // Room 0x00C uses profile 1 (blockset 0x19); profile 2 uses blockset 0x1A.
  PutSnesLe(buf, room_profile + 0x00C, 1, 1);
  PutSnesLe(buf, profile_blockset + 0, 0x19, 1);
  PutSnesLe(buf, profile_blockset + 1, 0x1A, 1);
  PutSnesLe(buf, profile_palette + 0, 0xFF, 1);
  PutSnesLe(buf, profile_palette + 1, 0xFF, 1);

  // Map object 0x001 -> class 0 with distinct words for profile 1 vs profile 2.
  PutSnesLe(buf, sub1_class + 0x001, 0, 1);
  PutSnesLe(buf, data + 0, 0x1111, 2);
  PutSnesLe(buf, data + 2, 0x2222, 2);
  PutSnesLe(buf, slot_src + 0, 0, 2);
  PutSnesLe(buf, slot_len + 0, 0, 2);
  PutSnesLe(buf, slot_src + kClasses * 2, 2, 2);
  PutSnesLe(buf, slot_len + kClasses * 2, 0, 2);

  return buf;
}

TEST(RoomConstructionTest, ChecksRawCeilingExtentsBeforeClipping) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000)).ok());
  Room room(0, &rom);
  for (const auto& obj :
       {RoomObject(0xC0, 62, 10, 2), RoomObject(0xC0, 10, 62, 8),
        RoomObject(0xC0, 16, 62, 8), RoomObject(0xC0, 52, 60, 8),
        RoomObject(0xC2, 62, 62, 8)})
    ASSERT_TRUE(room.AddObject(obj).ok());

  const auto findings = ReviewRoomConstruction(rom, room);
  ASSERT_EQ(findings.size(), 3);
  EXPECT_EQ(findings[0].id, "ceiling_outside_room");
  EXPECT_NE(findings[0].message.find("(65,21) inclusive"), std::string::npos);
  EXPECT_NE(findings[1].message.find("(21,65) inclusive"), std::string::npos);
  EXPECT_NE(findings[2].message.find("(27,65) inclusive"), std::string::npos);
}

TEST(RoomConstructionTest, UsesLaterWritesOnTheSpiralLandingAndSamePhysicalBg) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000)).ok());
  Room room(0, &rom);
  // Interleave the working vector. List 2 draws after list 0 on BG1.
  for (const auto& obj :
       {RoomObject(0x22, 27, 37, 0, 2),
        RoomObject(0xC7, 29, 37, 0, 0),  // earlier floor
        RoomObject(0x138, 30, 34, 0), RoomObject(0x22, 32, 37, 0),
        RoomObject(0xC7, 29, 37, 0),
        RoomObject(0x22, 32, 37, 0, 1),  // other BG
        RoomObject(0x22, 34, 37, 0),     // beside landing
        RoomObject(0x22, 30, 38, 0),     // below landing
        RoomObject(0x21, 30, 37, 0)})    // other class
    ASSERT_TRUE(room.AddObject(obj).ok());

  const auto findings = ReviewRoomConstruction(rom, room);
  ASSERT_EQ(findings.size(), 3);
  for (const auto& f : findings) {
    EXPECT_EQ(f.id, "spiral_landing_contact");
    EXPECT_EQ(f.y, 37);
  }
  EXPECT_EQ(findings[0].x, 32);
  EXPECT_EQ(findings[1].x, 30);
  EXPECT_EQ(findings[2].x, 30);
  EXPECT_NE(findings[0].message.find("2 tile(s)"), std::string::npos);
  EXPECT_NE(findings[1].message.find("3 tile(s)"), std::string::npos);
  EXPECT_NE(findings[2].message.find("1 tile(s)"), std::string::npos);
}

TEST(RoomConstructionTest, ABottomSpiralAndOutOfRoomLandingAreUnflagged) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000)).ok());
  Room room(0, &rom);
  for (const auto& obj :
       {RoomObject(0x139, 30, 34, 0), RoomObject(0x69, 32, 35, 0),
        RoomObject(0x138, 30, 61, 0), RoomObject(0x22, 31, 0, 0)})
    ASSERT_TRUE(room.AddObject(obj).ok());
  EXPECT_TRUE(ReviewRoomConstruction(rom, room).empty());
}

// A wall kit with a framed stair stamps 6x4 tiles one column west of the
// object. Its last row is y=37 here, where the plain 4x3 stair ends at y=36.
CompiledWallProfile FramedStairKit() {
  CompiledWallProfile kit;
  kit.profile_id = 4;
  kit.door_frames.emplace();
  kit.door_frames->stair_up_n.assign(DungeonWallKitMetadata::kStairPatternWords,
                                     0x0804);
  return kit;
}

TEST(RoomConstructionTest, FlagsRailsAndFloorOnAFramedStairsOwnTiles) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000)).ok());
  Room room(0, &rom);
  room.SetCustomWallProfilePreview(FramedStairKit());
  for (const auto& obj :
       {RoomObject(0x138, 30, 34, 0), RoomObject(0x22, 32, 37, 0),
        RoomObject(0xC7, 29, 37, 0), RoomObject(0x22, 27, 37, 0)})
    ASSERT_TRUE(room.AddObject(obj).ok());

  std::vector<RoomConstructionFinding> stair, landing;
  for (const auto& f : ReviewRoomConstruction(rom, room))
    (f.id == "spiral_stair_contact" ? stair : landing).push_back(f);
  ASSERT_EQ(stair.size(), 3);
  EXPECT_NE(stair[0].message.find("Object #1 $022"), std::string::npos);
  EXPECT_NE(stair[0].message.find("3 tile(s)"), std::string::npos);
  EXPECT_NE(stair[1].message.find("Object #2 $0C7"), std::string::npos);
  EXPECT_NE(stair[1].message.find("4 tile(s)"), std::string::npos);
  EXPECT_NE(stair[2].message.find("Object #3 $022"), std::string::npos);
  EXPECT_NE(stair[2].message.find("2 tile(s)"), std::string::npos);
  EXPECT_EQ(stair[0].x, 32);
  EXPECT_EQ(stair[0].y, 37);
  ASSERT_EQ(landing.size(), 1);
  EXPECT_EQ(landing[0].id, "spiral_landing_contact");
  EXPECT_EQ(landing[0].y, 38);
}

TEST(RoomConstructionTest, NormalOverlapsAroundAFramedStairStayClean) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000)).ok());
  Room room(0, &rom);
  room.SetCustomWallProfilePreview(FramedStairKit());
  for (const auto& obj :
       {RoomObject(0xC7, 29, 36, 0),   // floor under the stair, drawn first
        RoomObject(0x001, 24, 34, 8),  // wall the stair is set into
        RoomObject(0x138, 30, 34, 0),
        RoomObject(0x22, 35, 37, 0),      // rail that ends at the frame
        RoomObject(0x22, 25, 37, 0),      // rail on the other side
        RoomObject(0x22, 30, 36, 0, 1)})  // same cells on the other BG
    ASSERT_TRUE(room.AddObject(obj).ok());
  for (const auto& f : ReviewRoomConstruction(rom, room))
    ADD_FAILURE() << f.id << ": " << f.message;
}

Room RoomWith(Rom& rom, const std::vector<RoomObject>& objects) {
  Room room(0xCE, &rom);
  for (const auto& obj : objects)
    EXPECT_TRUE(room.AddObject(obj).ok());
  return room;
}

std::vector<RoomConstructionFinding> NewCovers(
    Rom& rom, const std::vector<RoomObject>& before,
    const std::vector<RoomObject>& after) {
  const Room previous = RoomWith(rom, before), current = RoomWith(rom, after);
  const auto findings =
      ReviewNewWallCovers(rom, current, nullptr, rom, previous, nullptr);
  EXPECT_TRUE(findings.ok()) << findings.status();
  return findings.value_or(std::vector<RoomConstructionFinding>{});
}

TEST(NewWallCoverTest, FlagsCeilingsAndFloorsThatNewlyCoverAWall) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000)).ok());
  const std::vector<RoomObject> before = {RoomObject(0x001, 42, 24, 4),
                                          RoomObject(0x002, 43, 34, 8)};
  auto after = before;
  for (int x : {44, 46, 48})
    after.push_back(RoomObject(0x60, x, 18, 4));
  after.push_back(RoomObject(0xC4, 46, 32, 0));
  after.push_back(RoomObject(0xC4, 46, 36, 0));
  after.push_back(RoomObject(0xC4, 50, 36, 0));

  const auto findings = NewCovers(rom, before, after);
  ASSERT_EQ(findings.size(), 6);
  for (size_t i = 0; i < 6; ++i) {
    EXPECT_EQ(findings[i].id,
              i < 3 ? "new_ceiling_over_wall" : "new_floor_over_wall");
    EXPECT_NE(findings[i].message.find(i < 3 ? "4 tile(s)" : "8 tile(s)"),
              std::string::npos)
        << findings[i].message;
  }
  EXPECT_NE(findings[0].message.find("Object #2 $060"), std::string::npos);
  EXPECT_NE(findings[0].message.find("wall #0 $001"), std::string::npos);
  EXPECT_NE(findings[3].message.find("wall #1 $002"), std::string::npos);
  // Going back to the earlier version adds no cover.
  EXPECT_TRUE(NewCovers(rom, after, before).empty());
}

TEST(NewWallCoverTest, ExistingAndNormalOverlapsStayClean) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000)).ok());
  const RoomObject wall(0x001, 42, 24, 4);
  const RoomObject cover(0x60, 44, 18, 4);
  // The same overlap in both versions, at another index.
  EXPECT_TRUE(
      NewCovers(rom, {wall, cover}, {RoomObject(0x21, 2, 2, 0), wall, cover})
          .empty());
  // Drawn before the wall, or repainted by a later wall.
  EXPECT_TRUE(NewCovers(rom, {wall}, {cover, wall}).empty());
  EXPECT_TRUE(NewCovers(rom, {wall}, {wall, cover, wall}).empty());
  // On the other BG, beside the wall, or over something that is not a wall.
  EXPECT_TRUE(
      NewCovers(rom, {wall}, {wall, RoomObject(0x60, 44, 18, 4, 1)}).empty());
  EXPECT_TRUE(
      NewCovers(rom, {wall}, {wall, RoomObject(0xC4, 42, 28, 0)}).empty());
  EXPECT_TRUE(NewCovers(rom, {}, {RoomObject(0x21, 44, 24, 0), cover}).empty());
}

TEST(RoomConstructionTest, BigRailChecksOnlyTheSelectedProfilePattern) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000)).ok());
  Room room(0, &rom);
  ASSERT_TRUE(room.AddObject(RoomObject(0x5D, 30, 35, 0)).ok());
  CompiledWallProfile kit;
  kit.profile_id = 3;
  kit.class_words[0x5D].resize(8);
  room.SetCustomWallProfilePreview(kit);
  const auto short_span = ReviewRoomConstruction(rom, room);
  ASSERT_EQ(short_span.size(), 1);
  EXPECT_EQ(short_span[0].id, "short_wall_profile_pattern");
  EXPECT_NE(short_span[0].message.find("supplies 8 words"), std::string::npos);
  EXPECT_NE(short_span[0].message.find("requires 15"), std::string::npos);

  kit.class_words[0x5D].resize(15);
  room.SetCustomWallProfilePreview(kit);
  EXPECT_TRUE(ReviewRoomConstruction(rom, room).empty());
  kit.class_words.clear();
  room.SetCustomWallProfilePreview(kit);
  EXPECT_TRUE(ReviewRoomConstruction(rom, room).empty());
}

TEST(DungeonRoomDiagnosticsTest, AuditRoomStairsDetectsOneWayAndSuggestsFix) {
  // Exact Shrine 2 Power softlock scenario:
  // Room $084 -> stair1 = $86; Room $086 -> stair1..4 = $74 (stale!).
  std::unordered_map<int, Room> rooms;
  rooms.emplace(0x84, Room(0x84, nullptr));
  rooms.emplace(0x86, Room(0x86, nullptr));
  rooms.emplace(0x74, Room(0x74, nullptr));

  rooms.at(0x84).SetStaircaseRoom(0, 0x86);
  for (int i = 0; i < 4; ++i) {
    rooms.at(0x86).SetStaircaseRoom(i, 0x74);
  }

  auto lookup = [&](int id) -> const Room* {
    auto it = rooms.find(id);
    return it == rooms.end() ? nullptr : &it->second;
  };

  const auto bad_report = AuditRoomStairs(0x86, lookup);
  EXPECT_EQ(bad_report.configured_count, 4);
  EXPECT_EQ(bad_report.warning_count, 4);
  ASSERT_EQ(bad_report.incoming_stair_rooms, (std::vector<int>{0x84}));
  for (int i = 0; i < 4; ++i) {
    EXPECT_FALSE(bad_report.slots[i].is_reciprocal);
    ASSERT_TRUE(bad_report.slots[i].suggested_return_room.has_value());
    EXPECT_EQ(*bad_report.slots[i].suggested_return_room, 0x84);
  }

  // Applying the suggested fix ($74 -> $84) resolves all 4 warnings.
  for (int i = 0; i < 4; ++i) {
    rooms.at(0x86).SetStaircaseRoom(i, 0x84);
  }
  const auto fixed_report = AuditRoomStairs(0x86, lookup);
  EXPECT_EQ(fixed_report.warning_count, 0);
  for (int i = 0; i < 4; ++i) {
    EXPECT_TRUE(fixed_report.slots[i].is_reciprocal);
    EXPECT_FALSE(fixed_report.slots[i].suggested_return_room.has_value());
  }
}

// Leftover header bytes that no stair reads were shown as red "One-way" rows
// and offered a Fix that would rewrite them (room $038 on a real ROM has one
// used slot and three leftovers).
TEST(DungeonRoomDiagnosticsTest, AuditRoomStairsTreatsUnusedSlotsAsNotAFault) {
  std::unordered_map<int, Room> rooms;
  for (int id : {0x28, 0x37, 0x38}) {
    rooms.emplace(id, Room(id, nullptr));
  }
  const std::array<uint8_t, 4> bytes{0x28, 0x18, 0x48, 0x39};
  for (int i = 0; i < 4; ++i) {
    rooms.at(0x38).SetStaircaseRoom(i, bytes[i]);
  }
  rooms.at(0x28).SetStaircaseRoom(0, 0x38);  // Slot 1 is a real pair.
  rooms.at(0x37).SetStaircaseRoom(0, 0x38);  // Incoming, never returned.
  auto lookup = [&](int id) -> const Room* {
    auto it = rooms.find(id);
    return it == rooms.end() ? nullptr : &it->second;
  };

  RoomLinkFacts facts;
  facts.room_id = 0x38;
  facts.stair_bytes = bytes;
  facts.stair_slot_used[0] = true;
  const RoomStairSlotUses uses = ClassifyRoomStairSlots(facts);
  EXPECT_EQ(uses, (RoomStairSlotUses{
                      RoomStairSlotUse::kStair, RoomStairSlotUse::kUnused,
                      RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused}));

  const auto report = AuditRoomStairs(0x38, lookup, &uses);
  EXPECT_EQ(report.configured_count, 4);
  EXPECT_EQ(report.unused_count, 3);
  EXPECT_EQ(report.warning_count, 0);
  EXPECT_TRUE(report.slots[0].is_reciprocal);
  for (int i = 1; i < 4; ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(report.slots[i].use, RoomStairSlotUse::kUnused);
    EXPECT_FALSE(report.slots[i].suggested_return_room.has_value());
    EXPECT_EQ(report.slots[i].note.rfind("Unused", 0), 0u)
        << report.slots[i].note;
  }
}

TEST(DungeonRoomDiagnosticsTest,
     AuditRoomStairsSeparatesDoorWarpTagAndEstimatedSlots) {
  RoomLinkFacts facts;
  facts.room_id = 0x50;
  facts.stair_bytes = {0x51, 0x00, 0x60, 0x61};
  facts.stair_slot_used[0] = true;
  facts.stair_slot_estimated[0] = true;
  RoomLinkFacts::Door teleport;
  teleport.direction = static_cast<int>(DoorDirection::East);
  teleport.outer = true;
  teleport.role = RoomDoorRole::kTeleport;
  facts.doors.push_back(teleport);
  const RoomStairSlotUses uses = ClassifyRoomStairSlots(facts);
  EXPECT_EQ(uses,
            (RoomStairSlotUses{
                RoomStairSlotUse::kStairEstimated, RoomStairSlotUse::kUnused,
                RoomStairSlotUse::kUnused, RoomStairSlotUse::kTeleportDoor}));

  std::unordered_map<int, Room> rooms;
  for (int id : {0x4F, 0x50, 0x51}) {
    rooms.emplace(id, Room(id, nullptr));
  }
  for (int i = 0; i < 4; ++i) {
    rooms.at(0x50).SetStaircaseRoom(i, facts.stair_bytes[i]);
  }
  rooms.at(0x4F).SetStaircaseRoom(0, 0x50);  // Incoming, never returned.
  auto lookup = [&](int id) -> const Room* {
    auto it = rooms.find(id);
    return it == rooms.end() ? nullptr : &it->second;
  };
  const auto report = AuditRoomStairs(0x50, lookup, &uses);
  // The stair is still one-way, but its slot is only a placement-order guess,
  // so no header rewrite is offered.
  EXPECT_EQ(report.warning_count, 1);
  EXPECT_FALSE(report.slots[0].is_reciprocal);
  EXPECT_FALSE(report.slots[0].suggested_return_room.has_value());
  EXPECT_NE(report.slots[0].note.find("placement order"), std::string::npos);
  EXPECT_EQ(report.unused_count, 1);
  EXPECT_EQ(report.slots[3].use, RoomStairSlotUse::kTeleportDoor);
  EXPECT_FALSE(report.slots[3].suggested_return_room.has_value());

  RoomLinkFacts tagged;
  tagged.room_id = 0x52;
  tagged.tag1 = 0x40;
  tagged.stair_bytes = {0x53, 0x54, 0x55, 0x56};
  EXPECT_EQ(ClassifyRoomStairSlots(tagged, {0x40}),
            (RoomStairSlotUses{
                RoomStairSlotUse::kWarpTag, RoomStairSlotUse::kWarpTag,
                RoomStairSlotUse::kWarpTag, RoomStairSlotUse::kWarpTag}));
  EXPECT_EQ(ClassifyRoomStairSlots(tagged)[0], RoomStairSlotUse::kUnused);
}

// Incoming stairs and reciprocity apply the same used/unused rule to other
// rooms: unused leftover header bytes, teleport doors and warp tags in another
// room must not appear in `incoming_stair_rooms`, while a real two-way stair
// (control: $028 <-> $038) stays listed and reciprocal.
// Note: `{0x28, 0x18, 0x48, 0x39}` is a synthetic unit fixture matching
// `AuditRoomStairsTreatsUnusedSlotsAsNotAFault`, not the live ROM header.
TEST(DungeonRoomDiagnosticsTest,
     AuditRoomStairsSkipsOtherRoomsUnusedSlotsAndKeepsTwoWayControl) {
  std::unordered_map<int, Room> rooms;
  for (int id : {0x28, 0x37, 0x38, 0x39, 0x40, 0x50, 0x52}) {
    rooms.emplace(id, Room(id, nullptr));
  }
  const std::array<uint8_t, 4> room38_bytes{0x28, 0x18, 0x48, 0x39};
  for (int i = 0; i < 4; ++i) {
    rooms.at(0x38).SetStaircaseRoom(i, room38_bytes[i]);
  }
  rooms.at(0x28).SetStaircaseRoom(0, 0x38);  // Real two-way stair (control).
  rooms.at(0x37).SetStaircaseRoom(0, 0x38);  // Unused leftover byte.
  rooms.at(0x39).SetStaircaseRoom(0, 0x28);  // Used stair elsewhere.
  rooms.at(0x39).SetStaircaseRoom(1, 0x38);  // Unused leftover byte to $038.
  rooms.at(0x40).SetStaircaseRoom(0, 0x41);  // Unrelated room (header filter).
  rooms.at(0x50).SetStaircaseRoom(3, 0x38);  // East teleport door, not a stair.
  rooms.at(0x52).SetStaircaseRoom(0, 0x38);  // Warp tag slot, not a stair.

  auto lookup = [&](int id) -> const Room* {
    auto it = rooms.find(id);
    return it == rooms.end() ? nullptr : &it->second;
  };

  std::unordered_map<int, RoomStairSlotUses> uses_by_room;
  {
    RoomLinkFacts facts;
    facts.room_id = 0x38;
    facts.stair_bytes = room38_bytes;
    facts.stair_slot_used[0] = true;
    uses_by_room[0x38] = ClassifyRoomStairSlots(facts);
  }
  {
    RoomLinkFacts facts;
    facts.room_id = 0x28;
    facts.stair_bytes = {0x38, 0, 0, 0};
    facts.stair_slot_used[0] = true;
    uses_by_room[0x28] = ClassifyRoomStairSlots(facts);
  }
  {
    RoomLinkFacts facts;
    facts.room_id = 0x37;
    facts.stair_bytes = {0x38, 0, 0, 0};
    uses_by_room[0x37] = ClassifyRoomStairSlots(facts);
  }
  {
    RoomLinkFacts facts;
    facts.room_id = 0x39;
    facts.stair_bytes = {0x28, 0x38, 0, 0};
    facts.stair_slot_used[0] = true;
    uses_by_room[0x39] = ClassifyRoomStairSlots(facts);
  }
  {
    RoomLinkFacts facts;
    facts.room_id = 0x40;
    facts.stair_bytes = {0x41, 0, 0, 0};
    facts.stair_slot_used[0] = true;
    uses_by_room[0x40] = ClassifyRoomStairSlots(facts);
  }
  {
    RoomLinkFacts facts;
    facts.room_id = 0x50;
    facts.stair_bytes = {0, 0, 0, 0x38};
    RoomLinkFacts::Door teleport;
    teleport.direction = static_cast<int>(DoorDirection::East);
    teleport.outer = true;
    teleport.role = RoomDoorRole::kTeleport;
    facts.doors.push_back(teleport);
    uses_by_room[0x50] = ClassifyRoomStairSlots(facts);
  }
  {
    RoomLinkFacts facts;
    facts.room_id = 0x52;
    facts.tag1 = 0x40;
    facts.stair_bytes = {0x38, 0, 0, 0};
    uses_by_room[0x52] = ClassifyRoomStairSlots(facts, {0x40});
  }

  std::vector<int> queried_rooms;
  auto uses_lookup = [&](int id) -> std::optional<RoomStairSlotUses> {
    queried_rooms.push_back(id);
    auto it = uses_by_room.find(id);
    if (it == uses_by_room.end()) {
      return std::nullopt;
    }
    return it->second;
  };

  const auto report =
      AuditRoomStairs(0x38, lookup, &uses_by_room.at(0x38), uses_lookup);
  EXPECT_EQ(report.incoming_stair_rooms, (std::vector<int>{0x28}));
  EXPECT_TRUE(report.incoming_unclassified_rooms.empty());
  EXPECT_TRUE(report.slots[0].is_reciprocal);
  EXPECT_EQ(report.warning_count, 0);
  EXPECT_EQ(report.unused_count, 3);
  // Header pre-filter skips unrelated rooms ($040) and queries each matching
  // candidate ($028, $037, $039, $050, $052) at most once.
  EXPECT_EQ(queried_rooms, (std::vector<int>{0x28, 0x37, 0x39, 0x50, 0x52}));

  // Same result when resolving the current room through `slot_uses_lookup`.
  const auto via_lookup_only =
      AuditRoomStairs(0x38, lookup, nullptr, uses_lookup);
  EXPECT_EQ(via_lookup_only.incoming_stair_rooms, (std::vector<int>{0x28}));
  EXPECT_TRUE(via_lookup_only.incoming_unclassified_rooms.empty());
  EXPECT_TRUE(via_lookup_only.slots[0].is_reciprocal);
  EXPECT_EQ(via_lookup_only.warning_count, 0);
  EXPECT_EQ(via_lookup_only.unused_count, 3);
}

// Unused leftover bytes on other rooms (or on the current room itself) must
// never fake reciprocity, suggest a bogus Fix, or block a real Fix.
TEST(DungeonRoomDiagnosticsTest,
     AuditRoomStairsUnusedIncomingDoesNotSuggestOrBlockFix) {
  std::unordered_map<int, Room> rooms;
  for (int id : {0x37, 0x74, 0x84, 0x86}) {
    rooms.emplace(id, Room(id, nullptr));
  }
  rooms.at(0x86).SetStaircaseRoom(0, 0x74);  // Used stale one-way stair.
  rooms.at(0x86).SetStaircaseRoom(1, 0x84);  // Unused leftover byte on $086.
  rooms.at(0x74).SetStaircaseRoom(0, 0x86);  // Unused leftover byte on dest.
  rooms.at(0x37).SetStaircaseRoom(0, 0x86);  // Unused leftover byte elsewhere.

  auto lookup = [&](int id) -> const Room* {
    auto it = rooms.find(id);
    return it == rooms.end() ? nullptr : &it->second;
  };

  std::unordered_map<int, RoomStairSlotUses> uses_by_room;
  uses_by_room[0x86] = {RoomStairSlotUse::kStair, RoomStairSlotUse::kUnused,
                        RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused};
  uses_by_room[0x74] = {RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused,
                        RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused};
  uses_by_room[0x37] = {RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused,
                        RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused};
  uses_by_room[0x84] = {RoomStairSlotUse::kStair, RoomStairSlotUse::kUnused,
                        RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused};

  auto uses_lookup = [&](int id) -> std::optional<RoomStairSlotUses> {
    auto it = uses_by_room.find(id);
    if (it == uses_by_room.end()) {
      return std::nullopt;
    }
    return it->second;
  };

  // Without a real incoming stair from $084, neither $074's nor $037's unused
  // header byte counts as incoming, fakes reciprocity, or offers Fix->$037.
  const auto without_real_incoming =
      AuditRoomStairs(0x86, lookup, &uses_by_room.at(0x86), uses_lookup);
  EXPECT_TRUE(without_real_incoming.incoming_stair_rooms.empty());
  EXPECT_TRUE(without_real_incoming.incoming_unclassified_rooms.empty());
  EXPECT_FALSE(without_real_incoming.slots[0].is_reciprocal);
  EXPECT_EQ(without_real_incoming.warning_count, 1);
  EXPECT_FALSE(
      without_real_incoming.slots[0].suggested_return_room.has_value());

  // Adding a real stair $084 -> $086 yields Fix->$084 despite both $037's
  // unused incoming byte and $086's own unused slot 1 holding 0x84.
  rooms.at(0x84).SetStaircaseRoom(0, 0x86);
  const auto with_real_incoming =
      AuditRoomStairs(0x86, lookup, &uses_by_room.at(0x86), uses_lookup);
  EXPECT_EQ(with_real_incoming.incoming_stair_rooms, (std::vector<int>{0x84}));
  EXPECT_TRUE(with_real_incoming.incoming_unclassified_rooms.empty());
  EXPECT_FALSE(with_real_incoming.slots[0].is_reciprocal);
  ASSERT_TRUE(with_real_incoming.slots[0].suggested_return_room.has_value());
  EXPECT_EQ(*with_real_incoming.slots[0].suggested_return_room, 0x84);
}

// Source rooms that cannot be classified (e.g. D4 water-state rooms
// $025/$026/$037 on the live ROM) must be listed separately in
// `incoming_unclassified_rooms`, excluded from `incoming_stair_rooms`, and
// never offered as a Fix target. Any unclassified incoming source without a
// return slot in `outgoing_dests` also withholds Fix suggestions, while a
// control where the unclassified room has a return slot still offers Fix.
TEST(DungeonRoomDiagnosticsTest,
     AuditRoomStairsExcludesUnclassifiableSourcesFromIncomingAndFix) {
  std::unordered_map<int, Room> rooms;
  for (int id : {0x20, 0x28, 0x37, 0x38, 0x84}) {
    rooms.emplace(id, Room(id, nullptr));
  }
  rooms.at(0x28).SetStaircaseRoom(0, 0x20);  // Used one-way stair -> $020.
  rooms.at(0x37).SetStaircaseRoom(0, 0x28);  // Unclassifiable source -> $028.

  auto lookup = [&](int id) -> const Room* {
    auto it = rooms.find(id);
    return it == rooms.end() ? nullptr : &it->second;
  };

  std::unordered_map<int, RoomStairSlotUses> uses_by_room;
  uses_by_room[0x28] = {RoomStairSlotUse::kStair, RoomStairSlotUse::kUnused,
                        RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused};
  uses_by_room[0x20] = {RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused,
                        RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused};
  uses_by_room[0x38] = {RoomStairSlotUse::kStair, RoomStairSlotUse::kUnused,
                        RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused};
  uses_by_room[0x84] = {RoomStairSlotUse::kStair, RoomStairSlotUse::kUnused,
                        RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused};
  // $037 intentionally omitted so `optional_lookup` returns std::nullopt.

  auto optional_lookup = [&](int id) -> std::optional<RoomStairSlotUses> {
    auto it = uses_by_room.find(id);
    if (it == uses_by_room.end()) {
      return std::nullopt;
    }
    return it->second;
  };

  // Example 1: lookup returns std::nullopt for $037; $037 must not appear in
  // `incoming_stair_rooms` or drive Fix->$037.
  const auto nullopt_report =
      AuditRoomStairs(0x28, lookup, &uses_by_room.at(0x28), optional_lookup);
  EXPECT_TRUE(nullopt_report.incoming_stair_rooms.empty());
  ASSERT_EQ(nullopt_report.incoming_unclassified_rooms.size(), 1u);
  EXPECT_EQ(nullopt_report.incoming_unclassified_rooms[0].room_id, 0x37);
  EXPECT_FALSE(nullopt_report.incoming_unclassified_rooms[0].reason.empty());
  EXPECT_FALSE(nullopt_report.slots[0].is_reciprocal);
  EXPECT_EQ(nullopt_report.warning_count, 1);
  EXPECT_FALSE(nullopt_report.slots[0].suggested_return_room.has_value());

  // Example 2: explicit error reason (D4 water-state message) alongside a real
  // two-way stair control ($028 <-> $038).
  constexpr char kWaterStateReason[] =
      "D4 water room objects require an explicit runtime water state";
  auto reason_lookup = [&](int id) -> RoomStairSlotUsesResolution {
    if (id == 0x37) {
      return RoomStairSlotUsesResolution::Unclassified(kWaterStateReason);
    }
    auto it = uses_by_room.find(id);
    if (it == uses_by_room.end()) {
      return std::nullopt;
    }
    return it->second;
  };
  rooms.at(0x28).SetStaircaseRoom(0, 0x38);
  rooms.at(0x38).SetStaircaseRoom(0, 0x28);
  const auto control_report =
      AuditRoomStairs(0x28, lookup, &uses_by_room.at(0x28), reason_lookup);
  EXPECT_EQ(control_report.incoming_stair_rooms, (std::vector<int>{0x38}));
  EXPECT_EQ(control_report.incoming_unclassified_rooms,
            (std::vector<UnclassifiedIncomingRoom>{{0x37, kWaterStateReason}}));
  EXPECT_TRUE(control_report.slots[0].is_reciprocal);
  EXPECT_EQ(control_report.warning_count, 0);

  // Example 3: unclassifiable incoming room ($037) with no return slot in
  // `outgoing_dests` could be a second one-way stair into $028, so Fix->$038
  // must be withheld on both one-way and points-to-self slots.
  rooms.at(0x28).SetStaircaseRoom(0, 0x20);
  const auto withheld_one_way =
      AuditRoomStairs(0x28, lookup, &uses_by_room.at(0x28), reason_lookup);
  EXPECT_EQ(withheld_one_way.incoming_stair_rooms, (std::vector<int>{0x38}));
  EXPECT_EQ(withheld_one_way.incoming_unclassified_rooms,
            (std::vector<UnclassifiedIncomingRoom>{{0x37, kWaterStateReason}}));
  EXPECT_FALSE(withheld_one_way.slots[0].is_reciprocal);
  EXPECT_EQ(withheld_one_way.warning_count, 1);
  EXPECT_FALSE(withheld_one_way.slots[0].suggested_return_room.has_value());
  EXPECT_NE(withheld_one_way.slots[0].note.find(
                "Fix withheld: $037 could not be classified"),
            std::string::npos);

  rooms.at(0x28).SetStaircaseRoom(0, 0x28);  // Points to self.
  const auto withheld_self =
      AuditRoomStairs(0x28, lookup, &uses_by_room.at(0x28), reason_lookup);
  EXPECT_TRUE(withheld_self.slots[0].points_to_self);
  EXPECT_EQ(withheld_self.warning_count, 1);
  EXPECT_FALSE(withheld_self.slots[0].suggested_return_room.has_value());
  EXPECT_NE(withheld_self.slots[0].note.find(
                "Fix withheld: $037 could not be classified"),
            std::string::npos);

  // Unused slot 1 pointing to $037 does not count as a return slot.
  rooms.at(0x28).SetStaircaseRoom(0, 0x20);
  rooms.at(0x28).SetStaircaseRoom(1, 0x37);
  const auto unused_return_report =
      AuditRoomStairs(0x28, lookup, &uses_by_room.at(0x28), reason_lookup);
  EXPECT_FALSE(unused_return_report.slots[0].suggested_return_room.has_value());
  EXPECT_NE(unused_return_report.slots[0].note.find(
                "Fix withheld: $037 could not be classified"),
            std::string::npos);

  // Control: once $028 has a used stair returning to $037 (`outgoing_dests`
  // contains $037), $038 is the sole unreciprocated candidate and Fix->$038 is
  // offered again on both one-way and points-to-self slots.
  const RoomStairSlotUses two_stair_uses = {
      RoomStairSlotUse::kStair, RoomStairSlotUse::kStair,
      RoomStairSlotUse::kUnused, RoomStairSlotUse::kUnused};
  const auto reciprocated_one_way =
      AuditRoomStairs(0x28, lookup, &two_stair_uses, reason_lookup);
  EXPECT_EQ(reciprocated_one_way.incoming_stair_rooms,
            (std::vector<int>{0x38}));
  EXPECT_EQ(reciprocated_one_way.incoming_unclassified_rooms,
            (std::vector<UnclassifiedIncomingRoom>{{0x37, kWaterStateReason}}));
  EXPECT_FALSE(reciprocated_one_way.slots[0].is_reciprocal);
  ASSERT_TRUE(reciprocated_one_way.slots[0].suggested_return_room.has_value());
  EXPECT_EQ(*reciprocated_one_way.slots[0].suggested_return_room, 0x38);
  EXPECT_FALSE(reciprocated_one_way.slots[1].is_reciprocal);
  EXPECT_FALSE(reciprocated_one_way.slots[1].suggested_return_room.has_value());
  EXPECT_NE(reciprocated_one_way.slots[1].note.find("Unverified"),
            std::string::npos);
  EXPECT_EQ(reciprocated_one_way.warning_count, 2);

  rooms.at(0x28).SetStaircaseRoom(0, 0x28);  // Points to self control.
  const auto reciprocated_self =
      AuditRoomStairs(0x28, lookup, &two_stair_uses, reason_lookup);
  EXPECT_TRUE(reciprocated_self.slots[0].points_to_self);
  ASSERT_TRUE(reciprocated_self.slots[0].suggested_return_room.has_value());
  EXPECT_EQ(*reciprocated_self.slots[0].suggested_return_room, 0x38);

  // Example 4: when the destination itself ($037) is unclassifiable, it is not
  // marked reciprocal and no Fix overwrites the unverified link (even with a
  // real unreciprocated incoming stair from $084).
  rooms.at(0x28).SetStaircaseRoom(1, 0x00);
  rooms.at(0x28).SetStaircaseRoom(0, 0x37);
  rooms.at(0x38).SetStaircaseRoom(0, 0x00);
  rooms.at(0x84).SetStaircaseRoom(0, 0x28);
  const auto unverified_dest =
      AuditRoomStairs(0x28, lookup, &uses_by_room.at(0x28), reason_lookup);
  EXPECT_EQ(unverified_dest.incoming_stair_rooms, (std::vector<int>{0x84}));
  EXPECT_EQ(unverified_dest.incoming_unclassified_rooms,
            (std::vector<UnclassifiedIncomingRoom>{{0x37, kWaterStateReason}}));
  EXPECT_FALSE(unverified_dest.slots[0].is_reciprocal);
  EXPECT_EQ(unverified_dest.warning_count, 1);
  EXPECT_FALSE(unverified_dest.slots[0].suggested_return_room.has_value());
  EXPECT_NE(unverified_dest.slots[0].note.find("Unverified"),
            std::string::npos);
}

// Control: a slot a stair is known to use keeps the one-way warning and Fix.
TEST(DungeonRoomDiagnosticsTest, AuditRoomStairsStillFixesUsedOneWayStair) {
  std::unordered_map<int, Room> rooms;
  for (int id : {0x74, 0x84, 0x86}) {
    rooms.emplace(id, Room(id, nullptr));
  }
  rooms.at(0x84).SetStaircaseRoom(0, 0x86);
  rooms.at(0x86).SetStaircaseRoom(0, 0x74);
  auto lookup = [&](int id) -> const Room* {
    auto it = rooms.find(id);
    return it == rooms.end() ? nullptr : &it->second;
  };
  RoomLinkFacts facts;
  facts.room_id = 0x86;
  facts.stair_bytes = {0x74, 0, 0, 0};
  facts.stair_slot_used[0] = true;
  const RoomStairSlotUses uses = ClassifyRoomStairSlots(facts);
  ASSERT_EQ(uses[0], RoomStairSlotUse::kStair);

  const auto report = AuditRoomStairs(0x86, lookup, &uses);
  EXPECT_EQ(report.warning_count, 1);
  EXPECT_EQ(report.unused_count, 0);
  ASSERT_TRUE(report.slots[0].suggested_return_room.has_value());
  EXPECT_EQ(*report.slots[0].suggested_return_room, 0x84);
  EXPECT_EQ(report.slots[0].note.find("placement order"), std::string::npos);
}

TEST(DungeonRoomDiagnosticsTest, IsStairObjectIdMatchesAlttpStaircaseTables) {
  // All 15 inter-room header stairs ($06B0) and 10 intra-room auto/water-hop
  // stairs ($06B8 / $06EC) in usdasm bank_01.asm.
  constexpr int16_t kExpectedStairIds[] = {
      0x12D, 0x12E, 0x12F, 0x130, 0x131, 0x132, 0x133, 0x135, 0x136,
      0x138, 0x139, 0x13A, 0x13B, 0xF9B, 0xF9C, 0xF9D, 0xF9E, 0xF9F,
      0xFA0, 0xFA1, 0xFA6, 0xFA7, 0xFA8, 0xFA9, 0xFB3,
  };
  for (int16_t id : kExpectedStairIds) {
    EXPECT_TRUE(IsStairObjectId(id)) << "expected stair id=" << id;
  }

  // Non-stairs previously miscounted by dungeon_room_diagnostics.cc or
  // dungeon_doctor_commands.cc, plus decorative non-table IDs and sentinels.
  constexpr int16_t kNonStairIds[] = {
      -1,    0x000, 0x021, 0x05D, 0x05E, 0x05F, 0x071,
      0x072, 0x134, 0x137, 0x13C, 0x13D, 0x13E, 0x13F,
      0xFA2, 0xFA3, 0xFA4, 0xFA5, 0xFB4, 0xFB5, 0xFB6,
  };
  for (int16_t id : kNonStairIds) {
    EXPECT_FALSE(IsStairObjectId(id)) << "unexpected stair id=" << id;
  }
}

TEST(DungeonRoomDiagnosticsTest, AuditRoomStairsCountsOnlyRealStairObjects) {
  std::unordered_map<int, Room> rooms;
  for (int id : {0x10, 0x11, 0x12, 0x13}) {
    rooms.emplace(id, Room(id, nullptr));
  }

  // Failing example: rails and other non-stair objects must count as 0 stairs.
  rooms.at(0x10).SetTileObjects({
      RoomObject(0x05D, 10, 10, 4, 0),  // Thick rail
      RoomObject(0x05E, 10, 14, 2, 0),  // Blocks
      RoomObject(0x05F, 10, 18, 2, 0),  // Long rail
      RoomObject(0x071, 20, 10, 2, 0),  // Carpet trim
      RoomObject(0x072, 24, 10, 0, 0),  // Nothing
      RoomObject(0x13C, 12, 22, 0, 0),  // Sanctuary wall
      RoomObject(0x13D, 12, 30, 0, 0),  // Sanctuary pew
  });

  // Controls: previously missed inter-room stairs count 1 each.
  rooms.at(0x11).SetTileObjects({
      RoomObject(0x12F, 16, 16, 0, 0),  // Interroom stairs B (down)
  });
  rooms.at(0x12).SetTileObjects({
      RoomObject(0xF9E, 16, 16, 0, 0),  // Interroom straight stairs up (N, top)
  });

  // Mixed room: real stairs are counted; rails and non-stream entries are not.
  RoomObject torch_with_stair_id(0x12F, 8, 8, 0, 0);
  torch_with_stair_id.set_options(ObjectOption::Torch);
  rooms.at(0x13).SetTileObjects({
      RoomObject(0x05D, 10, 10, 4, 0),  // Thick rail (not a stair)
      RoomObject(0x12F, 16, 16, 0, 0),  // Interroom stairs B (down)
      RoomObject(0xF9E, 24, 16, 0, 0),  // Straight stairs up (N, top)
      RoomObject(0xFA6, 32, 16, 0, 0),  // Straight stairs up (N, bottom)
      torch_with_stair_id,
  });

  auto lookup = [&](int id) -> const Room* {
    auto it = rooms.find(id);
    return it == rooms.end() ? nullptr : &it->second;
  };

  EXPECT_EQ(AuditRoomStairs(0x10, lookup).stair_object_count, 0);
  EXPECT_EQ(AuditRoomStairs(0x11, lookup).stair_object_count, 1);
  EXPECT_EQ(AuditRoomStairs(0x12, lookup).stair_object_count, 1);
  EXPECT_EQ(AuditRoomStairs(0x13, lookup).stair_object_count, 3);
}

TEST(DungeonRoomDiagnosticsTest, AuditRoomPitsClassifiesAllCases) {
  std::vector<uint8_t> rom_bytes(0x80000, 0);
  // Configure RoomsWithPitDamage table at SNES $00:990C (PC 0x0190C) with 2 entries.
  rom_bytes[kPitCount - 1] = 0xA2;  // LDX.w #$0002
  rom_bytes[kPitCount] = 0x02;      // 2 entries: offsets 0 and 2
  rom_bytes[kPitCount + 1] = 0x00;
  rom_bytes[kPitCount + 2] = 0xA5;  // LDA.b $A0
  rom_bytes[kPitCount + 3] = 0xA0;
  rom_bytes[kPitPointer - 1] = 0xDF;  // CMP.l $00990C,X
  PutLe(rom_bytes, kPitPointer, 0x00990C, 3);
  PutLe(rom_bytes, 0x0190C, 0x0025, 2);
  PutLe(rom_bytes, 0x0190E, 0x0086, 2);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  Room no_pit_room(0x010, &rom);
  EXPECT_EQ(AuditRoomPits(&rom, no_pit_room).classification,
            RoomPitClassification::kNoPits);

  RoomObject pit_obj(0x0A4, 10, 10, 0, 0);

  Room dmg_room(0x086, &rom);
  dmg_room.SetTileObjects({pit_obj});
  const auto dmg = AuditRoomPits(&rom, dmg_room);
  EXPECT_EQ(dmg.classification, RoomPitClassification::kDamageReset);
  EXPECT_TRUE(dmg.in_pit_damage_table);

  Room valid_hw_room(0x050, &rom);
  valid_hw_room.SetTileObjects({pit_obj});
  valid_hw_room.SetHolewarp(0x51);
  const auto hw = AuditRoomPits(&rom, valid_hw_room);
  EXPECT_EQ(hw.classification, RoomPitClassification::kHolewarpValid);
  EXPECT_EQ(hw.holewarp_destination_room, 0x051);

  Room risk_room(0x052, &rom);
  risk_room.SetTileObjects({pit_obj});
  risk_room.SetHolewarp(0x00);
  EXPECT_EQ(AuditRoomPits(&rom, risk_room).classification,
            RoomPitClassification::kHolewarpRisk);
}

TEST(DungeonRoomDiagnosticsTest,
     DetectsHookedPitDamageTableWithoutGuessingExtent) {
  std::vector<uint8_t> rom_bytes(0x80000, 0);
  // Oracle sky_pit_damage.asm bytes at PC 0x394A5..0x394AD:
  // JML $58E7C6; NOP; CMP.l $33F860,X (0xC6 is even and must NOT be read as
  // a table max offset of 100 words).
  const uint8_t hooked_bytes[] = {0x5C, 0xC6, 0xE7, 0x58, 0xEA,
                                  0xDF, 0x60, 0xF8, 0x33};
  std::copy(std::begin(hooked_bytes), std::end(hooked_bytes),
            rom_bytes.begin() + (kPitCount - 1));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  const auto info = PitDamageTable::InspectRomFormat(rom);
  EXPECT_EQ(info.format, PitDamageTableFormat::kHookedExtended);
  EXPECT_EQ(info.hook_target_snes, 0x58E7C6u);
  EXPECT_EQ(info.table_snes_address, 0x33F860u);

  PitDamageTable table;
  ASSERT_TRUE(PitDamageTable::LoadFromRom(&rom, &table).ok());
  EXPECT_TRUE(table.is_hooked_extended());
  EXPECT_FALSE(table.is_vanilla_inline());
  EXPECT_TRUE(table.room_ids().empty());
  EXPECT_EQ(table.hook_target_snes(), 0x58E7C6u);
  EXPECT_EQ(table.table_snes_address(), 0x33F860u);
  EXPECT_TRUE(absl::IsFailedPrecondition(table.SaveToRom(&rom)));

  const auto original = rom.vector();
  rom.ClearDirty();
  ASSERT_TRUE(SaveAllPits(&rom).ok());
  ASSERT_TRUE(SaveAllPits(&rom, &table).ok());
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(rom.vector(), original);
  table.MarkDirty();
  EXPECT_TRUE(absl::IsFailedPrecondition(SaveAllPits(&rom, &table)));
  EXPECT_TRUE(table.dirty());
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(rom.vector(), original);

  Room pit_room(0x090, &rom);
  pit_room.SetTileObjects({RoomObject(0x0A4, 10, 10, 0, 0)});
  const auto report = AuditRoomPits(&rom, pit_room);
  EXPECT_FALSE(report.pit_table_loaded);
  EXPECT_FALSE(report.in_pit_damage_table);

  // Unknown opcode at 0x394A5 fails closed on LoadFromRom.
  rom_bytes[kPitCount - 1] = 0xEA;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());
  EXPECT_EQ(PitDamageTable::InspectRomFormat(rom).format,
            PitDamageTableFormat::kUnknown);
  EXPECT_TRUE(
      absl::IsFailedPrecondition(PitDamageTable::LoadFromRom(&rom, &table)));
  GameData data(&rom);
  LoadOptions options;
  options.load_graphics = options.load_palettes = options.load_gfx_groups =
      false;
  options.expand_rom = options.populate_metadata = false;
  const auto result = LoadGameData(rom, data, options);
  ASSERT_TRUE(result.ok()) << result;
  EXPECT_EQ(data.pit_damage_table.source_format(),
            PitDamageTableFormat::kUnknown);
  EXPECT_TRUE(data.pit_damage_table.room_ids().empty());
  EXPECT_TRUE(
      absl::IsFailedPrecondition(data.pit_damage_table.SaveToRom(&rom)));
  EXPECT_EQ(rom.vector(), rom_bytes);
}

TEST(DungeonRoomDiagnosticsTest, StyleManifestParsesAssignsAndPreservesJson) {
  const std::string wall_profiles_json = R"({
    "_doc": "Custom profiles doc",
    "profiles": [
      {"id": 1, "name": "grotto_floor", "words": "grotto.words.json"},
      {"id": 2, "name": "ice_timber", "words": "ice.words.json"}
    ],
    "groups": [
      {"name": "d1", "kind": "dungeon", "profile": "grotto_floor", "rooms": ["009", "00A"]},
      {"name": "estate", "kind": "room_group", "profile": "ice_timber", "rooms": ["0DB"]}
    ]
  })";

  auto wp_or = DungeonStyleManifest::Parse(wall_profiles_json);
  ASSERT_TRUE(wp_or.ok()) << wp_or.status();
  auto wp = std::move(*wp_or);
  EXPECT_EQ(wp.kind(), DungeonStyleManifest::Kind::kWallProfileGroups);
  EXPECT_EQ(wp.ProfileNameForId(1), "grotto_floor");
  EXPECT_EQ(wp.ProfileNameForId(2), "ice_timber");

  auto assigned = wp.FindRoomAssignment(0x00A);
  ASSERT_TRUE(assigned.has_value());
  EXPECT_EQ(assigned->group_or_style, "d1");
  EXPECT_EQ(assigned->profile_id, 1);

  // Move room 0x00A to "estate" and verify round-trip preserves format & _doc.
  ASSERT_TRUE(wp.AssignRoom(0x00A, "estate").ok());
  EXPECT_TRUE(wp.dirty());
  auto reassigned = wp.FindRoomAssignment(0x00A);
  ASSERT_TRUE(reassigned.has_value());
  EXPECT_EQ(reassigned->group_or_style, "estate");
  EXPECT_EQ(reassigned->profile_id, 2);

  const auto serialized = nlohmann::json::parse(wp.Serialize());
  EXPECT_EQ(serialized["_doc"], "Custom profiles doc");
  EXPECT_EQ(serialized["groups"][1]["rooms"][1], "00A");

  // Also test "styles" schema preserving arbitrary donor keys.
  const std::string styles_json = R"({
    "schema_version": 1,
    "description": "Generic styles",
    "styles": [
      {"name": "citadel", "notes": "Purple walls", "donor": {"custom_key": 42}, "rooms": ["0x00C"], "more_rooms": ["0x07B"]},
      {"name": "volcanic", "notes": "Copper walls", "rooms": ["0x002"]}
    ]
  })";
  auto st_or = DungeonStyleManifest::Parse(styles_json);
  ASSERT_TRUE(st_or.ok()) << st_or.status();
  auto st = std::move(*st_or);
  EXPECT_EQ(st.kind(), DungeonStyleManifest::Kind::kRoomStyles);
  ASSERT_TRUE(st.FindRoomAssignment(0x07B).has_value());
  EXPECT_EQ(st.FindRoomAssignment(0x07B)->group_or_style, "citadel");

  ASSERT_TRUE(st.AssignRoom(0x07B, "volcanic").ok());
  const auto st_json = nlohmann::json::parse(st.Serialize());
  EXPECT_EQ(st_json["styles"][0]["donor"]["custom_key"], 42);
  EXPECT_TRUE(st_json["styles"][0]["more_rooms"].empty());
  EXPECT_EQ(st_json["styles"][1]["rooms"][1], "0x07B");

  // Test atomic SaveToFile + DiscoverForProject.
  static std::atomic<int> seq{0};
  const auto tmp_dir =
      std::filesystem::temp_directory_path() /
      ("yaze-style-manifest-test-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()) +
       "-" + std::to_string(seq++));
  const auto manifest_path =
      tmp_dir / "Dungeons" / "Data" / "wall_profiles" / "wall_profiles.json";
  ASSERT_TRUE(wp.SaveToFile(manifest_path).ok());

  const auto discovered = DungeonStyleManifest::DiscoverForProject(tmp_dir);
  ASSERT_EQ(discovered.size(), 1u);
  EXPECT_EQ(discovered.front(), manifest_path);

  auto reloaded = DungeonStyleManifest::LoadFromFile(manifest_path);
  ASSERT_TRUE(reloaded.ok());
  ASSERT_TRUE(reloaded->FindRoomAssignment(0x00A).has_value());
  EXPECT_EQ(reloaded->FindRoomAssignment(0x00A)->group_or_style, "estate");

  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
}

TEST(DungeonRoomDiagnosticsTest,
     WallKitPreviewOverrideAuditionsWithoutRomEdit) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(BuildSyntheticWallKitRomTwoProfiles()).ok());

  auto meta_or = LoadWallKitMetadata(rom);
  ASSERT_TRUE(meta_or.ok());
  ASSERT_TRUE(meta_or->has_value());

  // Direct ResolveProfile resolves profile 2 even for a room bound to profile 1.
  auto p2 = (*meta_or)->ResolveProfile(rom, 2, 0x05);
  ASSERT_TRUE(p2.ok());
  ASSERT_TRUE(p2->has_value());
  EXPECT_EQ((*p2)->profile_id, 2);
  EXPECT_EQ((*p2)->blockset, 0x1A);
  ASSERT_TRUE((*p2)->class_words.contains(0x001));
  EXPECT_EQ((*p2)->class_words.at(0x001), (std::vector<uint16_t>{0x2222}));

  // Room preview mode toggles Auto -> Disabled (Vanilla) -> ForcedProfile.
  Room room(0x00C, &rom);
  room.SetBlockset(0x05);
  EXPECT_EQ(room.EffectiveBlockset(), 0x19);

  room.SetWallKitPreviewMode(Room::WallKitPreviewMode::kDisabled);
  EXPECT_EQ(room.EffectiveBlockset(), 0x05);
  EXPECT_EQ(room.blockset(), 0x05);

  room.SetWallKitPreviewMode(Room::WallKitPreviewMode::kForcedProfile, 2);
  EXPECT_EQ(room.EffectiveBlockset(), 0x1A);
  EXPECT_EQ(room.blockset(), 0x05);  // Header byte untouched!

  // Custom in-memory profile preview overrides blockset/words without ROM edit.
  CompiledWallProfile custom = **p2;
  custom.blockset = 0x18;
  custom.class_words[0x001] = {0x3333};
  room.SetCustomWallProfilePreview(custom);
  EXPECT_EQ(room.wall_kit_preview_mode(),
            Room::WallKitPreviewMode::kCustomProfile);
  EXPECT_EQ(room.EffectiveBlockset(), 0x18);
  EXPECT_EQ(room.blockset(), 0x05);
}

TEST(DungeonRoomDiagnosticsTest,
     WallWordsFileManipulatesSwapsAndMirrorsPatterns) {
  const std::string words_json = R"({
    "profile": "test_kit",
    "note": "Preserve me",
    "classes": {
      "061": ["$14C4","$14C5","$14C6","$14C7","$14D4","$14D5","$14D6","$14D7"],
      "062": ["$1400","$1400","$1400","$1400","$1400","$1400","$1400","$1400"],
      "100": ["$1580","$1590","$15A0","$1584","$1581","$1591","$15A1","$1585",
              "$1582","$1592","$15A2","$1586","$1583","$1593","$15A3","$1587"],
      "101": ["$0001","$0001","$0001","$0001","$0001","$0001","$0001","$0001",
              "$0001","$0001","$0001","$0001","$0001","$0001","$0001","$0001"],
      "102": ["$0002","$0002","$0002","$0002","$0002","$0002","$0002","$0002",
              "$0002","$0002","$0002","$0002","$0002","$0002","$0002","$0002"],
      "103": ["$0003","$0003","$0003","$0003","$0003","$0003","$0003","$0003",
              "$0003","$0003","$0003","$0003","$0003","$0003","$0003","$0003"],
      "104": ["$1588","$1598","$15A8","$158C","$1589","$1599","$15A9","$158D",
              "$158A","$159A","$15AA","$158E","$158B","$159B","$15AB","$158F"],
      "105": ["$0005","$0005","$0005","$0005","$0005","$0005","$0005","$0005",
              "$0005","$0005","$0005","$0005","$0005","$0005","$0005","$0005"],
      "106": ["$0006","$0006","$0006","$0006","$0006","$0006","$0006","$0006",
              "$0006","$0006","$0006","$0006","$0006","$0006","$0006","$0006"],
      "107": ["$0007","$0007","$0007","$0007","$0007","$0007","$0007","$0007",
              "$0007","$0007","$0007","$0007","$0007","$0007","$0007","$0007"],
      "009": ["$14E4","$14E5","$14E6","$14E7","$0CF4"]
    }
  })";

  auto parsed_or = DungeonWallWordsFile::Parse(words_json);
  ASSERT_TRUE(parsed_or.ok()) << parsed_or.status();
  auto wf = std::move(*parsed_or);
  EXPECT_EQ(wf.profile_name(), "test_kit");
  EXPECT_EQ(wf.note(), "Preserve me");

  // Derive flipped corner quads from NW ($100 and $104).
  ASSERT_TRUE(wf.DeriveCornerQuadFromNw(0x100).ok());
  ASSERT_TRUE(wf.DeriveCornerQuadFromNw(0x104).ok());
  EXPECT_EQ(wf.FindClass(0x101)->at(0), static_cast<uint16_t>(0x1584 ^ 0x8000));
  EXPECT_EQ(wf.FindClass(0x102)->at(0), static_cast<uint16_t>(0x1583 ^ 0x4000));
  EXPECT_EQ(wf.FindClass(0x103)->at(0), static_cast<uint16_t>(0x1587 ^ 0xC000));

  // Swap Outer ($100-$103) <-> Inner ($104-$107).
  ASSERT_TRUE(wf.SwapOuterAndInnerCorners(/*lower_tier=*/false).ok());
  EXPECT_EQ(wf.FindClass(0x100)->at(0), 0x1588);
  EXPECT_EQ(wf.FindClass(0x104)->at(0), 0x1580);

  // Derive East ($062) from West ($061) and 4 Diags from NW ($009).
  ASSERT_TRUE(wf.DeriveEastFromWest(0x061).ok());
  EXPECT_EQ(wf.FindClass(0x062)->at(0), static_cast<uint16_t>(0x14C7 ^ 0x4000));
  ASSERT_TRUE(wf.DeriveDiagQuadFromNw(0x009).ok());
  EXPECT_EQ(wf.FindClass(0x00A)->at(0), static_cast<uint16_t>(0x0CF4 ^ 0x8000));
  EXPECT_EQ(wf.FindClass(0x00B)->at(0), static_cast<uint16_t>(0x14E4 ^ 0x4000));
  EXPECT_EQ(wf.FindClass(0x00C)->at(0), static_cast<uint16_t>(0x0CF4 ^ 0xC000));

  // Round-trip serialization preserves unknown metadata and edited words.
  const auto out = nlohmann::json::parse(wf.Serialize());
  EXPECT_EQ(out["note"], "Preserve me");
  EXPECT_EQ(out["classes"]["100"][0], "$1588");
}

TEST(DungeonRoomDiagnosticsTest, StyleManifestAddProfileRegistersAndAssigns) {
  const std::string wall_profiles_json = R"({
    "profiles": [{"id": 1, "name": "base", "words": "base.words.json"}],
    "groups": [{"name": "d1", "kind": "dungeon", "profile": "base", "rooms": ["009"]}]
  })";
  auto wp_or = DungeonStyleManifest::Parse(wall_profiles_json);
  ASSERT_TRUE(wp_or.ok());
  auto wp = std::move(*wp_or);
  auto id_or =
      wp.AddProfile("goron_mines_timber", "goron_mines_timber.words.json",
                    "goron_mines_timber", 0x099);
  ASSERT_TRUE(id_or.ok()) << id_or.status();
  EXPECT_EQ(*id_or, 2);
  EXPECT_EQ(wp.ProfileNameForId(2), "goron_mines_timber");
  auto assigned = wp.FindRoomAssignment(0x099);
  ASSERT_TRUE(assigned.has_value());
  EXPECT_EQ(assigned->profile_id, 2);
  EXPECT_EQ(assigned->group_or_style, "goron_mines_timber");
}

}  // namespace
}  // namespace yaze::zelda3
