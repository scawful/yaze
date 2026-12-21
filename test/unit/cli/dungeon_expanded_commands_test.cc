// Tests for the expanded-object/door CLI surface (OOSO $F7 objects, OOSD
// 0x80..0xFE doors) and the dungeon-design-audit / dungeon-doctor commands.
//
// The synthetic ROM carries valid OOSO ($73:9000) and OOSD ($73:D000) tables,
// a copy-on-write object stream manifest, and a hand-built room 0x25 stream.
// Every room pointer (objects, sprites) is valid so no test walks a zero-filled
// pointer table.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "cli/handlers/game/dungeon_commands.h"
#include "cli/handlers/game/dungeon_design_audit_commands.h"
#include "cli/handlers/game/dungeon_edit_commands.h"
#include "cli/handlers/game/dungeon_expanded_commands.h"
#include "cli/handlers/game/dungeon_render_object_plan.h"
#include "cli/handlers/tools/dungeon_doctor_commands.h"
#include "core/hack_manifest.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/dungeon/room_pattern.h"

namespace yaze::cli {
namespace {

using ::testing::HasSubstr;
using Json = nlohmann::json;

constexpr int kRomSize = 0x400000;
constexpr int kObjectPointerTablePc = 0x070000;
constexpr int kObjectDataPc = 0x060000;
constexpr int kOtherObjectDataPc = kObjectDataPc + 0x20;
constexpr int kObjectAllocationPc = 0x060100;
constexpr int kObjectDataEndPc = 0x060200;
constexpr int kSpritePointerTablePc = 0x048000;
constexpr int kTestRoom = 0x25;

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

// Room stream: 2 header bytes, list 0, list 1 and list 2 terminators, door
// marker + doors, terminator. Mirrors Room::EncodeObjects.
std::vector<uint8_t> RoomStream(
    const std::vector<zelda3::RoomObject>& objects,
    const std::vector<std::pair<uint8_t, uint8_t>>& doors) {
  std::vector<uint8_t> bytes = {0x00, 0x00};
  for (const auto& object : objects) {
    if (object.is_expanded_) {
      const auto e = object.EncodeExpandedObjectToBytes();
      bytes.insert(bytes.end(), {e.b1, e.b2, e.b3, e.b4, e.b5});
    } else {
      const auto e = object.EncodeObjectToBytes();
      bytes.insert(bytes.end(), {e.b1, e.b2, e.b3});
    }
  }
  bytes.insert(bytes.end(), {0xFF, 0xFF, 0xFF, 0xFF});
  if (!doors.empty()) {
    bytes.insert(bytes.end(), {0xF0, 0xFF});
    for (const auto& [b1, b2] : doors) {
      bytes.insert(bytes.end(), {b1, b2});
    }
  } else {
    bytes.insert(bytes.end(), {0xF0, 0xFF});
  }
  bytes.insert(bytes.end(), {0xFF, 0xFF});
  return bytes;
}

uint8_t DoorByte1(int position, int direction) {
  return static_cast<uint8_t>((position << 4) | direction);
}

std::vector<uint8_t> BuildRomBytes(
    const std::vector<zelda3::RoomObject>& objects = {},
    const std::vector<std::pair<uint8_t, uint8_t>>& doors = {},
    bool with_tables = true) {
  std::vector<uint8_t> rom(kRomSize, 0);
  // Door and floor placement read the room's fixed layout. Give every layout
  // an empty body ($FF $FF) so those checks see no structure.
  for (const int layout : zelda3::kRoomLayoutPointers)
    WriteBytes(rom, SnesToPc(layout), {0xFF, 0xFF});

  if (with_tables) {
    // CartStop bytecode, variant table, OOSO header + entries 0 and 1.
    const uint32_t kCartStopBcSnes = 0x739200;
    WriteBytes(rom, SnesToPc(kCartStopBcSnes),
               {0x02, 0x80, 0xDF, 0x14, 0xEB, 0x14, 0x02, 0x80, 0xF5, 0x14,
                0xFB, 0x14, 0x00, 0x00});
    const uint32_t kVariantsSnes = 0x739220;
    const uint32_t v_pc = SnesToPc(kVariantsSnes);
    const uint8_t flips[6] = {0x00, zelda3::kExpandedFlagVFlip,
                              0x00, zelda3::kExpandedFlagHFlip,
                              0x00, 0x00};
    for (int i = 0; i < 6; ++i) {
      WriteLong24(rom, v_pc + i * 4, kCartStopBcSnes);
      rom[v_pc + i * 4 + 3] = flips[i];
    }
    const uint32_t ooso_pc = SnesToPc(0x739000);
    WriteBytes(rom, ooso_pc, {'O', 'O', 'S', 'O'});
    WriteWord(rom, ooso_pc + 4, 1);
    WriteWord(rom, ooso_pc + 6, 2);
    WriteWord(rom, ooso_pc + 8, 16);
    WriteWord(rom, ooso_pc + 10, 1);
    WriteLong24(rom, ooso_pc + 12, 0x739010);
    const uint32_t e1 = SnesToPc(0x739010) + 16;
    rom[e1 + 0] =
        static_cast<uint8_t>(zelda3::ExpandedObjectDrawKind::kOrientedVariants);
    rom[e1 + 1] = zelda3::kExpandedEntryFlagAllowHvFlip;
    rom[e1 + 2] = 2;
    rom[e1 + 3] = 2;
    rom[e1 + 4] = static_cast<uint8_t>(
        zelda3::ExpandedObjectCollisionKind::kAutoCartStop);
    rom[e1 + 5] = 0xB7;
    rom[e1 + 6] = 6;
    WriteLong24(rom, e1 + 8, kVariantsSnes);
    WriteWord(rom, e1 + 14, 0xFFFF);

    // OOSD: 0x80 minecart portal, 0x81 shutter-based gate.
    const uint32_t oosd_pc = SnesToPc(0x73D000);
    WriteBytes(rom, oosd_pc, {'O', 'O', 'S', 'D'});
    WriteWord(rom, oosd_pc + 4, 1);
    WriteWord(rom, oosd_pc + 6, 2);
    WriteWord(rom, oosd_pc + 8, 32);
    WriteWord(rom, oosd_pc + 10, 1);
    WriteLong24(rom, oosd_pc + 12, 0x5E8400);
    const uint32_t d0 = oosd_pc + 16;
    rom[d0 + 0] = static_cast<uint8_t>(zelda3::DoorType::NormalDoor);
    rom[d0 + 1] = zelda3::kExpandedDoorFlagMinecartPortal;
    rom[d0 + 2] = 0xFE;
    rom[d0 + 3] = 0xFE;
    const uint32_t d1 = d0 + 32;
    rom[d1 + 0] = static_cast<uint8_t>(zelda3::DoorType::DoubleSidedShutter);
    rom[d1 + 2] = 0x01;
    rom[d1 + 3] = 0xFF;
  }

  // Object pointer table: every room has a valid stream.
  WriteLong24(rom, zelda3::kRoomObjectPointer, PcToSnes(kObjectPointerTablePc));
  for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
    WriteLong24(
        rom, kObjectPointerTablePc + room * 3,
        PcToSnes(room == kTestRoom ? kObjectDataPc : kOtherObjectDataPc));
  }
  WriteBytes(rom, kObjectDataPc, RoomStream(objects, doors));
  WriteBytes(rom, kOtherObjectDataPc, RoomStream({}, {}));

