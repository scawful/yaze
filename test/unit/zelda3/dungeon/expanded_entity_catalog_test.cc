#include "zelda3/dungeon/expanded_entity_catalog.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/gfx/render/background_buffer.h"
#include "app/gfx/types/snes_palette.h"
#include "core/hack_manifest.h"
#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "unique_temp_path.h"
#include "zelda3/dungeon/dimension_service.h"
#include "zelda3/dungeon/door_surround_policy.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_state.h"
#include "zelda3/dungeon/expanded_pattern_document.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::zelda3 {
namespace {

void WriteWord(std::vector<uint8_t>& buf, size_t offset, uint16_t value) {
  buf[offset] = static_cast<uint8_t>(value & 0xFF);
  buf[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
}

void WriteLong24(std::vector<uint8_t>& buf, size_t offset, uint32_t value) {
  buf[offset] = static_cast<uint8_t>(value & 0xFF);
  buf[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
  buf[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
}

void WriteBytes(std::vector<uint8_t>& buf, size_t offset,
                const std::vector<uint8_t>& bytes) {
  std::copy(bytes.begin(), bytes.end(), buf.begin() + offset);
}

// 14-byte CartStop payload from RFC §4.2:
// (0,0)=$14DF, (1,0)=$14EB / (0,1)=$14F5, (1,1)=$14FB.
std::vector<uint8_t> CartStopBytecode() {
  return {0x02, 0x80, 0xDF, 0x14, 0xEB, 0x14, 0x02,
          0x80, 0xF5, 0x14, 0xFB, 0x14, 0x00, 0x00};
}

// 4x4 portal bytecode: 4 rows x 4 cols of tile 0x020 + col + row*16.
std::vector<uint8_t> Portal4x4Bytecode() {
  std::vector<uint8_t> out;
  for (int row = 0; row < 4; ++row) {
    out.push_back(0x04);
    out.push_back(0x80);
    for (int col = 0; col < 4; ++col) {
      const uint16_t word = static_cast<uint16_t>(0x1020 + row * 16 + col);
      out.push_back(static_cast<uint8_t>(word & 0xFF));
      out.push_back(static_cast<uint8_t>(word >> 8));
    }
  }
  out.push_back(0x00);
  out.push_back(0x00);
  return out;
}

void InitializeTestBg(gfx::BackgroundBuffer& bg) {
  bg.EnsureBitmapInitialized();
  bg.bitmap().Fill(255);
  bg.ClearPriorityBuffer();
  bg.ClearCoverageBuffer();
}

std::vector<uint8_t> MakeOpaqueTestGfx() {
  return std::vector<uint8_t>(0x10000, 0x05);
}

// Build a 4 MiB synthetic LoROM carrying valid OOSO ($73:9000) and OOSD
// ($73:D000) tables matching EXPANDED_OBJECTS_AND_DOORS_RFC.md.
std::vector<uint8_t> BuildSyntheticOosoOosdRom() {
  std::vector<uint8_t> rom(0x400000, 0);

  // Payloads in Bank $73:
  // $73:9200 -> CartStop bytecode
  const uint32_t kCartStopBcSnes = 0x739200;
  WriteBytes(rom, SnesToPc(kCartStopBcSnes), CartStopBytecode());

  // $73:9220 -> CartStop 6-entry variant table [dl bytecode, db flip_mask]
  const uint32_t kCartStopVariantsSnes = 0x739220;
  const uint32_t v_pc = SnesToPc(kCartStopVariantsSnes);
  const std::array<uint8_t, 6> variant_flips = {
      0x00,                // 0: north (upright)
      kExpandedFlagVFlip,  // 1: south (V-flip)
      0x00,                // 2: west
      kExpandedFlagHFlip,  // 3: east (H-flip)
      0x00,                // 4: auto
      0x00,                // 5: bumper_solid
  };
  for (size_t i = 0; i < variant_flips.size(); ++i) {
    WriteLong24(rom, v_pc + i * 4, kCartStopBcSnes);
    rom[v_pc + i * 4 + 3] = variant_flips[i];
  }

  // $73:9260 -> Portal 4x4 bytecode, $73:9290 -> 4x4 PatternGrid ($27 rim, $64 core)
  const uint32_t kPortalBcSnes = 0x739260;
  const uint32_t kPortalGridSnes = 0x739290;
  WriteBytes(rom, SnesToPc(kPortalBcSnes), Portal4x4Bytecode());
  const uint32_t grid_pc = SnesToPc(kPortalGridSnes);
  rom[grid_pc + 0] = 4;
  rom[grid_pc + 1] = 4;
  const std::array<uint8_t, 16> portal_grid = {
      0x27, 0x27, 0x27, 0x27, 0x27, 0x64, 0x64, 0x27,
      0x27, 0x64, 0x64, 0x27, 0xFF, 0x27, 0x27, 0xFF,
  };
  std::copy(portal_grid.begin(), portal_grid.end(), rom.begin() + grid_pc + 2);

  // $73:9000 -> OosoHeader (16B) + 3 entries at $73:9010
  const uint32_t ooso_pc = SnesToPc(0x739000);
  rom[ooso_pc + 0] = 'O';
  rom[ooso_pc + 1] = 'O';
  rom[ooso_pc + 2] = 'S';
  rom[ooso_pc + 3] = 'O';
  WriteWord(rom, ooso_pc + 4, 1);        // version = 1
  WriteWord(rom, ooso_pc + 6, 3);        // entry_count = 3 (0, 1, 2)
  WriteWord(rom, ooso_pc + 8, 16);       // entry_stride = 16
  WriteWord(rom, ooso_pc + 10, 0x0001);  // flags
  WriteLong24(rom, ooso_pc + 12, 0x739010);

  // Entry 1: CartStop
  const uint32_t e1 = SnesToPc(0x739010) + 16;
  rom[e1 + 0] = static_cast<uint8_t>(ExpandedObjectDrawKind::kOrientedVariants);
  rom[e1 + 1] = kExpandedEntryFlagAllowHvFlip;
  rom[e1 + 2] = 2;
  rom[e1 + 3] = 2;
  rom[e1 + 4] =
      static_cast<uint8_t>(ExpandedObjectCollisionKind::kAutoCartStop);
  rom[e1 + 5] = 0xB7;
  rom[e1 + 6] = 6;
  rom[e1 + 7] = 0;
  WriteLong24(rom, e1 + 8, kCartStopVariantsSnes);
  WriteLong24(rom, e1 + 11, 0);
  WriteWord(rom, e1 + 14, 0xFFFF);

  // Entry 2: Minish Portal (4x4 BytecodeTilemap + collision_kind=5 PatternGrid)
  const uint32_t e2 = SnesToPc(0x739010) + 32;
  rom[e2 + 0] = static_cast<uint8_t>(ExpandedObjectDrawKind::kBytecodeTilemap);
  rom[e2 + 1] = kExpandedEntryFlagAllowHvFlip;
  rom[e2 + 2] = 4;
  rom[e2 + 3] = 4;
  rom[e2 + 4] = static_cast<uint8_t>(ExpandedObjectCollisionKind::kPatternGrid);
  rom[e2 + 5] = 0;
  rom[e2 + 6] = 1;
  rom[e2 + 7] = 0;
  WriteLong24(rom, e2 + 8, kPortalBcSnes);
  WriteLong24(rom, e2 + 11, kPortalGridSnes);
  WriteWord(rom, e2 + 14, 0xFFFF);

  // $73:D000 -> OosdHeader (16B) + 2 entries at $73:D010..$73:D050
  const uint32_t oosd_pc = SnesToPc(0x73D000);
  rom[oosd_pc + 0] = 'O';
  rom[oosd_pc + 1] = 'O';
  rom[oosd_pc + 2] = 'S';
  rom[oosd_pc + 3] = 'D';
  WriteWord(rom, oosd_pc + 4, 1);   // version = 1
  WriteWord(rom, oosd_pc + 6, 2);   // entry_count = 2 (0x80, 0x81)
  WriteWord(rom, oosd_pc + 8, 32);  // entry_stride = 32
  WriteWord(rom, oosd_pc + 10, 1);  // flags
  WriteLong24(rom, oosd_pc + 12, 0x5E8400);

  // 12-word North closed & open tilemaps in Bank $73 ($73:D200, $73:D220)
  const uint16_t kClosedOffN = 0xD200;
  const uint16_t kOpenOffN = 0xD220;
  for (int i = 0; i < 12; ++i) {
    WriteWord(rom, SnesToPc(0x730000u | kClosedOffN) + i * 2,
              static_cast<uint16_t>(0x0500 + i));
    WriteWord(rom, SnesToPc(0x730000u | kOpenOffN) + i * 2,
              static_cast<uint16_t>(0x0600 + i));
  }

  // Door 0 (0x80): custom North closed & open tilemaps, MinecartPortal flag
  const uint32_t d0 = oosd_pc + 16;
  rom[d0 + 0] = static_cast<uint8_t>(DoorType::NormalDoor);
  rom[d0 + 1] = kExpandedDoorFlagMinecartPortal | kExpandedDoorFlagCustomGfx;
  rom[d0 + 2] = 0xFE;
  rom[d0 + 3] = 0xFE;
  rom[d0 + 4] = static_cast<uint8_t>(ExpandedDoorOpenConditionKind::kVanilla);
  WriteWord(rom, d0 + 8, kClosedOffN);
  WriteWord(rom, d0 + 16, kOpenOffN);

  // Door 1 (0x81): delegates to FancyDungeonExit when gfx_off == 0
  const uint32_t d1 = oosd_pc + 16 + 32;
  rom[d1 + 0] = static_cast<uint8_t>(DoorType::FancyDungeonExit);
  rom[d1 + 1] = kExpandedDoorFlagPersistent068C;
  rom[d1 + 2] = 0x01;
  rom[d1 + 3] = 0xFE;
  rom[d1 + 4] =
      static_cast<uint8_t>(ExpandedDoorOpenConditionKind::kSramByteGte);
  rom[d1 + 5] = 1;
  WriteWord(rom, d1 + 6, 0xF3D6);

  return rom;
}

class FakeDoorDungeonState : public DungeonState {
 public:
  bool open = false;
  bool IsChestOpen(int, int) const override { return false; }
  bool IsBigChestOpen() const override { return false; }
  bool IsDoorOpen(int, int) const override { return open; }
  bool IsDoorSwitchActive(int) const override { return false; }
  bool IsWaterFaceActive(int) const override { return false; }
  bool IsDamFloodgateOpen(int) const override { return false; }
  bool IsWallMoved(int) const override { return false; }
  bool IsFloorBombable(int) const override { return false; }
  bool IsRupeeFloorCleared(int) const override { return false; }
  bool IsCrystalSwitchBlue() const override { return true; }
};

void InstallDoorSurroundV2(
    std::vector<uint8_t>& rom, uint32_t policy_snes = 0x5E8400,
    const std::vector<uint16_t>& enabled_rooms = {0x09E},
    const std::vector<std::pair<uint16_t, uint16_t>>& exceptions = {}) {
  const std::array<uint8_t, 7> hook{0x22, 0x00, 0x84, 0x5E, 0xEA, 0xEA, 0xEA};
  std::copy(hook.begin(), hook.end(), rom.begin() + 0x890D);
  const std::array<uint8_t, 4> bridge{0x20, 0x16, 0x89, 0x6B};
  std::copy(bridge.begin(), bridge.end(), rom.begin() + 0xB558);
  WriteLong24(rom, 0xB55C, policy_snes);
  rom[0xB55F] = 0x02;

  const size_t pc = SnesToPc(policy_snes);
  rom[pc + 0] = 'D';
  rom[pc + 1] = 'S';
  rom[pc + 2] = 'R';
  rom[pc + 3] = '2';
  constexpr uint16_t kV2RoomCount = 0x0110;
  WriteWord(rom, pc + 4, kV2RoomCount);
  for (uint16_t room : enabled_rooms) {
    rom[pc + 6 + room] = 1;
  }
  const size_t count_off = pc + 6 + kV2RoomCount;
  WriteWord(rom, count_off, static_cast<uint16_t>(exceptions.size()));
  size_t entry_off = count_off + 2;
  for (const auto& [r, f] : exceptions) {
    WriteWord(rom, entry_off, r);
    WriteWord(rom, entry_off + 2, f);
    entry_off += 4;
  }
  WriteWord(rom, entry_off, 0xFFFF);
  WriteWord(rom, entry_off + 2, 0xFFFF);
}

TEST(DoorSurroundPolicyV2Test, DecodesBank5EV2TableAndHandlesShutters) {
  std::vector<uint8_t> rom(0x400000, 0);
  InstallDoorSurroundV2(rom, 0x5E8400, {0x00A, 0x0CC, 0x10F}, {{0x0CC, 0x80}});

  const auto policy = DoorSurroundPolicy::Decode(rom);
  ASSERT_TRUE(policy.has_value());
  EXPECT_EQ(policy->version(), 2);
  EXPECT_EQ(policy->enabled_room_count(), 0x0110u);

  EXPECT_TRUE(
      policy->Applies(0x00A, DoorType::NormalDoor, DoorDirection::North, 2));
  EXPECT_TRUE(policy->Applies(0x0CC, DoorType::BottomSidedShutter,
                              DoorDirection::South, 1));
  EXPECT_TRUE(policy->Applies(0x10F, DoorType::TopSidedShutter,
                              DoorDirection::West, 3));
  // Excluded (room=0x0CC, face=0x80 -> pos=8, dir=North)
  EXPECT_FALSE(
      policy->Applies(0x0CC, DoorType::SmallKeyDoor, DoorDirection::North, 8));
  // Out-of-range for v2 table ($0110) or disabled room
  EXPECT_FALSE(
      policy->Applies(0x110, DoorType::NormalDoor, DoorDirection::North, 0));
  EXPECT_FALSE(
      policy->Applies(0x00B, DoorType::NormalDoor, DoorDirection::North, 0));

  // Wrong bank rejected for version 2
  std::vector<uint8_t> bad_bank = rom;
  WriteLong24(bad_bank, 0xB55C, 0x2C8400);
  EXPECT_FALSE(DoorSurroundPolicy::Decode(bad_bank).has_value());

  // Wrong magic rejected
  std::vector<uint8_t> bad_magic = rom;
  bad_magic[SnesToPc(0x5E8400) + 3] = '1';
  EXPECT_FALSE(DoorSurroundPolicy::Decode(bad_magic).has_value());

  // Out-of-range exception room (>= $0110) rejected
  std::vector<uint8_t> bad_exc(0x400000, 0);
  InstallDoorSurroundV2(bad_exc, 0x5E8400, {0x00A}, {{0x0110, 0x00}});
  EXPECT_FALSE(DoorSurroundPolicy::Decode(bad_exc).has_value());
}

TEST(DoorSurroundPolicyV2Test, RetainsV1SupportAndShutterGatingDifference) {
  std::vector<uint8_t> rom(0x400000, 0);
  const std::array<uint8_t, 7> hook{0x22, 0x00, 0xC0, 0x2C, 0xEA, 0xEA, 0xEA};
  std::copy(hook.begin(), hook.end(), rom.begin() + 0x890D);
  const std::array<uint8_t, 8> bridge{0x20, 0x16, 0x89, 0x6B,
                                      0x00, 0xF0, 0x2C, 0x01};
  std::copy(bridge.begin(), bridge.end(), rom.begin() + 0xB558);
  const uint32_t pc = SnesToPc(0x2CF000);
  rom[pc] = 'D';
  rom[pc + 1] = 'S';
  rom[pc + 2] = 'R';
  rom[pc + 3] = '1';
  WriteWord(rom, pc + 4, 296);
  rom[pc + 6 + 0x120] = 1;
  WriteWord(rom, pc + 302, 0);
  WriteWord(rom, pc + 304, 0xFFFF);
  WriteWord(rom, pc + 306, 0xFFFF);

  const auto policy = DoorSurroundPolicy::Decode(rom);
  ASSERT_TRUE(policy.has_value());
  EXPECT_EQ(policy->version(), 1);
  EXPECT_EQ(policy->enabled_room_count(), 296u);
  EXPECT_TRUE(
      policy->Applies(0x120, DoorType::SmallKeyDoor, DoorDirection::North, 0));
  EXPECT_FALSE(policy->Applies(0x120, DoorType::BottomSidedShutter,
                               DoorDirection::North, 0));
}

TEST(HackManifestExpandedEntitiesTest, ParsesExpandedObjectsAndDoorsSections) {
  const std::string valid_sha(64, 'a');
  const std::string door_sha(64, 'b');
  const std::string json = absl::StrFormat(
      R"({
        "manifest_version": 2,
        "hack_name": "Test Hack",
        "expanded_objects": {
          "schema_version": 1,
          "header_magic": "OOSO",
          "header_snes": "$73:9000",
          "opcode": "0xF7",
          "catalog_path": "Data/dungeons/expanded_objects.json",
          "catalog_sha256": "%s"
        },
        "expanded_doors": {
          "schema_version": 1,
          "header_magic": "OOSD",
          "header_snes": "0x73D000",
          "catalog_path": "Data/dungeons/expanded_doors.json",
          "catalog_sha256": "%s"
        }
      })",
      valid_sha, door_sha);

  core::HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(json).ok());
  ASSERT_TRUE(manifest.expanded_objects().has_value());
  ASSERT_TRUE(manifest.expanded_doors().has_value());

  EXPECT_EQ(manifest.expanded_objects()->header_magic, "OOSO");
  EXPECT_EQ(manifest.expanded_objects()->header_snes, 0x739000u);
  EXPECT_EQ(manifest.expanded_objects()->header_pc, SnesToPc(0x739000u));
  EXPECT_TRUE(manifest.expanded_objects()->has_opcode);
  EXPECT_EQ(manifest.expanded_objects()->opcode, 0xF7u);
  EXPECT_EQ(manifest.expanded_objects()->catalog_path,
            "Data/dungeons/expanded_objects.json");
  EXPECT_EQ(manifest.expanded_objects()->catalog_sha256, valid_sha);

  EXPECT_EQ(manifest.expanded_doors()->header_magic, "OOSD");
  EXPECT_EQ(manifest.expanded_doors()->header_snes, 0x73D000u);
  EXPECT_FALSE(manifest.expanded_doors()->has_opcode);
  EXPECT_EQ(manifest.expanded_doors()->catalog_sha256, door_sha);

  // Absent sections leave std::nullopt
  core::HackManifest empty_manifest;
  ASSERT_TRUE(empty_manifest.LoadFromString(R"({"manifest_version": 2})").ok());
  EXPECT_FALSE(empty_manifest.expanded_objects().has_value());
  EXPECT_FALSE(empty_manifest.expanded_doors().has_value());

  // Wrong opcode rejected
  core::HackManifest bad_op;
  EXPECT_FALSE(bad_op
                   .LoadFromString(absl::StrFormat(R"({
                     "manifest_version": 2,
                     "expanded_objects": {
                       "schema_version": 1,
                       "header_magic": "OOSO",
                       "header_snes": "0x739000",
                       "opcode": "0x32",
                       "catalog_path": "Data/dungeons/expanded_objects.json",
                       "catalog_sha256": "%s"
                     }
                   })",
                                                   valid_sha))
                   .ok());

  // Traversal catalog_path rejected
  core::HackManifest bad_path;
  EXPECT_FALSE(bad_path
                   .LoadFromString(absl::StrFormat(R"({
                     "manifest_version": 2,
                     "expanded_doors": {
                       "schema_version": 1,
                       "header_magic": "OOSD",
                       "header_snes": "0x73D000",
                       "catalog_path": "../escape.json",
                       "catalog_sha256": "%s"
                     }
                   })",
                                                   door_sha))
                   .ok());
}

