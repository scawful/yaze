#include "zelda3/dungeon/dungeon_room_diagnostics.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/dungeon_wall_profile.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"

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

TEST(DungeonRoomDiagnosticsTest, AuditRoomPitsClassifiesAllCases) {
  std::vector<uint8_t> rom_bytes(0x80000, 0);
  // Configure RoomsWithPitDamage table at SNES $00:990C (PC 0x0190C) with 2 entries.
  rom_bytes[kPitCount] = 0x02;  // 2 entries: offsets 0 and 2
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
}

}  // namespace
}  // namespace yaze::zelda3