  // Sprite pointer table: every room points at an empty sprite list.
  WriteWord(rom, zelda3::kRoomsSpritePointer,
            static_cast<uint16_t>(PcToSnes(kSpritePointerTablePc)));
  for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
    WriteWord(rom, kSpritePointerTablePc + room * 2,
              static_cast<uint16_t>(PcToSnes(zelda3::kSpritesData)));
  }
  WriteBytes(rom, zelda3::kSpritesData, {0x00, 0xFF});
  return rom;
}

std::filesystem::path UniqueTempPath(const std::string& stem,
                                     const std::string& extension) {
  static int counter = 0;
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  return std::filesystem::temp_directory_path() /
         absl::StrFormat("yaze_%s_%lld_%d%s", stem, static_cast<long long>(now),
                         counter++, extension);
}

struct TempFile {
  explicit TempFile(std::filesystem::path p) : path(std::move(p)) {}
  ~TempFile() {
    std::error_code ec;
    std::filesystem::remove(path, ec);
    std::filesystem::remove_all(path.string() + ".tmp", ec);
    const std::string prefix = path.filename().string() + "_backup_";
    for (const auto& entry :
         std::filesystem::directory_iterator(path.parent_path(), ec)) {
      if (!ec && entry.path().filename().string().rfind(prefix, 0) == 0) {
        std::filesystem::remove(entry.path(), ec);
      }
    }
  }
  std::filesystem::path path;
};

void WriteTextFile(const std::filesystem::path& path,
                   const std::string& content) {
  std::ofstream output(path, std::ios::trunc);
  ASSERT_TRUE(output.is_open());
  output << content;
  ASSERT_TRUE(output.good());
}

void WriteRomFile(const Rom& rom, const std::filesystem::path& path) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(output.is_open());
  output.write(reinterpret_cast<const char*>(rom.data()),
               static_cast<std::streamsize>(rom.size()));
  ASSERT_TRUE(output.good());
}

std::string CowManifestJson() {
  return absl::StrFormat(
      R"json({
  "manifest_version": 3,
  "dungeon_stream_regions": {
    "objects": {
      "pointer_table": "0x%06X",
      "pointer_count": %d,
      "pointer_encoding": "long24",
      "strategy": "copy_on_write",
      "data_regions": [{"start": "0x%06X", "end": "0x%06X"}],
      "allocation_regions": [{"start": "0x%06X", "end": "0x%06X"}]
    }
  }
})json",
      PcToSnes(kObjectPointerTablePc), zelda3::kNumberOfRooms,
      PcToSnes(kObjectDataPc), PcToSnes(kObjectDataEndPc),
      PcToSnes(kObjectAllocationPc), PcToSnes(kObjectDataEndPc));
}

constexpr char kObjectsOverlay[] = R"json({
  "schema_version": 1,
  "objects": [
    {
      "id": "0x001",
      "slug": "minecart.cart_stop",
      "display_name": "Cart Stop Bumper",
      "category": "minecart",
      "tags": ["minecart", "stop_bumper"],
      "param_schema": {
        "kind": "enum",
        "values": [
          {"value": 0, "name": "north"},
          {"value": 1, "name": "south"},
          {"value": 2, "name": "west"},
          {"value": 3, "name": "east"},
          {"value": 4, "name": "auto"},
          {"value": 5, "name": "bumper_solid"}
        ]
      }
    }
  ]
})json";

constexpr char kDoorsOverlay[] = R"json({
  "schema_version": 1,
  "doors": [
    {"door_type": "0x80", "slug": "minecart.portal_open",
     "display_name": "Minecart Portal"}
  ]
})json";

class ExpandedCommandsTest : public ::testing::Test {
 protected:
  void Load(const std::vector<zelda3::RoomObject>& objects = {},
            const std::vector<std::pair<uint8_t, uint8_t>>& doors = {},
            bool with_tables = true) {
    ASSERT_TRUE(
        rom_.LoadFromData(BuildRomBytes(objects, doors, with_tables)).ok());
    rom_.set_dirty(false);
  }

  // Persists the ROM so --write has a file to back up, and writes the COW
  // manifest plus optional overlays.
  void Persist() {
    WriteRomFile(rom_, rom_file_.path);
    rom_.set_filename(rom_file_.path.string());
    rom_.set_dirty(false);
    WriteTextFile(manifest_file_.path, CowManifestJson());
  }

  std::string ManifestArg() const {
    return absl::StrFormat("--manifest=%s", manifest_file_.path.string());
  }

  Json Run(handlers::DungeonListExpandedObjectsCommandHandler& handler,
           std::vector<std::string> args, const char* title) {
    args.push_back("--format=json");
    std::string output;
    const absl::Status status = handler.Run(args, &rom_, &output);
    EXPECT_TRUE(status.ok()) << status << output;
    return Json::parse(output).at(title);
  }

  Rom rom_;
  TempFile rom_file_{UniqueTempPath("expanded_cli_rom", ".sfc")};
  TempFile manifest_file_{UniqueTempPath("expanded_cli_manifest", ".json")};
  TempFile objects_file_{UniqueTempPath("expanded_cli_objects", ".json")};
  TempFile doors_file_{UniqueTempPath("expanded_cli_doors", ".json")};
};

// --- dungeon-list-expanded-objects / -doors ---------------------------------

TEST_F(ExpandedCommandsTest, ListObjectsDecodesRomTable) {
  Load();
  handlers::DungeonListExpandedObjectsCommandHandler handler;
  const Json result = Run(handler, {}, "Expanded Objects");
  EXPECT_EQ(result.at("header_present"), true);
  EXPECT_EQ(result.at("header_snes"), "0x739000");
  EXPECT_EQ(result.at("opcode"), "0xF7");
  EXPECT_EQ(result.at("overlay_status"), "none");
  ASSERT_EQ(result.at("object_count"), 1);
  EXPECT_EQ(result.at("compiled_count"), 1);
  const Json& cart_stop = result.at("objects").at(0);
  EXPECT_EQ(cart_stop.at("id"), "0x001");
  EXPECT_EQ(cart_stop.at("slug"), "expanded.001");
  EXPECT_EQ(cart_stop.at("compiled_in_rom"), true);
  EXPECT_EQ(cart_stop.at("verification"), "rom_only");
  EXPECT_EQ(cart_stop.at("draw_kind"), "oriented_variants");
  EXPECT_EQ(cart_stop.at("collision_kind"), "auto_cart_stop");
  EXPECT_EQ(cart_stop.at("variant_count"), 6);
}

TEST_F(ExpandedCommandsTest, ListObjectsOverlayNamesParamsAndFilters) {
  Load();
  WriteTextFile(objects_file_.path, kObjectsOverlay);
  handlers::DungeonListExpandedObjectsCommandHandler handler;
  const std::string overlay =
      absl::StrFormat("--objects-json=%s", objects_file_.path.string());

  Json result = Run(handler, {overlay}, "Expanded Objects");
  EXPECT_EQ(result.at("overlay_status"), "applied");
  const Json& cart_stop = result.at("objects").at(0);
  EXPECT_EQ(cart_stop.at("slug"), "minecart.cart_stop");
  EXPECT_EQ(cart_stop.at("verification"), "rom+catalog");
  EXPECT_EQ(cart_stop.at("category"), "minecart");
  EXPECT_EQ(cart_stop.at("params").size(), 6u);
  EXPECT_EQ(cart_stop.at("params").at(4).at("name"), "auto");
  EXPECT_EQ(cart_stop.at("tags").at(1), "stop_bumper");

  EXPECT_EQ(Run(handler, {overlay, "--category=minecart"}, "Expanded Objects")
                .at("object_count"),
            1);
  EXPECT_EQ(Run(handler, {overlay, "--category=prison"}, "Expanded Objects")
                .at("object_count"),
            0);
  EXPECT_EQ(Run(handler, {overlay, "--tag=stop_bumper"}, "Expanded Objects")
                .at("object_count"),
            1);
  EXPECT_EQ(Run(handler, {overlay, "--tag=decor"}, "Expanded Objects")
                .at("object_count"),
            0);
}