TEST(ExpandedObjectEncodingTest, FiveByteWireCodecAndSaveValidationRoundTrip) {
  const RoomObject expanded =
      RoomObject::MakeExpanded(/*expanded_id=*/0xABC, /*x=*/62, /*y=*/63,
                               /*param=*/0x0D, /*flags=*/0x0B, /*layer=*/2);
  EXPECT_TRUE(expanded.is_expanded_);
  EXPECT_EQ(expanded.id_, kExpandedObjectOpcode);
  EXPECT_EQ(expanded.expanded_id_, 0xABCu);
  EXPECT_EQ(expanded.size_, 0x0Du);
  EXPECT_EQ(expanded.expanded_flags_, 0x0Bu);
  EXPECT_TRUE(ValidateRoomObjectStreamEntryForSave(expanded).ok());

  const auto bytes = expanded.EncodeExpandedObjectToBytes();
  EXPECT_EQ(bytes.b3, kExpandedObjectOpcode);
  const RoomObject decoded = RoomObject::DecodeExpandedObjectFromBytes(
      bytes.b1, bytes.b2, bytes.b3, bytes.b4, bytes.b5, 2);
  EXPECT_TRUE(decoded.is_expanded_);
  EXPECT_EQ(decoded.expanded_id_, 0xABCu);
  EXPECT_EQ(decoded.x_, 62);
  EXPECT_EQ(decoded.y_, 63);
  EXPECT_EQ(decoded.size_, 0x0Du);
  EXPECT_EQ(decoded.expanded_flags_, 0x0Bu);
  EXPECT_EQ(decoded.GetLayerValue(), 2);

  // Save validation rejects invalid bounds/IDs without breaking vanilla 0xF7
  RoomObject x63 = RoomObject::MakeExpanded(0x001, 63, 10, 0, 0, 0);
  EXPECT_FALSE(ValidateRoomObjectStreamEntryForSave(x63).ok());

  RoomObject id0 = RoomObject::MakeExpanded(0x000, 10, 10, 0, 0, 0);
  EXPECT_FALSE(ValidateRoomObjectStreamEntryForSave(id0).ok());

  RoomObject bad_flags = RoomObject::MakeExpanded(0x001, 10, 10, 0, 0, 0);
  bad_flags.expanded_flags_ = 0x10;
  EXPECT_FALSE(ValidateRoomObjectStreamEntryForSave(bad_flags).ok());

  RoomObject vanilla_f7(0x0F7, 10, 20, 5, 0);
  EXPECT_FALSE(vanilla_f7.is_expanded_);
  EXPECT_TRUE(ValidateRoomObjectStreamEntryForSave(vanilla_f7).ok());
}