TEST_F(ExpandedCommandsTest, ListObjectsOnRomWithoutTablesIsEmptyNotAnError) {
  Load({}, {}, /*with_tables=*/false);
  handlers::DungeonListExpandedObjectsCommandHandler handler;
  const Json result = Run(handler, {}, "Expanded Objects");
  EXPECT_EQ(result.at("header_present"), false);
  EXPECT_EQ(result.at("object_count"), 0);
}

TEST_F(ExpandedCommandsTest, ListObjectsRefusesManifestDeclaringMissingTable) {
  Load({}, {}, /*with_tables=*/false);
  WriteTextFile(manifest_file_.path, R"json({
  "manifest_version": 3,
  "expanded_objects": {
    "schema_version": 1,
    "header_magic": "OOSO",
    "header_snes": "0x739000",
    "opcode": "0xF7",
    "catalog_path": "Data/dungeons/expanded_objects.json",
    "catalog_sha256": "0000000000000000000000000000000000000000000000000000000000000000"
  }
})json");
  handlers::DungeonListExpandedObjectsCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({ManifestArg(), "--format=json"}, &rom_, &output);
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("OOSO"));
}

TEST_F(ExpandedCommandsTest, ListDoorsDecodesRomTable) {
  Load();
  handlers::DungeonListExpandedDoorsCommandHandler handler;
  std::string output;
  ASSERT_TRUE(handler.Run({"--format=json"}, &rom_, &output).ok()) << output;
  const Json result = Json::parse(output).at("Expanded Doors");
  EXPECT_EQ(result.at("header_present"), true);
  EXPECT_EQ(result.at("surround_policy_snes"), "0x5E8400");
  ASSERT_EQ(result.at("door_count"), 2);
  const Json& portal = result.at("doors").at(0);
  EXPECT_EQ(portal.at("door_type"), "0x80");
  EXPECT_EQ(portal.at("slug"), "expanded_door.80");
  EXPECT_EQ(portal.at("minecart_portal"), true);
  EXPECT_EQ(portal.at("collision_closed"), "0xFE");
  EXPECT_EQ(portal.at("compiled_in_rom"), true);
  const Json& gate = result.at("doors").at(1);
  EXPECT_EQ(gate.at("door_type"), "0x81");
  EXPECT_EQ(gate.at("base_behavior"), "0x18");
  EXPECT_EQ(gate.at("minecart_portal"), false);
}

// --- dungeon-list-objects / describe-room / object-extents ------------------

TEST_F(ExpandedCommandsTest, ListObjectsReportsExpandedRecordFields) {
  Load({zelda3::RoomObject::MakeExpanded(0x001, 12, 14, /*param=*/2,
                                         /*flags=*/0x1, 0),
        zelda3::RoomObject(0x31, 5, 6, 0, 0)});
  handlers::DungeonListObjectsCommandHandler handler;
  std::string output;
  ASSERT_TRUE(
      handler
          .Run({absl::StrFormat("--room=0x%02X", kTestRoom), "--format=json"},
               &rom_, &output)
          .ok())
      << output;
  const Json result = Json::parse(output).at("Dungeon Room Objects");
  const Json* expanded = nullptr;
  const Json* vanilla = nullptr;
  for (const Json& object : result.at("objects")) {
    (object.at("is_expanded").get<bool>() ? expanded : vanilla) = &object;
  }
  ASSERT_NE(expanded, nullptr) << output;
  ASSERT_NE(vanilla, nullptr) << output;
  EXPECT_EQ(expanded->at("id_hex"), "0x00F7");
  EXPECT_EQ(expanded->at("expanded_id"), "0x001");
  EXPECT_EQ(expanded->at("expanded_slug"), "expanded.001");
  EXPECT_EQ(expanded->at("expanded_flags"), 1);
  EXPECT_EQ(expanded->at("param"), 2);
  EXPECT_EQ(expanded->at("x"), 12);
  EXPECT_EQ(expanded->at("y"), 14);
  EXPECT_FALSE(vanilla->contains("expanded_id"));
}

TEST_F(ExpandedCommandsTest, ListObjectsUsesManifestlessOverlayNames) {
  Load({zelda3::RoomObject::MakeExpanded(0x001, 12, 14, 0, 0, 0)});
  WriteTextFile(objects_file_.path, kObjectsOverlay);
  handlers::DungeonListObjectsCommandHandler handler;
  std::string output;
  ASSERT_TRUE(handler
                  .Run({absl::StrFormat("--room=0x%02X", kTestRoom),
                        absl::StrFormat("--objects-json=%s",
                                        objects_file_.path.string()),
                        "--format=json"},
                       &rom_, &output)
                  .ok())
      << output;
  const Json object =
      Json::parse(output).at("Dungeon Room Objects").at("objects").at(0);
  EXPECT_EQ(object.at("expanded_slug"), "minecart.cart_stop");
  EXPECT_EQ(object.at("param_name"), "north");
}

TEST_F(ExpandedCommandsTest, DescribeRoomReportsExpandedObjectsAndDoors) {
  Load({zelda3::RoomObject::MakeExpanded(0x001, 12, 14, 3, 0x2, 0)},
       {{DoorByte1(2, 0), 0x80}, {DoorByte1(4, 1), 0x02}});
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  ASSERT_TRUE(handler
                  .Run({absl::StrFormat("--room=0x%02X", kTestRoom),
                        "--include-objects", "--format=json"},
                       &rom_, &output)
                  .ok())
      << output;
  const Json room = Json::parse(output);
  const Json& object = room.at("objects").at(0);
  EXPECT_EQ(object.at("is_expanded"), true);
  EXPECT_EQ(object.at("expanded_id"), "0x001");
  EXPECT_EQ(object.at("expanded_flags"), 2);
  EXPECT_EQ(object.at("param"), 3);

  ASSERT_EQ(room.at("doors").size(), 2u);
  const Json& portal = room.at("doors").at(0);
  EXPECT_EQ(portal.at("is_expanded_door"), true);
  EXPECT_EQ(portal.at("expanded_door_slug"), "expanded_door.80");
  EXPECT_EQ(portal.at("minecart_portal"), true);
  EXPECT_EQ(room.at("doors").at(1).at("is_expanded_door"), false);
}

TEST_F(ExpandedCommandsTest, ObjectExtentsMarksExpandedObjects) {
  Load({zelda3::RoomObject::MakeExpanded(0x001, 12, 14, 0, 0, 0)});
  handlers::DungeonObjectExtentsCommandHandler handler;
  std::string output;
  ASSERT_TRUE(
      handler
          .Run({absl::StrFormat("--room=0x%02X", kTestRoom), "--format=json"},
               &rom_, &output)
          .ok())
      << output;
  const Json object =
      Json::parse(output).at("Dungeon Object Extents").at("objects").at(0);
  EXPECT_EQ(object.at("is_expanded"), true);
  EXPECT_EQ(object.at("expanded_id"), "0x001");
}

// --- dungeon-place-object --expanded ----------------------------------------

TEST_F(ExpandedCommandsTest, PlaceExpandedObjectDryRunLeavesRomUntouched) {
  Load();
  Persist();
  const std::vector<uint8_t> before = rom_.vector();
  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({absl::StrFormat("--room=0x%02X", kTestRoom),
                   "--expanded=0x001", "--param=2", "--flags=0x1", "--x=10",
                   "--y=12", ManifestArg(), "--format=json"},
                  &rom_, &output);
  ASSERT_TRUE(status.ok()) << status << output;
  const Json placed = Json::parse(output).at("Place Object");
  EXPECT_EQ(placed.at("mode"), "dry-run");
  EXPECT_EQ(placed.at("object_id"), "0x00F7");
  EXPECT_EQ(placed.at("is_expanded"), true);
  EXPECT_EQ(placed.at("expanded_id"), "0x001");
  EXPECT_EQ(placed.at("param"), 2);
  EXPECT_EQ(placed.at("expanded_flags"), 1);
  EXPECT_EQ(placed.at("objects_after"),
            placed.at("objects_before").get<int>() + 1);
  EXPECT_EQ(rom_.vector(), before);
  EXPECT_FALSE(rom_.dirty());
}

TEST_F(ExpandedCommandsTest, PlaceExpandedObjectWriteRoundTripsThroughReload) {
  Load();
  Persist();
  WriteTextFile(objects_file_.path, kObjectsOverlay);
  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {absl::StrFormat("--room=0x%02X", kTestRoom),
       "--expanded=minecart.cart_stop", "--param=east", "--flags=0x4", "--x=20",
       "--y=22", "--layer=1", ManifestArg(),
       absl::StrFormat("--objects-json=%s", objects_file_.path.string()),
       "--write", "--format=json"},
      &rom_, &output);
  ASSERT_TRUE(status.ok()) << status << output;
  EXPECT_EQ(Json::parse(output).at("Place Object").at("param_name"), "east");

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(rom_file_.path.string()).ok());
  zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, kTestRoom);
  const zelda3::RoomObject* found = nullptr;
  for (const auto& object : room.GetTileObjects()) {
    if (object.is_expanded_) {
      found = &object;
    }
  }
  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->expanded_id_, 0x001);
  EXPECT_EQ(found->size_, 3);  // east
  EXPECT_EQ(found->expanded_flags_, 0x4);
  EXPECT_EQ(found->x(), 20);
  EXPECT_EQ(found->y(), 22);
  EXPECT_EQ(found->GetLayerValue(), 1);
}

TEST_F(ExpandedCommandsTest,
       PlaceExpandedObjectRefusesBadRequestsBeforeWriting) {
  Load();
  Persist();
  WriteTextFile(objects_file_.path, kObjectsOverlay);
  const std::vector<uint8_t> before = rom_.vector();
  handlers::DungeonPlaceObjectCommandHandler handler;
  const std::string room = absl::StrFormat("--room=0x%02X", kTestRoom);
  const std::string overlay =
      absl::StrFormat("--objects-json=%s", objects_file_.path.string());

  struct Case {
    std::vector<std::string> args;
    absl::StatusCode code;
    std::string message;
  };
  const std::vector<Case> cases = {
      {{room, "--expanded=0x003", "--x=4", "--y=4", "--write"},
       absl::StatusCode::kFailedPrecondition,
       "not compiled"},
      {{room, "--expanded=0x001", "--id=0x31", "--x=4", "--y=4"},
       absl::StatusCode::kInvalidArgument,
       "mutually exclusive"},
      {{room, "--id=0x31", "--param=1", "--x=4", "--y=4"},
       absl::StatusCode::kInvalidArgument,
       "require --expanded"},
      {{room, "--expanded=0x001", "--size=1", "--x=4", "--y=4"},
       absl::StatusCode::kInvalidArgument,
       "--param"},
      {{room, "--expanded=0x001", "--param=9", overlay, "--x=4", "--y=4"},
       absl::StatusCode::kInvalidArgument,
       "not declared"},
      {{room, "--expanded=0x001", "--flags=0x10", "--x=4", "--y=4"},
       absl::StatusCode::kInvalidArgument,
       "--flags"},
      {{room, "--expanded=0x001", "--x=63", "--y=4"},
       absl::StatusCode::kInvalidArgument,
       "0-62"},
      {{room, "--expanded=no.such.slug", "--x=4", "--y=4"},
       absl::StatusCode::kNotFound,
       "Unknown expanded object"},
  };
  for (const Case& test_case : cases) {
    SCOPED_TRACE(test_case.message);
    std::vector<std::string> args = test_case.args;
    args.push_back(ManifestArg());
    args.push_back("--format=json");
    std::string output;
    const absl::Status status = handler.Run(args, &rom_, &output);
    EXPECT_EQ(status.code(), test_case.code) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr(test_case.message));
    EXPECT_EQ(rom_.vector(), before);
    EXPECT_FALSE(rom_.dirty());
  }
}

// --- dungeon-place-door ------------------------------------------------------

TEST_F(ExpandedCommandsTest, PlaceExpandedDoorDryRunReportsSlotAndBytes) {
  Load();
  Persist();
  const std::vector<uint8_t> before = rom_.vector();
  handlers::DungeonPlaceDoorCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({absl::StrFormat("--room=0x%02X", kTestRoom), "--dir=north",
                   "--pos=2", "--type=0x80", ManifestArg(), "--format=json"},
                  &rom_, &output);
  ASSERT_TRUE(status.ok()) << status << output;
  const Json placed = Json::parse(output).at("Place Door");
  EXPECT_EQ(placed.at("mode"), "dry-run");
  EXPECT_EQ(placed.at("is_expanded_door"), true);
  EXPECT_EQ(placed.at("type"), "0x80");
  EXPECT_EQ(placed.at("door_byte1"), "0x20");
  EXPECT_EQ(placed.at("door_byte2"), "0x80");
  EXPECT_EQ(placed.at("minecart_portal"), true);
  EXPECT_EQ(placed.at("doors_after"), placed.at("doors_before").get<int>() + 1);
  EXPECT_EQ(rom_.vector(), before);
  EXPECT_FALSE(rom_.dirty());
}

TEST_F(ExpandedCommandsTest, PlaceDoorWriteResolvesSlugAndSurvivesReload) {
  Load({}, {{DoorByte1(4, 1), 0x00}});
  Persist();
  WriteTextFile(doors_file_.path, kDoorsOverlay);
  handlers::DungeonPlaceDoorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {absl::StrFormat("--room=0x%02X", kTestRoom), "--dir=west", "--pos=3",
       "--type=minecart.portal_open", ManifestArg(),
       absl::StrFormat("--doors-json=%s", doors_file_.path.string()), "--write",
       "--format=json"},
      &rom_, &output);
  ASSERT_TRUE(status.ok()) << status << output;
  EXPECT_EQ(Json::parse(output).at("Place Door").at("expanded_door_slug"),
            "minecart.portal_open");

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(rom_file_.path.string()).ok());
  const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, kTestRoom);
  ASSERT_EQ(room.GetDoors().size(), 2u);  // The existing south door survives.
  EXPECT_EQ(static_cast<uint8_t>(room.GetDoors()[0].type), 0x00);
  EXPECT_EQ(room.GetDoors()[0].position, 4);
  EXPECT_EQ(static_cast<uint8_t>(room.GetDoors()[1].type), 0x80);
  EXPECT_EQ(room.GetDoors()[1].position, 3);
  EXPECT_EQ(room.GetDoors()[1].direction, zelda3::DoorDirection::West);
}