TEST(ExpandedObjectEncodingTest, RoomStreamRoundTripsMixedVanillaAndExpanded) {
  std::vector<uint8_t> stream;
  // List 0: vanilla Type 1 (0x032), expanded $F7 (0x001 CartStop), vanilla Type 2 (0x100)
  {
    const auto b = RoomObject(0x032, 4, 5, 2, 0).EncodeObjectToBytes();
    stream.insert(stream.end(), {b.b1, b.b2, b.b3});
  }
  {
    const auto b =
        RoomObject::MakeExpanded(0x001, 16, 24, 3, kExpandedFlagHFlip, 0)
            .EncodeExpandedObjectToBytes();
    stream.insert(stream.end(), {b.b1, b.b2, b.b3, b.b4, b.b5});
  }
  {
    const auto b = RoomObject(0x100, 20, 30, 0, 0).EncodeObjectToBytes();
    stream.insert(stream.end(), {b.b1, b.b2, b.b3});
  }
  stream.insert(stream.end(), {0xFF, 0xFF});

  // List 1 (BG2): expanded $F7 (0x234 PatternGrid portal)
  {
    const auto b =
        RoomObject::MakeExpanded(0x234, 8, 12, 0, kExpandedFlagBothBgs, 1)
            .EncodeExpandedObjectToBytes();
    stream.insert(stream.end(), {b.b1, b.b2, b.b3, b.b4, b.b5});
  }
  stream.insert(stream.end(), {0xFF, 0xFF});

  // List 2 (BG1 overlay): Type 3 (0xF80) + Door marker + expanded door 0x80
  {
    const auto b = RoomObject(0xF80, 10, 10, 0, 2).EncodeObjectToBytes();
    stream.insert(stream.end(), {b.b1, b.b2, b.b3});
  }
  stream.insert(stream.end(), {0xF0, 0xFF});
  stream.insert(stream.end(), {0x20, 0x80});  // pos=2, North, type=0x80
  stream.insert(stream.end(), {0xFF, 0xFF});

  Room room;
  room.ParseObjectsFromBytes(stream.data(), static_cast<int>(stream.size()), 0);
  ASSERT_EQ(room.GetTileObjects().size(), 5u);
  EXPECT_FALSE(room.GetTileObjects()[0].is_expanded_);
  EXPECT_EQ(room.GetTileObjects()[0].id_, 0x032);
  EXPECT_TRUE(room.GetTileObjects()[1].is_expanded_);
  EXPECT_EQ(room.GetTileObjects()[1].expanded_id_, 0x001);
  EXPECT_EQ(room.GetTileObjects()[1].size_, 3);
  EXPECT_EQ(room.GetTileObjects()[1].expanded_flags_, kExpandedFlagHFlip);
  EXPECT_EQ(room.GetTileObjects()[2].id_, 0x100);
  EXPECT_TRUE(room.GetTileObjects()[3].is_expanded_);
  EXPECT_EQ(room.GetTileObjects()[3].expanded_id_, 0x234);
  EXPECT_EQ(room.GetTileObjects()[3].GetLayerValue(), 1);
  EXPECT_EQ(room.GetTileObjects()[4].id_, 0xF80);

  ASSERT_EQ(room.GetDoors().size(), 1u);
  EXPECT_EQ(room.GetDoors()[0].type, static_cast<DoorType>(0x80));
  EXPECT_TRUE(IsExpandedDoorType(room.GetDoors()[0].type));

  const std::vector<uint8_t> reencoded = room.EncodeObjects();
  EXPECT_EQ(reencoded, stream);

  // Truncated 5-byte $F7 record stops safely without adding garbage
  std::vector<uint8_t> truncated = {0x10, 0x10, 0xF7, 0x01};
  Room trunc_room;
  trunc_room.ParseObjectsFromBytes(truncated.data(),
                                   static_cast<int>(truncated.size()), 0);
  EXPECT_TRUE(trunc_room.GetTileObjects().empty());

  // Room::ValidateObject enforces 5-byte $F7 invariants too
  EXPECT_TRUE(
      room.ValidateObject(RoomObject::MakeExpanded(0x001, 10, 10, 0, 0, 0)));
  EXPECT_FALSE(
      room.ValidateObject(RoomObject::MakeExpanded(0x001, 63, 10, 0, 0, 0)));
  EXPECT_FALSE(
      room.ValidateObject(RoomObject::MakeExpanded(0x000, 10, 10, 0, 0, 0)));

  // ResolveActiveDungeonPalette null guard when game_data_ is unset
  EXPECT_TRUE(room.ResolveActiveDungeonPalette().empty());
}