TEST_F(ExpandedCommandsTest, PlaceDoorPlacesVanillaTypesToo) {
  Load();
  Persist();
  handlers::DungeonPlaceDoorCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({absl::StrFormat("--room=0x%02X", kTestRoom), "--dir=e",
                   "--pos=1", "--type=0x18", ManifestArg(), "--format=json"},
                  &rom_, &output);
  ASSERT_TRUE(status.ok()) << status << output;
  const Json placed = Json::parse(output).at("Place Door");
  EXPECT_EQ(placed.at("is_expanded_door"), false);
  EXPECT_EQ(placed.at("door_byte1"), "0x13");
  EXPECT_EQ(placed.at("door_byte2"), "0x18");
}

TEST_F(ExpandedCommandsTest, WriteCompiledRoomDoorsDryRunReplacesList) {
  Load({}, {{DoorByte1(4, 1), 0x00}});
  Persist();
  const auto doors_json = rom_file_.path.parent_path() / "room_doors.json";
  WriteTextFile(
      doors_json,
      R"json([{"dir":"east","pos":1,"type":"0x18"},{"dir":"west","pos":3,"type":"0x80"}])json");
  WriteTextFile(doors_file_.path, kDoorsOverlay);
  const std::vector<uint8_t> before = rom_.vector();
  handlers::DungeonWriteCompiledRoomDoorsCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {absl::StrFormat("--room=0x%02X", kTestRoom),
       absl::StrFormat("--room-doors-json=%s", doors_json.string()),
       ManifestArg(),
       absl::StrFormat("--doors-json=%s", doors_file_.path.string()),
       "--format=json"},
      &rom_, &output);
  ASSERT_TRUE(status.ok()) << status << output;
  const Json written = Json::parse(output).at("Write Compiled Room Doors");
  EXPECT_EQ(written.at("mode"), "dry-run");
  EXPECT_EQ(written.at("doors_after"), 2);
  EXPECT_EQ(rom_.vector(), before);
}

TEST_F(ExpandedCommandsTest, PlaceDoorRefusesDuplicatesAndUncompiledTypes) {
  Load({}, {{DoorByte1(2, 0), 0x00}});
  Persist();
  const std::vector<uint8_t> before = rom_.vector();
  handlers::DungeonPlaceDoorCommandHandler handler;
  const std::string room = absl::StrFormat("--room=0x%02X", kTestRoom);

  struct Case {
    std::vector<std::string> args;
    absl::StatusCode code;
    std::string message;
  };
  const std::vector<Case> cases = {
      {{room, "--dir=north", "--pos=2", "--type=0x80"},
       absl::StatusCode::kFailedPrecondition,
       "already used"},
      {{room, "--dir=north", "--pos=3", "--type=0x85"},
       absl::StatusCode::kFailedPrecondition,
       "not compiled"},
      {{room, "--dir=north", "--pos=3", "--type=0xFF"},
       absl::StatusCode::kInvalidArgument,
       "0x80-0xFE"},
      {{room, "--dir=north", "--pos=3", "--type=0x19"},
       absl::StatusCode::kInvalidArgument,
       "even door type"},
      {{room, "--dir=north", "--pos=12", "--type=0x80"},
       absl::StatusCode::kInvalidArgument,
       "0-11"},
      {{room, "--dir=up", "--pos=3", "--type=0x80"},
       absl::StatusCode::kInvalidArgument,
       "--dir"},
      {{room, "--dir=north", "--pos=3", "--type=nope.door"},
       absl::StatusCode::kNotFound,
       "Unknown expanded door"},
  };
  for (const Case& test_case : cases) {
    SCOPED_TRACE(test_case.message);
    std::vector<std::string> args = test_case.args;
    args.push_back(ManifestArg());
    args.push_back("--write");
    args.push_back("--format=json");
    std::string output;
    const absl::Status status = handler.Run(args, &rom_, &output);
    EXPECT_EQ(status.code(), test_case.code) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr(test_case.message));
    EXPECT_EQ(rom_.vector(), before);
  }

  // --manifest is required.
  std::string output;
  EXPECT_FALSE(
      handler
          .Run({room, "--dir=north", "--pos=3", "--type=0x80"}, &rom_, &output)
          .ok());
}

TEST_F(ExpandedCommandsTest,
       PlaceDoorPlacesVanillaDoorOnUnbuiltRomWithoutOoso) {
  // Unbuilt/live edit ROMs lack ASM-emitted OOSO/OOSD tables even when the
  // manifest declares expanded_objects. Vanilla doors must still place cleanly.
  Load({}, {}, /*with_tables=*/false);
  WriteRomFile(rom_, rom_file_.path);
  rom_.set_filename(rom_file_.path.string());
  rom_.set_dirty(false);

  Json manifest_json = Json::parse(CowManifestJson());
  manifest_json["expanded_objects"] = {
      {"schema_version", 1},
      {"header_magic", "OOSO"},
      {"header_snes", "0x739000"},
      {"opcode", "0xF7"},
      {"catalog_path", "Data/dungeons/expanded_objects.json"},
      {"catalog_sha256",
       "0000000000000000000000000000000000000000000000000000000000000000"},
  };
  manifest_json["expanded_doors"] = {
      {"schema_version", 1},
      {"header_magic", "OOSD"},
      {"header_snes", "0x73D000"},
      {"catalog_path", "Data/dungeons/expanded_doors.json"},
      {"catalog_sha256",
       "0000000000000000000000000000000000000000000000000000000000000000"},
  };
  WriteTextFile(manifest_file_.path, manifest_json.dump(2));

  handlers::DungeonPlaceDoorCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x38", "--dir=west", "--pos=0", "--type=0x00",
                   ManifestArg(), "--write", "--format=json"},
                  &rom_, &output);
  ASSERT_TRUE(status.ok()) << status << output;
  const Json placed = Json::parse(output).at("Place Door");
  EXPECT_EQ(placed.at("is_expanded_door"), false);
  EXPECT_EQ(placed.at("door_byte1"), "0x02");
  EXPECT_EQ(placed.at("door_byte2"), "0x00");

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(rom_file_.path.string()).ok());
  const zelda3::Room room38 = zelda3::LoadRoomFromRom(&reopened, 0x38);
  ASSERT_EQ(room38.GetDoors().size(), 1u);
  EXPECT_EQ(room38.GetDoors()[0].direction, zelda3::DoorDirection::West);
  EXPECT_EQ(room38.GetDoors()[0].position, 0);

  // Expanded door types still fail on an unbuilt ROM lacking OOSD/OOSO.
  output.clear();
  EXPECT_FALSE(handler
                   .Run({"--room=0x38", "--dir=north", "--pos=1", "--type=0x80",
                         ManifestArg(), "--format=json"},
                        &rom_, &output)
                   .ok());
}

TEST_F(ExpandedCommandsTest,
       PlaceDoorOnCompiledD4HookDoesNotFailOnWaterStatePeer) {
  // Built ROMs with D4Water_SelectObjects dispatching $25/$26/$37 must not fail
  // CheckDoorLayout for room $38 west with "explicit runtime water state";
  // CheckDoorLayout succeeds and authoring writes fail cleanly as read-only.
  auto bytes = BuildRomBytes({}, {}, /*with_tables=*/true);
  WriteBytes(
      bytes, 0x8745,
      {0x22, 0x00, 0x80, 0x50, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA});
  WriteBytes(bytes, 0x280000,
             {0xAF, 0xA0, 0x00, 0x7E, 0xC9, 0x25, 0x00, 0xF0, 0x17, 0xC9, 0x26,
              0x00, 0xF0, 0x3A, 0xC9, 0x37, 0x00, 0xF0, 0x59, 0xBF, 0x01, 0x80,
              0x1F, 0x85, 0xB8, 0xBF, 0x00, 0x80, 0x1F, 0x85, 0xB7, 0x6B});
  const uint32_t table_snes = PcToSnes(kObjectPointerTablePc);
  WriteLong24(bytes, 0x280014, table_snes + 1);
  WriteLong24(bytes, 0x28001A, table_snes);

  ASSERT_TRUE(rom_.LoadFromData(bytes).ok());
  WriteRomFile(rom_, rom_file_.path);
  rom_.set_filename(rom_file_.path.string());
  rom_.set_dirty(false);
  WriteTextFile(manifest_file_.path, CowManifestJson());

  EXPECT_TRUE(zelda3::CheckDoorLayout(rom_, 0x38, 0,
                                      zelda3::DoorDirection::West, 0,
                                      zelda3::DoorType::NormalDoor)
                  .ok());

  handlers::DungeonPlaceDoorCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x38", "--dir=west", "--pos=0", "--type=0x00",
                   ManifestArg(), "--format=json"},
                  &rom_, &output);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("read-only inspection inputs"));
  EXPECT_EQ(std::string(status.message()).find("explicit runtime water state"),
            std::string::npos);
}

TEST_F(ExpandedCommandsTest,
       PlaceDoorStillFailsOnNonWaterStatePeerFailedPrecondition) {
  // Compiled D4 hook only tolerates the peer "explicit runtime water state"
  // precondition; malformed/corrupt peer pointers must still fail loudly.
  auto bytes = BuildRomBytes({}, {}, /*with_tables=*/true);
  WriteBytes(
      bytes, 0x8745,
      {0x22, 0x00, 0x80, 0x50, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA});
  WriteBytes(bytes, 0x280000,
             {0xAF, 0xA0, 0x00, 0x7E, 0xC9, 0x25, 0x00, 0xF0, 0x17, 0xC9, 0x26,
              0x00, 0xF0, 0x3A, 0xC9, 0x37, 0x00, 0xF0, 0x59, 0xBF, 0x01, 0x80,
              0x1F, 0x85, 0xB8, 0xBF, 0x00, 0x80, 0x1F, 0x85, 0xB7, 0x6B});
  const uint32_t table_snes = PcToSnes(kObjectPointerTablePc);
  WriteLong24(bytes, 0x280014, table_snes + 1);
  WriteLong24(bytes, 0x28001A, table_snes);
  // Corrupt non-water-state peer room 0x35 (west peer of 0x36) so its object
  // pointer points inside the pointer table itself -> FailedPrecondition.
  WriteLong24(bytes, kObjectPointerTablePc + 0x35 * 3, table_snes);

  ASSERT_TRUE(rom_.LoadFromData(bytes).ok());
  WriteRomFile(rom_, rom_file_.path);
  rom_.set_filename(rom_file_.path.string());
  rom_.set_dirty(false);
  WriteTextFile(manifest_file_.path, CowManifestJson());

  const absl::Status layout_status =
      zelda3::CheckDoorLayout(rom_, 0x36, 0, zelda3::DoorDirection::West, 0,
                              zelda3::DoorType::NormalDoor);
  EXPECT_EQ(layout_status.code(), absl::StatusCode::kFailedPrecondition)
      << layout_status;
  EXPECT_THAT(std::string(layout_status.message()),
              HasSubstr("resolves inside a pointer table"));

  handlers::DungeonPlaceDoorCommandHandler handler;
  std::string output;
  const absl::Status cli_status =
      handler.Run({"--room=0x36", "--dir=west", "--pos=0", "--type=0x00",
                   ManifestArg(), "--format=json"},
                  &rom_, &output);
  EXPECT_EQ(cli_status.code(), absl::StatusCode::kFailedPrecondition)
      << cli_status;
  EXPECT_THAT(std::string(cli_status.message()),
              HasSubstr("resolves inside a pointer table"));
}

// --- object plans -------------------------------------------------------------
TEST_F(ExpandedCommandsTest, PreviewKeepsProjectCatalogWithoutEmbeddedTable) {
  // A private editor can use a verified catalog from the matching build
  // while the editable image still has no compiled OOSO header.
  zelda3::ExpandedEntityCatalog catalog;
  ASSERT_TRUE(catalog.LoadFromRomBytes(BuildRomBytes()).ok());
  zelda3::ExpandedEntityCatalog::ScopedActiveCatalog active(&catalog);
  Load({}, {{DoorByte1(1, 0), 0}}, /*with_tables=*/false);
  core::HackManifest manifest;
  WriteTextFile(manifest_file_.path, CowManifestJson());
  ASSERT_TRUE(manifest.LoadFromFile(manifest_file_.path.string()).ok());
  const auto original = rom_.vector();
  const auto hash = core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(rom_.data()), rom_.size()));
  const Json object = {{"expanded", "0x001"}, {"x", 8}, {"y", 18}, {"list", 0}};
  const Json plan = {
      {"version", 1},
      {"room", kTestRoom},
      {"rom_sha256", hash},
      {"edits", Json::array({{{"op", "append"}, {"object", object}}})}};
  auto result = handlers::PreviewDungeonRenderObjectPlan(rom_, kTestRoom, plan,
                                                         &manifest);
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_NE(result->rom, nullptr);
  EXPECT_TRUE(rom_.vector() == original);
  auto room = zelda3::LoadRoomFromRom(result->rom.get(), kTestRoom, &catalog);
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  EXPECT_EQ(room.GetTileObjects().front().expanded_id_, 1);
  EXPECT_EQ(room.GetDoors().size(), 1u);
}