// A ROM without the OOSO table (an Oracle edit ROM before the ASM build) reads
// $F7 as vanilla three-byte object $F7 unless the room was given a non-empty
// expanded catalog (bound code folder), which makes $F7 the five-byte escape.
TEST(ExpandedObjectEncodingTest, OosoLessRomUsesCatalogToSelectF7Width) {
  Rom edit_rom;
  ASSERT_TRUE(edit_rom.LoadFromData(std::vector<uint8_t>(0x400000, 0)).ok());
  ASSERT_FALSE(RomHasExpandedObjectTable(edit_rom.vector()));
  const auto b = RoomObject::MakeExpanded(0x003, 8, 12, 0, 0, 0)
                     .EncodeExpandedObjectToBytes();
  ASSERT_EQ(b.b3, 0xF7);
  const std::vector<uint8_t> stream = {b.b1, b.b2, b.b3, b.b4, b.b5, 0xFF,
                                       0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

  Room vanilla(0, &edit_rom);
  vanilla.ParseObjectsFromBytes(stream.data(), static_cast<int>(stream.size()),
                                0);
  ASSERT_FALSE(vanilla.GetTileObjects().empty());
  EXPECT_FALSE(vanilla.GetTileObjects()[0].is_expanded_);
  EXPECT_EQ(vanilla.GetTileObjects()[0].id_, 0xF7);

  ExpandedEntityCatalog empty_catalog;
  Room still_vanilla(0, &edit_rom);
  still_vanilla.SetExpandedEntityCatalog(&empty_catalog);
  still_vanilla.ParseObjectsFromBytes(stream.data(),
                                      static_cast<int>(stream.size()), 0);
  ASSERT_FALSE(still_vanilla.GetTileObjects().empty());
  EXPECT_FALSE(still_vanilla.GetTileObjects()[0].is_expanded_);

  ExpandedEntityCatalog catalog;
  ASSERT_TRUE(
      catalog.LoadObjectsJsonFromString(R"({"objects":[{"id":"0x003"}]})")
          .ok());
  ASSERT_FALSE(catalog.objects().empty());
  Room bound(0, &edit_rom);
  bound.SetExpandedEntityCatalog(&catalog);
  bound.ParseObjectsFromBytes(stream.data(), static_cast<int>(stream.size()),
                              0);
  ASSERT_EQ(bound.GetTileObjects().size(), 1u);
  EXPECT_TRUE(bound.GetTileObjects()[0].is_expanded_);
  EXPECT_EQ(bound.GetTileObjects()[0].expanded_id_, 0x003);
}

TEST(ExpandedEntityCatalogTest, EditsPlacedVariantWordAndPreservesBytecode) {
  const auto folder = test::UniqueTempPath("expanded_pattern");
  const absl::Cleanup cleanup = [&] {
    std::filesystem::remove_all(folder);
  };
  std::filesystem::create_directories(folder / "Data/dungeons");
  std::ofstream(folder / "Data/dungeons/expanded_objects.json") << R"({
    "objects":[{"id":"0x001","param_schema":{"values":[{"value":1,"name":"south"}]},
    "assets":{"variants":{"south":{"file":"cart.bin"}}}}]})";
  const auto bytes = CartStopBytecode();
  std::ofstream(folder / "cart.bin", std::ios::binary)
      .write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(BuildSyntheticOosoOosdRom()).ok());
  auto doc =
      ExpandedPatternDocument::Open(rom, folder, 1, 1, kExpandedFlagHFlip);
  ASSERT_TRUE(doc.ok()) << doc.status();
  ASSERT_EQ(doc->grid.cells.size(), 4u);
  auto& cell = doc->grid.cells[0];
  EXPECT_EQ(cell.col, 1);
  EXPECT_EQ(cell.row, 1);
  EXPECT_EQ(cell.word, 0xD4DFu);
  cell.word = 0x8642;
  auto changes = doc->Changes();
  ASSERT_TRUE(changes.ok()) << changes.status();
  auto edited = bytes;
  edited[2] = 0x42;
  edited[3] = 0x46;
  EXPECT_EQ(changes->front().after, std::string(edited.begin(), edited.end()));

  auto overrides = doc->PreviewWordOverrides();
  ASSERT_TRUE(overrides.ok()) << overrides.status();
  ObjectDrawer drawer(&rom, 0);
  drawer.SetTilePatternWordOverrides(&*overrides);
  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512);
  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, true);
  const auto placed =
      RoomObject::MakeExpanded(1, 8, 12, 1, kExpandedFlagHFlip, 0);
  ASSERT_TRUE(drawer.DrawObject(placed, bg1, bg2, gfx::PaletteGroup{}).ok());
  ASSERT_EQ(trace.size(), 4u);
  EXPECT_EQ(trace[0].x_tile, 9);
  EXPECT_EQ(trace[0].y_tile, 13);
  EXPECT_EQ(trace[0].tile_id, 0x242);
  auto lock = core::AcquireSourceArtifactPublicationLock(
      {doc->asset_path, folder / "Data/dungeons/expanded_objects.json"});
  ASSERT_TRUE(lock.ok()) << lock.status();
  ASSERT_TRUE(core::PublishSourceArtifacts(
                  **lock, *changes,
                  core::ComputeSourceArtifactSha256(doc->asset_before))
                  .ok());
  const auto reopened =
      ExpandedPatternDocument::Open(rom, folder, 1, 1, kExpandedFlagHFlip);
  ASSERT_TRUE(reopened.ok()) << reopened.status();
  EXPECT_EQ(reopened->grid.cells[0].word, cell.word);
  EXPECT_FALSE(core::PublishSourceArtifacts(
                   **lock, *changes,
                   core::ComputeSourceArtifactSha256(doc->asset_before))
                   .ok());
}

TEST(ExpandedEntityCatalogTest, SourceOnlyEditRomPreviewsTheBoundAsset) {
  const auto folder = test::UniqueTempPath("expanded_source_only");
  const absl::Cleanup cleanup = [&] {
    std::filesystem::remove_all(folder);
  };
  std::filesystem::create_directories(folder / "Data/dungeons");
  std::ofstream(folder / "Data/dungeons/expanded_objects.json") << R"({
    "objects":[{"id":"0x003","draw_kind":"bytecode_tilemap",
      "width_tiles":2,"height_tiles":2,"entry_flags":17,
      "assets":{"default":"crest.bin"}}]})";
  auto bytes = CartStopBytecode();
  bytes[2] = 0;
  bytes[3] = 0;
  std::ofstream(folder / "crest.bin", std::ios::binary)
      .write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  Rom edit_rom;
  ASSERT_TRUE(edit_rom.LoadFromData(std::vector<uint8_t>(0x400000, 0)).ok());
  auto doc = ExpandedPatternDocument::Open(edit_rom, folder, 3, 0, 8);
  ASSERT_TRUE(doc.ok()) << doc.status();
  EXPECT_TRUE(doc->uses_project_catalog());
  auto& cell = doc->grid.cells.front();
  EXPECT_EQ(cell.pc_address, 0u);
  EXPECT_EQ(cell.word, 0u);
  cell.word = 0xAFF2;
  const auto catalog = doc->PreviewCatalog();
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  ASSERT_NE((*catalog)->FindObject(3), nullptr);
  EXPECT_EQ((*catalog)->FindObject(3)->entry_flags, 17);
  ObjectDrawer drawer(&edit_rom, 0x059);
  drawer.SetExpandedEntityCatalog(*catalog);
  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512);
  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, true);
  const auto object = RoomObject::MakeExpanded(3, 26, 3, 0, 8);
  ASSERT_TRUE(drawer.DrawObject(object, bg1, bg2, gfx::PaletteGroup{}).ok());
  ASSERT_EQ(trace.size(), 4u);
  EXPECT_EQ(trace[0].x_tile, 26);
  EXPECT_EQ(trace[0].y_tile, 3);
  EXPECT_EQ(trace[0].tile_id, 0x3F2);
  EXPECT_EQ(trace[0].flags, 0x1E);  // palette 3, priority, V flip
}