TEST_F(ExpandedCommandsTest,
       ObjectPlanAppendsReplacesAndRemovesExpandedRecords) {
  Load({zelda3::RoomObject::MakeExpanded(0x001, 10, 10, /*param=*/4, 0, 0)});
  Persist();
  core::HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromFile(manifest_file_.path.string()).ok());
  const std::string rom_hash =
      core::ComputeSourceArtifactSha256(std::string_view(
          reinterpret_cast<const char*>(rom_.data()), rom_.size()));

  const auto plan_with = [&](Json edits) {
    return Json{{"version", 1},
                {"room", kTestRoom},
                {"rom_sha256", rom_hash},
                {"edits", std::move(edits)}};
  };
  const Json before_record = {
      {"expanded", "0x001"}, {"x", 10},    {"y", 10},
      {"list", 0},           {"param", 4}, {"flags", 0}};

  // Append a second record.
  auto staged = handlers::StageDungeonRenderObjectPlan(
      rom_, kTestRoom,
      plan_with(Json::array({{{"op", "append"},
                              {"object",
                               {{"expanded", "0x001"},
                                {"x", 20},
                                {"y", 20},
                                {"list", 0},
                                {"param", 1},
                                {"flags", 2}}}}})),
      &manifest);
  ASSERT_TRUE(staged.ok()) << staged.status();
  EXPECT_EQ(staged->objects_before, 1);
  EXPECT_EQ(staged->objects_after, 2);
  const zelda3::Room appended =
      zelda3::LoadRoomFromRom(staged->rom.get(), kTestRoom);
  ASSERT_EQ(appended.GetTileObjects().size(), 2u);
  EXPECT_TRUE(appended.GetTileObjects()[1].is_expanded_);
  EXPECT_EQ(appended.GetTileObjects()[1].expanded_flags_, 2);
  EXPECT_EQ(appended.GetTileObjects()[1].size_, 1);

  // Replace guarded by the exact expanded id/param/flags preimage.
  staged = handlers::StageDungeonRenderObjectPlan(
      rom_, kTestRoom,
      plan_with(Json::array({{{"op", "replace"},
                              {"index", 0},
                              {"before", before_record},
                              {"object",
                               {{"expanded", "0x001"},
                                {"x", 10},
                                {"y", 10},
                                {"list", 0},
                                {"param", 0},
                                {"flags", 0}}}}})),
      &manifest);
  ASSERT_TRUE(staged.ok()) << staged.status();
  EXPECT_EQ(zelda3::LoadRoomFromRom(staged->rom.get(), kTestRoom)
                .GetTileObjects()[0]
                .size_,
            0);

  // A stale param in `before` is refused.
  Json stale = before_record;
  stale["param"] = 3;
  staged = handlers::StageDungeonRenderObjectPlan(
      rom_, kTestRoom,
      plan_with(
          Json::array({{{"op", "remove"}, {"index", 0}, {"before", stale}}})),
      &manifest);
  EXPECT_EQ(staged.status().code(), absl::StatusCode::kFailedPrecondition);

  // Remove with the right preimage.
  staged = handlers::StageDungeonRenderObjectPlan(
      rom_, kTestRoom,
      plan_with(Json::array(
          {{{"op", "remove"}, {"index", 0}, {"before", before_record}}})),
      &manifest);
  ASSERT_TRUE(staged.ok()) << staged.status();
  EXPECT_EQ(staged->objects_after, 0);

  // An uncompiled id never reaches the stream.
  staged = handlers::StageDungeonRenderObjectPlan(
      rom_, kTestRoom,
      plan_with(Json::array(
          {{{"op", "append"},
            {"object",
             {{"expanded", "0x003"}, {"x", 20}, {"y", 20}, {"list", 0}}}}})),
      &manifest);
  EXPECT_EQ(staged.status().code(), absl::StatusCode::kFailedPrecondition);
}

// --- dungeon-design-audit -----------------------------------------------------

TEST_F(ExpandedCommandsTest, DesignAuditRunsOnRoomAndReportsFindings) {
  Load({zelda3::RoomObject(0xC0, 62, 0, 0, 0)});  // 4x4 ceiling at x=62.
  handlers::DungeonDesignAuditCommandHandler handler;
  std::string output;
  ASSERT_TRUE(
      handler
          .Run({absl::StrFormat("--room=0x%02X", kTestRoom), "--format=json"},
               &rom_, &output)
          .ok())
      << output;
  const Json report = Json::parse(output).at("Dungeon Design Audit");
  EXPECT_EQ(report.at("rooms_audited"), 1);
  EXPECT_EQ(report.at("rules_run").size(), 8u);
  EXPECT_GE(report.at("error_count").get<int>(), 1);
  bool saw_ceiling = false;
  for (const Json& finding : report.at("findings")) {
    saw_ceiling |= finding.at("rule") == "ceiling_oob_wrap" &&
                   finding.at("room_id_hex") == "0x025";
  }
  EXPECT_TRUE(saw_ceiling) << output;
  EXPECT_GE(report.at("unmodeled_checks").size(), 1u);

  // --rule narrows the run; --only-issues hides clean rooms.
  output.clear();
  ASSERT_TRUE(
      handler
          .Run({"--rooms=0x25,0x26", "--rule=sprite_slot_order_conflict",
                "--only-issues", "--format=json"},
               &rom_, &output)
          .ok())
      << output;
  const Json narrowed = Json::parse(output).at("Dungeon Design Audit");
  EXPECT_EQ(narrowed.at("rules_run").size(), 1u);
  EXPECT_EQ(narrowed.at("finding_count"), 0);
  EXPECT_EQ(narrowed.at("rooms").size(), 0u);
}

TEST_F(ExpandedCommandsTest, DesignAuditValidatesArguments) {
  Load();
  handlers::DungeonDesignAuditCommandHandler handler;
  std::string output;
  EXPECT_FALSE(handler.Run({"--format=json"}, &rom_, &output).ok());
  EXPECT_FALSE(handler
                   .Run({"--room=0x25", "--rule=not_a_rule", "--format=json"},
                        &rom_, &output)
                   .ok());
  EXPECT_FALSE(
      handler.Run({"--room=0xFFF", "--format=json"}, &rom_, &output).ok());
  EXPECT_FALSE(
      handler.Run({"--room=zz", "--format=json"}, &rom_, &output).ok());
}

// --- dungeon-doctor default-scope warning --------------------------------------

TEST_F(ExpandedCommandsTest, DoctorWarnsLoudlyWhenOnlyDefaultRoomsAreChecked) {
  Load();
  DungeonDoctorCommandHandler doctor;
  std::string output;

  testing::internal::CaptureStderr();
  const absl::Status defaulted = doctor.Run({"--format=json"}, &rom_, &output);
  const std::string warning = testing::internal::GetCapturedStderr();
  ASSERT_TRUE(defaulted.ok()) << defaulted;
  EXPECT_THAT(warning, HasSubstr("WARNING"));
  EXPECT_THAT(warning, HasSubstr("without --all or --room"));
  EXPECT_THAT(warning, HasSubstr("0x00..07, 0x20..23, 0x40..43, 0x80..82"));
  EXPECT_THAT(warning, HasSubstr("19 default sample rooms"));
  // The JSON on stdout stays parseable and carries an explicit scope_warning.
  const auto default_json = Json::parse(output, nullptr, false);
  ASSERT_FALSE(default_json.is_discarded()) << output;
  EXPECT_EQ(default_json.value("scope", ""), "default_sample");
  EXPECT_EQ(default_json.value("scope_warning", ""),
            "Checked 19 default sample rooms only; pass --all or --room=<hex> "
            "to validate edited dungeon rooms");

  output.clear();
  testing::internal::CaptureStderr();
  ASSERT_TRUE(doctor.Run({"--room=37", "--format=json"}, &rom_, &output).ok());
  EXPECT_THAT(testing::internal::GetCapturedStderr(),
              testing::Not(HasSubstr("WARNING")));
  const auto single_json = Json::parse(output, nullptr, false);
  ASSERT_FALSE(single_json.is_discarded()) << output;
  EXPECT_EQ(single_json.value("scope", ""), "single_room");
  EXPECT_FALSE(single_json.contains("scope_warning"));
}