TEST(ExpandedEntityCatalogTest, DecodesOosoAndOosdFromRomWithBoundsChecks) {
  const auto rom_bytes = BuildSyntheticOosoOosdRom();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  ExpandedEntityCatalog catalog;
  ASSERT_TRUE(catalog.LoadFromRom(rom).ok());
  EXPECT_TRUE(catalog.has_objects_table());
  EXPECT_TRUE(catalog.has_doors_table());
  EXPECT_EQ(catalog.doors_surround_policy_snes(), 0x5E8400u);

  const ExpandedObjectDef* cart = catalog.FindObject(0x001);
  ASSERT_NE(cart, nullptr);
  EXPECT_EQ(cart->draw_kind, ExpandedObjectDrawKind::kOrientedVariants);
  EXPECT_EQ(cart->collision_kind, ExpandedObjectCollisionKind::kAutoCartStop);
  EXPECT_EQ(cart->collision_arg, 0xB7);
  EXPECT_EQ(cart->variants.size(), 6u);
  EXPECT_TRUE(cart->variants[1].v_flip);
  EXPECT_TRUE(cart->variants[3].h_flip);

  const ExpandedObjectDef* portal = catalog.FindObject(0x002);
  ASSERT_NE(portal, nullptr);
  EXPECT_EQ(portal->collision_kind, ExpandedObjectCollisionKind::kPatternGrid);
  ASSERT_TRUE(portal->pattern_grid.has_value());
  EXPECT_EQ(portal->pattern_grid->width_tiles, 4);
  EXPECT_EQ(portal->pattern_grid->height_tiles, 4);
  EXPECT_EQ(portal->pattern_grid->tiles[5], 0x64);
  EXPECT_EQ(portal->pattern_grid->tiles[12], 0xFF);

  const ExpandedDoorDef* door80 = catalog.FindDoor(0x80);
  ASSERT_NE(door80, nullptr);
  EXPECT_EQ(door80->base_behavior, DoorType::NormalDoor);
  EXPECT_TRUE(door80->has_closed_tile_words[0]);
  EXPECT_TRUE(door80->has_open_tile_words[0]);
  EXPECT_EQ(door80->closed_tile_words[0][0], 0x0500);
  EXPECT_EQ(door80->open_tile_words[0][11], 0x060B);

  // Strict bounds failure: OOSO variant_count = 0 or WRAM ptr
  std::vector<uint8_t> bad_ooso = rom_bytes;
  bad_ooso[SnesToPc(0x739010) + 16 + 6] = 0;  // variant_count = 0
  EXPECT_FALSE(catalog.LoadFromRomBytes(bad_ooso).ok());

  // Strict bounds failure: PatternGrid with zero aux_ptr
  std::vector<uint8_t> bad_grid = rom_bytes;
  WriteLong24(bad_grid, SnesToPc(0x739010) + 32 + 11, 0);
  EXPECT_FALSE(catalog.LoadFromRomBytes(bad_grid).ok());

  // Strict bounds failure: OOSD entry_count > 127
  std::vector<uint8_t> bad_oosd = rom_bytes;
  WriteWord(bad_oosd, SnesToPc(0x73D000) + 6, 128);
  EXPECT_FALSE(catalog.LoadFromRomBytes(bad_oosd).ok());

  // Strict bounds failure: OOSD gfx offset < $8000 (invalid LoROM bank window)
  std::vector<uint8_t> bad_door_off = rom_bytes;
  WriteWord(bad_door_off, SnesToPc(0x73D000) + 16 + 8, 0x1234);
  EXPECT_FALSE(catalog.LoadFromRomBytes(bad_door_off).ok());
}

TEST(ExpandedObjectDrawerTest, DrawsCartStopVariantsFlipBothBgsTraceAndBounds) {
  const auto rom_bytes = BuildSyntheticOosoOosdRom();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  ExpandedEntityCatalog catalog;
  ASSERT_TRUE(catalog.LoadFromRom(rom).ok());
  ExpandedEntityCatalog::ScopedActiveCatalog active(&catalog);

  auto gfx = MakeOpaqueTestGfx();
  ObjectDrawer drawer(&rom, 0x097, gfx.data());
  drawer.SetExpandedEntityCatalog(&catalog);

  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512);
  InitializeTestBg(bg1);
  InitializeTestBg(bg2);
  const gfx::PaletteGroup palette;

  // Param 0 (North / upright) at (10, 12)
  RoomObject north = RoomObject::MakeExpanded(0x001, 10, 12, /*param=*/0, 0, 0);
  north.SetRom(&rom);
  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/false);
  ASSERT_TRUE(drawer.DrawObject(north, bg1, bg2, palette).ok());
  EXPECT_EQ(bg1.GetTileAt(10, 12), 0x14DF);
  EXPECT_EQ(bg1.GetTileAt(11, 12), 0x14EB);
  EXPECT_EQ(bg1.GetTileAt(10, 13), 0x14F5);
  EXPECT_EQ(bg1.GetTileAt(11, 13), 0x14FB);
  ASSERT_EQ(trace.size(), 4u);
  EXPECT_TRUE(trace[0].is_expanded);
  EXPECT_EQ(trace[0].expanded_id, 0x001);

  // DimensionService + ObjectDrawer dimensions return 2x2 (16x16 px)
  const auto dims = DimensionService::Get().GetDimensions(north);
  EXPECT_EQ(dims.width_tiles, 2);
  EXPECT_EQ(dims.height_tiles, 2);
  EXPECT_EQ(drawer.CalculateObjectDimensions(north),
            (std::pair<int, int>{16, 16}));
  EXPECT_EQ(DimensionService::Get().GetHitTestBounds(north),
            (std::tuple<int, int, int, int>{10, 12, 2, 2}));
  EXPECT_EQ(DimensionService::Get().GetSelectionBoundsPixels(north),
            (std::tuple<int, int, int, int>{80, 96, 16, 16}));

  // Param 1 (South / V-flipped): $94F5 $94FB / $94DF $94EB
  InitializeTestBg(bg1);
  trace.clear();
  const RoomObject south =
      RoomObject::MakeExpanded(0x001, 14, 16, /*param=*/1, 0, 0);
  ASSERT_TRUE(drawer.DrawObject(south, bg1, bg2, palette).ok());
  EXPECT_EQ(bg1.GetTileAt(14, 16), 0x94F5);
  EXPECT_EQ(bg1.GetTileAt(15, 16), 0x94FB);
  EXPECT_EQ(bg1.GetTileAt(14, 17), 0x94DF);
  EXPECT_EQ(bg1.GetTileAt(15, 17), 0x94EB);

  // Param 3 (East / H-flipped): $54EB $54DF / $54FB $54F5
  InitializeTestBg(bg1);
  trace.clear();
  const RoomObject east =
      RoomObject::MakeExpanded(0x001, 18, 20, /*param=*/3, 0, 0);
  ASSERT_TRUE(drawer.DrawObject(east, bg1, bg2, palette).ok());
  EXPECT_EQ(bg1.GetTileAt(18, 20), 0x54EB);
  EXPECT_EQ(bg1.GetTileAt(19, 20), 0x54DF);
  EXPECT_EQ(bg1.GetTileAt(18, 21), 0x54FB);
  EXPECT_EQ(bg1.GetTileAt(19, 21), 0x54F5);

  // Instance H_FLIP + V_FLIP + BOTH_BGS on upright CartStop writes both layers
  InitializeTestBg(bg1);
  InitializeTestBg(bg2);
  trace.clear();
  const RoomObject both_hv = RoomObject::MakeExpanded(
      0x001, 22, 24, /*param=*/0,
      kExpandedFlagHFlip | kExpandedFlagVFlip | kExpandedFlagBothBgs, 0);
  ASSERT_TRUE(drawer.DrawObject(both_hv, bg1, bg2, palette).ok());
  EXPECT_EQ(bg1.GetTileAt(22, 24), 0xD4FB);
  EXPECT_EQ(bg2.GetTileAt(22, 24), 0xD4FB);
  EXPECT_EQ(trace.size(), 8u);

  // Unknown expanded ID returns error and draws placeholder on BG1
  InitializeTestBg(bg1);
  const RoomObject unknown = RoomObject::MakeExpanded(0x7FF, 4, 4, 0, 0, 0);
  EXPECT_FALSE(drawer.DrawObject(unknown, bg1, bg2, palette).ok());
  ASSERT_GT(bg1.bitmap().size(), static_cast<size_t>(4 * 8 * 512 + 4 * 8));
  EXPECT_EQ(bg1.bitmap().data()[4 * 8 * 512 + 4 * 8], 47);
}

TEST(ExpandedEntityCatalogTest,
     PatternGridResidentFingerprintsAndOosdComposition) {
  auto rom_bytes = BuildSyntheticOosoOosdRom();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  // Build deterministic 64 KiB room_gfx_buffer with distinct pixels in tile 0x0DF
  std::vector<uint8_t> gfx(0x10000, 0);
  const size_t ch = 0x0DF;
  const size_t tile_base = (ch / 16) * 1024 + (ch % 16) * 8;
  gfx[tile_base + 0] = 0x03;
  gfx[tile_base + 128 + 1] = 0x05;
  const auto planar =
      ExpandedEntityCatalog::EncodeLinear8bppTileToSnes4bpp(gfx, 0x0DF);
  const std::string expected_sha = core::ComputeSourceArtifactSha256(
      std::string_view(reinterpret_cast<const char*>(planar.data()), 32));

  // Verify VRAM 4bpp equivalence at offset $4000 + 0x0DF*32
  std::vector<uint8_t> vram(0x10000, 0);
  std::copy(planar.begin(), planar.end(), vram.begin() + 0x4000 + ch * 32);

  const std::string objects_json = absl::StrFormat(
      R"({
        "objects": [
          {
            "id": "0x001",
            "slug": "minecart.cart_stop",
            "display_name": "Cart Stop",
            "param_schema": {
              "kind": "enum",
              "values": [{"value": 0, "name": "north"}]
            },
            "resident_fingerprints": {
              "format": "oos.uw-resident-art.v1",
              "material": "d6_goron_faceted",
              "logical_artwork": "CartStop",
              "sha256_by_character": {"0DF": "%s"}
            }
          },
          {
            "id": "0x010",
            "slug": "minish.rock_portal",
            "display_name": "Minish Rock Portal",
            "draw_kind": "bytecode_tilemap",
            "width_tiles": 4,
            "height_tiles": 4,
            "param_schema": {"kind": "length"},
            "collision": {
              "kind": "pattern_grid",
              "footprint_tiles": [4, 4],
              "preserve_sentinel": "0xFF",
              "grid": [
                ["0x27", "0x27", "0x27", "0x27"],
                ["0x27", "0x64", "0x64", "0x27"],
                ["0x27", "0x64", "0x64", "0x27"],
                ["0xFF", "0x27", "0x27", "0xFF"]
              ]
            }
          }
        ]
      })",
      expected_sha);

  const std::string doors_json = R"({
    "doors": [
      {
        "door_type": "0x80",
        "slug": "minecart.portal_open",
        "display_name": "Minecart Portal",
        "composition": {
          "coordinate_unit": "tile8",
          "floor_word": "0xFFFF",
          "origin": [-1, 0],
          "size_tiles": [6, 4],
          "supported_faces": ["N", "S"],
          "inset_redraw_rect": {"origin": [0, 0], "size": [2, 2]},
          "intermediate_leaf": {"N": "EstateArt_Movingshutter_N"},
          "sampled_floor": {"N": [0, 2], "S": [0, -2]},
          "walkable_sill_independent": true
        }
      },
      {
        "door_type": "0x82",
        "slug": "estate.west_door",
        "base_behavior": "0x18",
        "composition": {
          "origin": [0, -1],
          "size_tiles": [4, 6],
          "supported_faces": ["W", "E"]
        }
      },
      {
        "door_type": "0x83",
        "slug": "estate.south_grand_exit",
        "base_behavior": "0x0A",
        "composition": {
          "origin": [-3, -2],
          "size_tiles": [10, 6],
          "supported_faces": ["S"]
        }
      }
    ]
  })";

  ExpandedEntityCatalog catalog;
  ASSERT_TRUE(catalog.LoadFromRom(rom).ok());
  ASSERT_TRUE(catalog.LoadObjectsJsonFromString(objects_json).ok());
  ASSERT_TRUE(catalog.LoadDoorsJsonFromString(doors_json).ok());

  // PatternGrid + resizability checks
  const ExpandedObjectDef* portal =
      catalog.FindObjectBySlug("minish.rock_portal");
  ASSERT_NE(portal, nullptr);
  EXPECT_EQ(portal->collision_kind, ExpandedObjectCollisionKind::kPatternGrid);
  ASSERT_TRUE(portal->pattern_grid.has_value());
  EXPECT_EQ(portal->pattern_grid->tiles[5], 0x64);
  EXPECT_EQ(portal->pattern_grid->tiles[15], 0xFF);
  EXPECT_TRUE(
      IsRoomObjectResizable(RoomObject::MakeExpanded(0x010, 8, 8), &catalog));
  EXPECT_FALSE(
      IsRoomObjectResizable(RoomObject::MakeExpanded(0x001, 8, 8), &catalog));

  // Resident fingerprint verification passes on matching VRAM and gfx buffer
  const auto* fp = catalog.FindObject(0x001)->ActiveResidentFingerprints();
  ASSERT_NE(fp, nullptr);
  EXPECT_TRUE(ExpandedEntityCatalog::VerifyResidentVram4bpp(*fp, vram).ok);
  EXPECT_TRUE(catalog.VerifyObjectResidentArt(0x001, gfx).ok());

  // Drawing CartStop succeeds when gfx matches
  ObjectDrawer drawer(&rom, 0x097, gfx.data());
  drawer.SetExpandedEntityCatalog(&catalog);
  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512);
  InitializeTestBg(bg1);
  InitializeTestBg(bg2);
  const gfx::PaletteGroup palette;
  const RoomObject cart = RoomObject::MakeExpanded(0x001, 6, 6, 0, 0, 0);
  ASSERT_TRUE(drawer.DrawObject(cart, bg1, bg2, palette).ok());
  EXPECT_EQ(bg1.GetTileAt(6, 6), 0x14DF);

  // Corrupting 1 pixel in 0x0DF produces explicit mismatch refusal + placeholder
  gfx[tile_base + 0] = 0x07;
  const absl::Status mismatch = catalog.VerifyObjectResidentArt(0x001, gfx);
  EXPECT_EQ(mismatch.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(mismatch.message().find("0DF"), std::string_view::npos);
  InitializeTestBg(bg1);
  EXPECT_EQ(drawer.DrawObject(cart, bg1, bg2, palette).code(),
            absl::StatusCode::kFailedPrecondition);
  ASSERT_GT(bg1.bitmap().size(), static_cast<size_t>(6 * 8 * 512 + 6 * 8));
  EXPECT_EQ(bg1.bitmap().data()[6 * 8 * 512 + 6 * 8], 47);

  // Invalid character key rejected
  EXPECT_FALSE(ExpandedEntityCatalog::ParseResidentArtJsonString(R"({
    "format": "oos.uw-resident-art.v1",
    "sha256_by_character": {"400": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}
  })")
                   .ok());

  // OOSD composition parsing & face gating checks
  const ExpandedDoorDef* d80 = catalog.FindDoor(0x80);
  ASSERT_NE(d80, nullptr);
  ASSERT_TRUE(d80->composition.has_value());
  EXPECT_EQ(d80->composition->width_tiles, 6);
  EXPECT_EQ(d80->composition->height_tiles, 4);
  EXPECT_EQ(d80->composition->origin_x, -1);
  ASSERT_TRUE(d80->composition->inset_redraw_rect.has_value());
  EXPECT_EQ(d80->composition->inset_redraw_rect->width, 2);
  EXPECT_EQ(d80->composition->intermediate_leaf[0],
            "EstateArt_Movingshutter_N");
  EXPECT_EQ(d80->composition->sampled_floor[1], (std::pair<int, int>{0, -2}));
  EXPECT_TRUE(catalog.ValidateDoorFace(0x80, DoorDirection::North).ok());
  EXPECT_FALSE(catalog.ValidateDoorFace(0x80, DoorDirection::West).ok());

  const ExpandedDoorDef* d82 = catalog.FindDoor(0x82);
  ASSERT_NE(d82, nullptr);
  ASSERT_TRUE(d82->composition.has_value());
  EXPECT_EQ(d82->composition->width_tiles, 4);
  EXPECT_EQ(d82->composition->height_tiles, 6);

  const ExpandedDoorDef* d83 = catalog.FindDoor(0x83);
  ASSERT_NE(d83, nullptr);
  ASSERT_TRUE(d83->composition.has_value());
  EXPECT_EQ(d83->composition->width_tiles, 10);
  EXPECT_EQ(d83->composition->height_tiles, 6);
  EXPECT_TRUE(catalog.ValidateDoorFace(0x83, DoorDirection::South).ok());
  EXPECT_FALSE(catalog.ValidateDoorFace(0x83, DoorDirection::North).ok());
  EXPECT_TRUE(IsExitDoorType(DoorTypeFromRaw(0x83), d83->base_behavior));
  EXPECT_FALSE(
      IsRoomConnectionDoorType(DoorTypeFromRaw(0x83), d83->base_behavior));
  EXPECT_TRUE(
      IsRoomConnectionDoorType(DoorTypeFromRaw(0x80), d80->base_behavior));

  // Expanded DrawDoor writes closed vs open 12-word North tilemaps cleanly
  FakeDoorDungeonState state;
  InitializeTestBg(bg1);
  ObjectDrawer::DoorDef door{DoorTypeFromRaw(0x80), DoorDirection::North, 2};
  drawer.DrawDoor(door, 0, bg1, bg2, &state);
  const auto [dx, dy] = door.GetTileCoords();
  EXPECT_EQ(bg1.GetTileAt(dx, dy), 0x0500);
  state.open = true;
  InitializeTestBg(bg1);
  drawer.DrawDoor(door, 0, bg1, bg2, &state);
  EXPECT_EQ(bg1.GetTileAt(dx, dy), 0x0600);
}