TEST_F(ExpandedCommandsTest,
       Room059EditableBaseAgreesWithCompiledCartAndPreservesVanilla) {
  namespace fs = std::filesystem;
  constexpr int kRoom059 = 0x59;
  constexpr uint32_t kRoom059DataPc = 0x061000;

  // Build room $059 with 99 plain 3-byte objects plus the exact 15 tail bytes
  // from Oracle editable base 4848c348 / compiled cart f02c1bf1:
  // 68 68 F7 02 80 | 68 8D F7 02 80 | 68 0C F7 03 80
  std::vector<uint8_t> room59_stream = {0x00, 0x00};
  for (int i = 0; i < 99; ++i) {
    const auto enc = zelda3::RoomObject(0x001, 4, 4, 0).EncodeObjectToBytes();
    room59_stream.insert(room59_stream.end(), {enc.b1, enc.b2, enc.b3});
  }
  const std::vector<uint8_t> tail = {0x68, 0x68, 0xF7, 0x02, 0x80,
                                     0x68, 0x8D, 0xF7, 0x02, 0x80,
                                     0x68, 0x0C, 0xF7, 0x03, 0x80};
  room59_stream.insert(room59_stream.end(), tail.begin(), tail.end());
  room59_stream.insert(room59_stream.end(),
                       {0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF});

  auto make_rom_bytes = [&](bool with_tables) {
    std::vector<uint8_t> bytes = BuildRomBytes({}, {}, with_tables);
    WriteLong24(bytes, kObjectPointerTablePc + kRoom059 * 3,
                PcToSnes(kRoom059DataPc));
    WriteBytes(bytes, kRoom059DataPc, room59_stream);
    return bytes;
  };

  const fs::path root = UniqueTempPath("room059_ooso", "");
  const fs::path sym_bundle = root / "OracleSym.yazeproj";
  const fs::path asm_bundle = root / "OracleAsm.yazeproj";
  const fs::path vanilla_dir = root / "Vanilla";
  fs::create_directories(sym_bundle);
  fs::create_directories(asm_bundle / "compiler-source" / "Dungeons" /
                         "Objects");
  fs::create_directories(vanilla_dir);
  struct Cleanup {
    fs::path dir;
    ~Cleanup() {
      std::error_code ec;
      fs::remove_all(dir, ec);
    }
  } cleanup{root};

  auto write_binary = [](const fs::path& path,
                         const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(out.good());
  };

  const std::vector<uint8_t> editable_bytes = make_rom_bytes(false);
  const std::vector<uint8_t> compiled_bytes = make_rom_bytes(true);

  // 1a. Editable base inside .yazeproj/rom without --project-context, where
  // project.yaze names a .sym file declaring Oracle_OOSO_Header.
  const fs::path sym_rom_path = sym_bundle / "rom";
  write_binary(sym_rom_path, editable_bytes);
  {
    std::ofstream sym_out(sym_bundle / "oos168x.sym");
    sym_out << "73:9000 Oracle_OOSO_Header\n";
    std::ofstream proj_out(sym_bundle / "project.yaze");
    proj_out << "[project]\nname=OracleSym\n"
             << "[files]\nrom_filename=rom\nsymbols_filename=oos168x.sym\n";
  }
  {
    handlers::DungeonDescribeRoomCommandHandler handler;
    std::string output;
    ASSERT_TRUE(handler
                    .Run({"--rom=" + sym_rom_path.string(), "--room=0x59",
                          "--include-objects", "--format=json"},
                         nullptr, &output)
                    .ok())
        << output;
    const Json room = Json::parse(output);
    EXPECT_EQ(room.at("properties").at("object_count"), 102);
    ASSERT_EQ(room.at("objects").size(), 102u);
    EXPECT_EQ(room.at("objects").at(99).at("is_expanded"), true);
    EXPECT_EQ(room.at("objects").at(99).at("expanded_id"), "0x002");
    EXPECT_EQ(room.at("objects").at(100).at("is_expanded"), true);
    EXPECT_EQ(room.at("objects").at(100).at("expanded_id"), "0x002");
    EXPECT_EQ(room.at("objects").at(101).at("is_expanded"), true);
    EXPECT_EQ(room.at("objects").at(101).at("expanded_id"), "0x003");
  }

  // 1b. Editable base with explicit --project-context pointing to a code
  // folder defining OOSO_Header + "OOSO" (no .sym, no expanded_objects.json).
  const fs::path asm_rom_path = asm_bundle / "rom";
  write_binary(asm_rom_path, editable_bytes);
  {
    std::ofstream asm_out(asm_bundle / "compiler-source" / "Dungeons" /
                          "Objects" / "expanded_objects.asm");
    asm_out << "OOSO_Header:\n  db \"OOSO\"\n";
    std::ofstream proj_out(asm_bundle / "project.yaze");
    proj_out << "[project]\nname=OracleAsm\n"
             << "[files]\nrom_filename=rom\ncode_folder=compiler-source\n";
  }
  {
    handlers::DungeonDescribeRoomCommandHandler handler;
    std::string output;
    ASSERT_TRUE(
        handler
            .Run({"--rom=" + asm_rom_path.string(),
                  "--project-context=" + (asm_bundle / "project.yaze").string(),
                  "--room=0x59", "--include-objects", "--format=json"},
                 nullptr, &output)
            .ok())
        << output;
    const Json room = Json::parse(output);
    EXPECT_EQ(room.at("properties").at("object_count"), 102);
    ASSERT_EQ(room.at("objects").size(), 102u);
    EXPECT_EQ(room.at("objects").at(99).at("expanded_id"), "0x002");
    EXPECT_EQ(room.at("objects").at(100).at("expanded_id"), "0x002");
    EXPECT_EQ(room.at("objects").at(101).at("expanded_id"), "0x003");
  }

  // 2. Control: compiled cart with OOSO header unchanged (102 objects).
  {
    Rom compiled_rom;
    ASSERT_TRUE(compiled_rom.LoadFromData(compiled_bytes).ok());
    handlers::DungeonDescribeRoomCommandHandler handler;
    std::string output;
    ASSERT_TRUE(handler
                    .Run({"--room=0x59", "--include-objects", "--format=json"},
                         &compiled_rom, &output)
                    .ok())
        << output;
    const Json room = Json::parse(output);
    EXPECT_EQ(room.at("properties").at("object_count"), 102);
    ASSERT_EQ(room.at("objects").size(), 102u);
    EXPECT_EQ(room.at("objects").at(99).at("expanded_id"), "0x002");
    EXPECT_EQ(room.at("objects").at(100).at("expanded_id"), "0x002");
    EXPECT_EQ(room.at("objects").at(101).at("expanded_id"), "0x003");
  }

  // 3. Control: vanilla ROM without OOSO header or OOSO project stays 3-byte
  // ($F7/$68/$02/$0C/$80 -> 104 objects).
  {
    const fs::path vanilla_rom_path = vanilla_dir / "vanilla.sfc";
    write_binary(vanilla_rom_path, editable_bytes);
    handlers::DungeonDescribeRoomCommandHandler handler;
    std::string output;
    ASSERT_TRUE(handler
                    .Run({"--rom=" + vanilla_rom_path.string(), "--room=0x59",
                          "--include-objects", "--format=json"},
                         nullptr, &output)
                    .ok())
        << output;
    const Json room = Json::parse(output);
    EXPECT_EQ(room.at("properties").at("object_count"), 104);
    ASSERT_EQ(room.at("objects").size(), 104u);
    EXPECT_EQ(room.at("objects").at(99).at("is_expanded"), false);
    EXPECT_EQ(room.at("objects").at(99).at("object_id"), "0x0F7");
    EXPECT_EQ(room.at("objects").at(100).at("object_id"), "0x068");
    EXPECT_EQ(room.at("objects").at(101).at("object_id"), "0x002");
    EXPECT_EQ(room.at("objects").at(102).at("object_id"), "0x00C");
    EXPECT_EQ(room.at("objects").at(103).at("object_id"), "0x080");
  }
}

}  // namespace
}  // namespace yaze::cli