TEST(ExpandedEntityCatalogTest,
     CodeFolderFallbackParsesEntryFlagsVariantsAndBg2Underlay) {
  namespace fs = std::filesystem;
  const fs::path temp_root =
      fs::temp_directory_path() /
      ("yaze-ooso-fallback-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  struct CleanupGuard {
    fs::path dir;
    ~CleanupGuard() {
      std::error_code ec;
      fs::remove_all(dir, ec);
    }
  } cleanup{temp_root};

  const fs::path assets_dir = temp_root / "Dungeons" / "Objects" / "Data";
  const fs::path data_dir = temp_root / "Data" / "dungeons";
  fs::create_directories(assets_dir);
  fs::create_directories(data_dir);

  auto write_bin = [](const fs::path& p, const std::vector<uint8_t>& bytes) {
    std::ofstream out(p, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(out.good());
  };
  // Custom object bytecode: 2x1 row of tile $14DF, $14EB -> terminated by $0000.
  write_bin(assets_dir / "arch_upper.bin",
            {0x02, 0x80, 0xDF, 0x14, 0xEB, 0x14, 0x00, 0x00});
  // Lower variant uses tile $14F5, $14FB.
  write_bin(assets_dir / "arch_lower.bin",
            {0x02, 0x80, 0xF5, 0x14, 0xFB, 0x14, 0x00, 0x00});

  {
    std::ofstream out(data_dir / "expanded_objects.json", std::ios::binary);
    out << R"({
      "schema_version": 1,
      "opcode": "0xF7",
      "objects": [
        {
          "id": "0x002",
          "slug": "test.paired_arch",
          "display_name": "Paired Arch",
          "draw_kind": "oriented_variants",
          "width_tiles": 2,
          "height_tiles": 1,
          "entry_flags": 17,
          "param_schema": {
            "kind": "enum",
            "values": [
              {"value": 0, "name": "upper"},
              {"value": 1, "name": "lower"}
            ]
          },
          "assets": {
            "default": "Dungeons/Objects/Data/arch_upper.bin",
            "variants": {
              "upper": {"file": "Dungeons/Objects/Data/arch_upper.bin"},
              "lower": {"file": "Dungeons/Objects/Data/arch_lower.bin"}
            }
          }
        }
      ]
    })";
    ASSERT_TRUE(out.good());
  }

  // Empty/uncompiled ROM has no OOSO header.
  Rom uncompiled_rom;
  ASSERT_TRUE(
      uncompiled_rom.LoadFromData(std::vector<uint8_t>(0x400000, 0)).ok());

  auto loaded = ExpandedEntityCatalog::LoadFromRomWithProjectFallback(
      uncompiled_rom, nullptr, {}, temp_root);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_FALSE(loaded->has_objects_table());
  const ExpandedObjectDef* arch = loaded->FindObject(0x002);
  ASSERT_NE(arch, nullptr);
  EXPECT_EQ(arch->entry_flags,
            kExpandedEntryFlagAllowHvFlip | kExpandedEntryFlagBg2Underlay);

  auto resolved_lower = loaded->ResolveObjectForDraw(0x002, /*param=*/1);
  ASSERT_TRUE(resolved_lower.ok()) << resolved_lower.status();
  ASSERT_FALSE(resolved_lower->tilemap->tiles.empty());
  EXPECT_EQ(resolved_lower->tilemap->tiles[0].tile_data, 0x14F5);

  // BG2_UNDERLAY copies prior layout_bg1 (col 8) and bg1 object (col 9) tiles
  // to bg2 with priority bit ($2000) cleared before overwriting bg1.
  auto gfx = MakeOpaqueTestGfx();
  ObjectDrawer drawer(&uncompiled_rom, 0x059, gfx.data());
  drawer.SetExpandedEntityCatalog(&*loaded);
  gfx::BackgroundBuffer layout_bg1(512, 512), layout_bg2(512, 512);
  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512);
  InitializeTestBg(layout_bg1);
  InitializeTestBg(layout_bg2);
  InitializeTestBg(bg1);
  InitializeTestBg(bg2);
  layout_bg1.SetTileAt(8, 10, 0x2C15);  // high-priority floor tile ($2000 set)
  bg1.SetTileAt(9, 10, 0x3C16);         // high-priority prior object tile

  const gfx::PaletteGroup palette;
  const RoomObject obj = RoomObject::MakeExpanded(0x002, 8, 10, /*param=*/0);
  ASSERT_TRUE(
      drawer
          .DrawObject(obj, bg1, bg2, palette, nullptr, &layout_bg1, &layout_bg2)
          .ok());

  EXPECT_EQ(bg1.GetTileAt(8, 10), 0x14DF);
  EXPECT_EQ(bg1.GetTileAt(9, 10), 0x14EB);
  EXPECT_EQ(bg2.GetTileAt(8, 10), 0x0C15);  // priority bit cleared
  EXPECT_EQ(bg2.GetTileAt(9, 10), 0x1C16);  // priority bit cleared
}

TEST(ExpandedEntityCatalogTest,
     ProjectBuildRecipeAndCodeFolderSymbolsDeclareOosoWithoutRomMagic) {
  const std::filesystem::path temp_root =
      test::UniqueTempPath("ooso_build_sources", "");
  std::filesystem::create_directories(temp_root / "Dungeons" / "Objects");
  const absl::Cleanup cleanup = [&] {
    std::error_code ec;
    std::filesystem::remove_all(temp_root, ec);
  };

  // Control: empty sources and vanilla files declare no OOSO table.
  ExpandedObjectBuildSources empty_sources;
  EXPECT_FALSE(ProjectBuildDeclaresExpandedObjectTable(empty_sources));

  const std::filesystem::path vanilla_sym = temp_root / "vanilla.sym";
  {
    std::ofstream out(vanilla_sym);
    out << "00:8000 Reset\n01:873A Underworld_LoadRoom\n";
  }
  ExpandedObjectBuildSources vanilla_sources;
  vanilla_sources.symbols_path = vanilla_sym;
  vanilla_sources.code_folder = temp_root;
  EXPECT_FALSE(ProjectBuildDeclaresExpandedObjectTable(vanilla_sources));

  // .sym build output declaring Oracle_OOSO_Header at $73:9000.
  const std::filesystem::path oracle_sym = temp_root / "oos168x.sym";
  {
    std::ofstream out(oracle_sym);
    out << "73:9000 Oracle_OOSO_Header\n";
  }
  ExpandedObjectBuildSources sym_sources;
  sym_sources.symbols_path = oracle_sym;
  EXPECT_TRUE(ProjectBuildDeclaresExpandedObjectTable(sym_sources));

  // Mesen .mlb symbols declaring Oracle_OOSO_Header.
  const std::filesystem::path oracle_mlb = temp_root / "oos168x.mlb";
  {
    std::ofstream out(oracle_mlb);
    out << "SnesPrgRom:739000:Oracle_OOSO_Header\n";
  }
  ExpandedObjectBuildSources mlb_sources;
  mlb_sources.symbols_path = oracle_mlb;
  EXPECT_TRUE(ProjectBuildDeclaresExpandedObjectTable(mlb_sources));

  // Compiled build_target ROM carrying OOSO magic at $73:9000.
  const std::filesystem::path compiled_rom_path = temp_root / "oos168x.sfc";
  {
    std::vector<uint8_t> compiled_bytes(0x400000, 0);
    const uint32_t ooso_pc = SnesToPc(kDefaultExpandedObjectsHeaderSnes);
    std::memcpy(compiled_bytes.data() + ooso_pc, "OOSO", 4);
    std::ofstream out(compiled_rom_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(compiled_bytes.data()),
              static_cast<std::streamsize>(compiled_bytes.size()));
  }
  ExpandedObjectBuildSources target_sources;
  target_sources.output_rom_path = compiled_rom_path;
  EXPECT_TRUE(ProjectBuildDeclaresExpandedObjectTable(target_sources));

  // Code-folder ASM symbol OOSO_Header + db "OOSO".
  const std::filesystem::path asm_path =
      temp_root / "Dungeons" / "Objects" / "expanded_objects.asm";
  {
    std::ofstream out(asm_path);
    out << "OOSO_Header:\n  db \"OOSO\"\n";
  }
  ExpandedObjectBuildSources asm_sources;
  asm_sources.code_folder = temp_root;
  EXPECT_TRUE(ProjectBuildDeclaresExpandedObjectTable(asm_sources));
}

TEST(ExpandedEntityCatalogTest,
     EditableRoom059WithoutOosoMatchesCompiledCartWhenBuildDeclaresOoso) {
  // Exact room $059 tail bytes from Oracle editable base 4848c348 / compiled
  // cart f02c1bf1: three 5-byte expanded $F7 objects (IDs 0x002, 0x002, 0x003),
  // preceded by 99 plain 3-byte objects = 102 expanded vs 104 vanilla objects.
  std::vector<uint8_t> stream = {0x00, 0x00};
  for (int i = 0; i < 99; ++i) {
    const auto enc = RoomObject(0x001, 4, 4, 0).EncodeObjectToBytes();
    stream.insert(stream.end(), {enc.b1, enc.b2, enc.b3});
  }
  const std::vector<uint8_t> tail = {0x68, 0x68, 0xF7, 0x02, 0x80,
                                     0x68, 0x8D, 0xF7, 0x02, 0x80,
                                     0x68, 0x0C, 0xF7, 0x03, 0x80};
  stream.insert(stream.end(), tail.begin(), tail.end());
  stream.insert(stream.end(), {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});

  constexpr int kRoom059 = 0x59;
  constexpr uint32_t kPtrTablePc = 0x070000;
  constexpr uint32_t kStreamPc = 0x061000;

  auto make_rom_bytes = [&](bool with_ooso_header) {
    std::vector<uint8_t> bytes(0x400000, 0);
    WriteLong24(bytes, kRoomObjectPointer, PcToSnes(kPtrTablePc));
    WriteLong24(bytes, kPtrTablePc + kRoom059 * 3, PcToSnes(kStreamPc));
    std::copy(stream.begin(), stream.end(), bytes.begin() + kStreamPc);
    if (with_ooso_header) {
      const uint32_t ooso_pc = SnesToPc(kDefaultExpandedObjectsHeaderSnes);
      std::memcpy(bytes.data() + ooso_pc, "OOSO", 4);
      WriteWord(bytes, ooso_pc + 4, 1);
      WriteWord(bytes, ooso_pc + 6, 0);
      WriteWord(bytes, ooso_pc + 8, 16);
    }
    return bytes;
  };

  Rom editable_rom;
  ASSERT_TRUE(editable_rom.LoadFromData(make_rom_bytes(false)).ok());
  Rom compiled_rom;
  ASSERT_TRUE(compiled_rom.LoadFromData(make_rom_bytes(true)).ok());

  // Editable base with build-declared OOSO decodes 102 objects matching the
  // compiled cart.
  Room editable_room = LoadRoomFromRom(&editable_rom, kRoom059, nullptr,
                                       /*expanded_object_records=*/true);
  ASSERT_EQ(editable_room.GetTileObjects().size(), 102u);
  EXPECT_TRUE(editable_room.GetTileObjects()[99].is_expanded_);
  EXPECT_EQ(editable_room.GetTileObjects()[99].expanded_id_, 0x002);
  EXPECT_TRUE(editable_room.GetTileObjects()[100].is_expanded_);
  EXPECT_EQ(editable_room.GetTileObjects()[100].expanded_id_, 0x002);
  EXPECT_TRUE(editable_room.GetTileObjects()[101].is_expanded_);
  EXPECT_EQ(editable_room.GetTileObjects()[101].expanded_id_, 0x003);

  // Control 1: Compiled cart with OOSO header unchanged (102 objects).
  Room compiled_room = LoadRoomFromRom(&compiled_rom, kRoom059);
  ASSERT_EQ(compiled_room.GetTileObjects().size(), 102u);
  EXPECT_EQ(compiled_room.GetTileObjects()[99].expanded_id_, 0x002);
  EXPECT_EQ(compiled_room.GetTileObjects()[100].expanded_id_, 0x002);
  EXPECT_EQ(compiled_room.GetTileObjects()[101].expanded_id_, 0x003);

  // Control 2: Vanilla ROM (no OOSO header, no build declaration) unchanged
  // (decodes $F7 as three-byte records -> 104 objects ending $F7/$68/$02/$0C/$80).
  Room vanilla_room = LoadRoomFromRom(&editable_rom, kRoom059);
  ASSERT_EQ(vanilla_room.GetTileObjects().size(), 104u);
  EXPECT_EQ(vanilla_room.GetTileObjects()[99].id_, 0x0F7);
  EXPECT_EQ(vanilla_room.GetTileObjects()[100].id_, 0x068);
  EXPECT_EQ(vanilla_room.GetTileObjects()[101].id_, 0x002);
  EXPECT_EQ(vanilla_room.GetTileObjects()[102].id_, 0x00C);
  EXPECT_EQ(vanilla_room.GetTileObjects()[103].id_, 0x080);
}

TEST(ExpandedEntityCatalogTest,
     EditableFallbackAllowsPatternGridEntriesWithoutInlineGrid) {
  // Mirrors Oracle Data/dungeons/expanded_objects.json where entries 0x021..0x027
  // declare collision kind="pattern_grid" without an inline grid array (compiled
  // ROM owns the grid bytes). Editable ROM fallback must still load all earlier
  // entries such as kalyxo.paired_arch (0x002) and kalyxo.royal_crest (0x003).
  const std::filesystem::path temp_root =
      ::yaze::test::UniqueTempPath("yaze_ooso_pattern_grid_fallback");
  absl::Cleanup cleanup([&]() {
    std::error_code ec;
    std::filesystem::remove_all(temp_root, ec);
  });
  ASSERT_TRUE(
      std::filesystem::create_directories(temp_root / "Data" / "dungeons"));
  ASSERT_TRUE(std::filesystem::create_directories(
      temp_root / "Dungeons" / "Objects" / "Data" / "kalyxo"));
  {
    std::ofstream bin(temp_root / "Dungeons" / "Objects" / "Data" / "kalyxo" /
                          "royal_crest.bin",
                      std::ios::binary);
    const auto bc = CartStopBytecode();
    bin.write(reinterpret_cast<const char*>(bc.data()),
              static_cast<std::streamsize>(bc.size()));
  }
  {
    std::ofstream out(temp_root / "Data" / "dungeons" /
                      "expanded_objects.json");
    out << R"json({
      "format_version": 1,
      "objects": [
        {
          "id": "0x003",
          "slug": "kalyxo.royal_crest",
          "draw_kind": "bytecode_tilemap",
          "width_tiles": 2,
          "height_tiles": 2,
          "assets": {
            "default": "Dungeons/Objects/Data/kalyxo/royal_crest.bin"
          },
          "collision": {"kind": "none"}
        },
        {
          "id": "0x021",
          "slug": "minish.giant_table",
          "draw_kind": "bytecode_tilemap",
          "width_tiles": 5,
          "height_tiles": 4,
          "collision": {"kind": "pattern_grid", "grid_symbol": "MinishTableGrid"}
        }
      ]
    })json";
  }

  Rom editable_rom;
  ASSERT_TRUE(
      editable_rom.LoadFromData(std::vector<uint8_t>(0x400000, 0)).ok());

  auto catalog_or = ExpandedEntityCatalog::LoadFromRomWithProjectFallback(
      editable_rom, /*manifest=*/nullptr, /*manifest_root=*/temp_root,
      /*code_folder=*/temp_root);
  ASSERT_TRUE(catalog_or.ok()) << catalog_or.status();
  const auto* crest = catalog_or->FindObject(0x003);
  ASSERT_NE(crest, nullptr);
  EXPECT_EQ(crest->slug, "kalyxo.royal_crest");
  EXPECT_EQ(crest->draw_kind, ExpandedObjectDrawKind::kBytecodeTilemap);
  EXPECT_TRUE(crest->default_tilemap.has_value());
  const auto* table = catalog_or->FindObject(0x021);
  ASSERT_NE(table, nullptr);
  EXPECT_EQ(table->collision_kind, ExpandedObjectCollisionKind::kPatternGrid);
  EXPECT_FALSE(table->pattern_grid.has_value());
}

}  // namespace
}  // namespace yaze::zelda3
