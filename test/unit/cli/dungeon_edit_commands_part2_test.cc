#include "unit/cli/dungeon_edit_commands_test_support.h"

#include "absl/cleanup/cleanup.h"
#include "hacks/oracle/dungeon_object_label.h"
#include "oracle_rom_fixture.h"
#include "unique_temp_path.h"

namespace yaze::cli {
namespace {

using namespace dungeon_edit_test_support;

TEST(DungeonEditCommandsTest, PlaceSpriteRejectsInvalidX) {
  handlers::DungeonPlaceSpriteCommandHandler handler;
  std::string output;
  const auto status = handler.Run({"--mock-rom", "--room=0x77", "--id=0xA3",
                                   "--x=nope", "--y=21", "--format=json"},
                                  nullptr, &output);

  ExpectInvalidArgument(status, "Invalid integer for '--x'");
}

TEST(DungeonEditCommandsTest, PlaceSpriteRejectsInvalidSubtype) {
  handlers::DungeonPlaceSpriteCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--mock-rom", "--room=0x77", "--id=0xA3", "--x=16", "--y=21",
                   "--subtype=nope", "--format=json"},
                  nullptr, &output);

  ExpectInvalidArgument(status, "Invalid integer for '--subtype'");
}

TEST(DungeonEditCommandsTest, RemoveSpriteRejectsInvalidIndex) {
  handlers::DungeonRemoveSpriteCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--mock-rom", "--room=0x77", "--index=nope", "--format=json"}, nullptr,
      &output);

  ExpectInvalidArgument(status, "Invalid integer for '--index'");
}

TEST(DungeonEditCommandsTest, RemoveSpriteRejectsMixedSelectors) {
  handlers::DungeonRemoveSpriteCommandHandler handler;
  std::string output;
  const auto status = handler.Run({"--mock-rom", "--room=0x77", "--index=1",
                                   "--x=10", "--y=5", "--format=json"},
                                  nullptr, &output);

  ExpectInvalidArgument(status, "Use either --index or --x/--y");
}

TEST(DungeonEditCommandsTest, RemoveSpriteRejectsPartialCoordinates) {
  handlers::DungeonRemoveSpriteCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--mock-rom", "--room=0x77", "--x=10", "--format=json"},
                  nullptr, &output);

  ExpectInvalidArgument(status, "Both --x and --y are required");
}

TEST(DungeonEditCommandsTest, RemoveSpriteRejectsOutOfRangeCoordinates) {
  handlers::DungeonRemoveSpriteCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--mock-rom", "--room=0x77", "--x=99", "--y=0", "--format=json"},
      nullptr, &output);

  ExpectInvalidArgument(status, "X must be 0-31");
}

TEST(DungeonEditCommandsTest, RemoveObjectRejectsInvalidIndex) {
  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--mock-rom", "--room=0x00", "--index=nope",
                   "--expect-id=0x031", "--expect-x=1", "--expect-y=2",
                   "--expect-size=6", "--expect-layer=0", "--format=json"},
                  nullptr, &output);

  ExpectInvalidArgument(status, "Invalid integer for '--index'");
}

TEST(DungeonEditCommandsTest, RemoveObjectRejectsGuardMismatch) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--index=0", "--expect-id=0x032",
                   "--expect-x=1", "--expect-y=2", "--expect-size=6",
                   "--expect-layer=0", "--write", "--format=json"},
                  &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Object guard mismatch at index 0"));
  const auto result = ExpectRomFailedClosed(output, rom, baseline);
  // The guard runs before any structured removal report is opened.
  EXPECT_FALSE(result.contains("Remove Object"));
}

TEST(DungeonEditCommandsTest, RemoveObjectRejectsStatefulChest) {
  Rom rom;
  InitializeStatefulChestObjectRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  // Derive the guards from the loaded room so the rejection can only come from
  // the chest guard, never from an incidental identity mismatch.
  const zelda3::Room room = zelda3::LoadRoomFromRom(&rom, 0);
  ASSERT_EQ(room.GetTileObjects().size(), 2u);
  const auto& chest = room.GetTileObjects()[1];
  ASSERT_TRUE(zelda3::UsesRoomObjectStream(chest));
  ASSERT_TRUE((chest.options() & zelda3::ObjectOption::Chest) !=
              zelda3::ObjectOption::Nothing);

  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--index=1",
                   absl::StrFormat("--expect-id=0x%03X", chest.id_),
                   absl::StrFormat("--expect-x=%d", chest.x()),
                   absl::StrFormat("--expect-y=%d", chest.y()),
                   absl::StrFormat("--expect-size=%d", chest.size_),
                   absl::StrFormat("--expect-layer=%d", chest.GetLayerValue()),
                   "--write", "--format=json"},
                  &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("requires coordinated chest-table editing"));
  const auto result = ExpectRomFailedClosed(output, rom, baseline);
  EXPECT_FALSE(result.contains("Remove Object"));
}

TEST(DungeonEditCommandsTest, RemoveObjectIndexExcludesTableBackedObjects) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  // The room holds three stream objects plus one table-backed torch, which the
  // command's stream index must never be able to address.
  const zelda3::Room room = zelda3::LoadRoomFromRom(&rom, 0);
  ASSERT_EQ(room.GetTileObjects().size(), 4u);
  const auto& torch = room.GetTileObjects()[3];
  ASSERT_FALSE(zelda3::UsesRoomObjectStream(torch));

  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  // Asking for the torch's own vector index and exact identity still fails as
  // an out-of-range stream index.
  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string torch_output;
  const absl::Status torch_status =
      handler.Run({"--room=0x00", "--index=3",
                   absl::StrFormat("--expect-id=0x%03X", torch.id_),
                   absl::StrFormat("--expect-x=%d", torch.x()),
                   absl::StrFormat("--expect-y=%d", torch.y()),
                   absl::StrFormat("--expect-size=%d", torch.size_),
                   absl::StrFormat("--expect-layer=%d", torch.GetLayerValue()),
                   "--write", "--format=json"},
                  &rom, &torch_output);

  EXPECT_TRUE(absl::IsOutOfRange(torch_status)) << torch_status;
  EXPECT_THAT(std::string(torch_status.message()),
              HasSubstr("Object index 3 out of range (room has 3 objects)"));
  const auto torch_result = ExpectRomFailedClosed(torch_output, rom, baseline);
  EXPECT_FALSE(torch_result.contains("Remove Object"));

  // The last addressable stream index still resolves to the last stream
  // object, proving the exclusion is not an off-by-one.
  std::string last_output;
  const absl::Status last_status = handler.Run(
      {"--room=0x00", "--index=2", "--expect-id=0xF92", "--expect-x=3",
       "--expect-y=4", "--expect-size=8", "--expect-layer=2", "--format=json"},
      &rom, &last_output);

  ASSERT_TRUE(last_status.ok()) << last_status;
  const auto last_result = nlohmann::json::parse(last_output);
  const auto& removal = last_result.at("Remove Object");
  EXPECT_EQ(removal.at("object_id"), "0xF92");
  EXPECT_EQ(removal.at("objects_before"), 3);
  EXPECT_EQ(removal.at("objects_after"), 2);
  EXPECT_EQ(removal.at("mode"), "dry-run");
  EXPECT_EQ(removal.at("preflight_status"), "success");
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     RemoveObjectManifestConflictFailsClosedWithBalancedJson) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path,
                         /*protect_allocation=*/true);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-id=0x031", "--expect-x=1",
       "--expect-y=2", "--expect-size=6", "--expect-layer=0",
       "--manifest=" + manifest_cleanup.file_path.string(), "--write",
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Write conflict with Hack Manifest"));

  // The preflight failure happens after the removal report is opened, so the
  // nested object must still be closed for the JSON to stay parseable.
  const auto result = ExpectRomFailedClosed(output, rom, baseline);
  ASSERT_TRUE(result.contains("Remove Object"));
  const auto& removal = result.at("Remove Object");
  EXPECT_EQ(removal.at("allocator_capability"), "copy_on_write");
  EXPECT_EQ(removal.at("manifest_write_policy"), "block");
  EXPECT_EQ(removal.at("objects_before"), 3);
  EXPECT_EQ(removal.at("objects_after"), 2);
  EXPECT_EQ(removal.at("mode"), "write");
  EXPECT_EQ(removal.at("preflight_status"), "failed");
  EXPECT_THAT(removal.at("preflight_error").get<std::string>(),
              HasSubstr("Write conflict with Hack Manifest"));
  EXPECT_FALSE(removal.contains("write_status"));
  EXPECT_FALSE(removal.contains("save_status"));
}

TEST(DungeonEditCommandsTest, RemoveObjectDryRunPreflightsAndPreservesRom) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-id=0x031", "--expect-x=1",
       "--expect-y=2", "--expect-size=6", "--expect-layer=0", "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output);
  const auto& removal = result.at("Remove Object");
  EXPECT_EQ(removal.at("object_id"), "0x031");
  EXPECT_EQ(removal.at("objects_before"), 3);
  EXPECT_EQ(removal.at("objects_after"), 2);
  EXPECT_EQ(removal.at("mode"), "dry-run");
  EXPECT_EQ(removal.at("preflight_status"), "success");
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest, RemoveObjectWriteSavesAndReopens) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());

  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--index=0", "--expect-id=0x031",
                   "--expect-x=1", "--expect-y=2", "--expect-size=6",
                   "--expect-layer=0", "--write", "--format=json"},
                  &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_status\": \"saved\""));
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 1);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0);
  ASSERT_EQ(room.GetTileObjects().size(), 3u);
  EXPECT_EQ(room.GetTileObjects()[0].id_, 0x112);
  EXPECT_EQ(room.GetTileObjects()[1].id_, 0xF92);
}

TEST(DungeonEditCommandsTest, PlaceObjectRejectsInvalidSize) {
  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--mock-rom", "--room=0x98", "--id=0x0031", "--x=1", "--y=2",
                   "--size=nope", "--format=json"},
                  nullptr, &output);

  ExpectInvalidArgument(status, "Invalid integer for '--size'");
}

TEST(DungeonEditCommandsTest, PlaceObjectPreservesOmittedType1Size) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--room=0x00", "--id=0x031", "--x=1", "--y=2", "--format=json"}, &rom,
      &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output);
  const auto& placement = result.at("Place Object");
  EXPECT_EQ(placement.at("size"), 0);
  EXPECT_EQ(placement.at("preflight_status"), "success");
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest, PlaceObjectDefaultsOmittedType2Size) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--room=0x00", "--id=0x100", "--x=1", "--y=2", "--format=json"}, &rom,
      &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output);
  const auto& placement = result.at("Place Object");
  EXPECT_EQ(placement.at("size"), 0);
  EXPECT_EQ(placement.at("preflight_status"), "success");
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest, PlaceObjectDefaultsOmittedType3Size) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  WriteLong(&rom, zelda3::kChestsDataPointer1, PcToSnes(kChestTableDataPc));
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--room=0x00", "--id=0xF99", "--x=1", "--y=2",
                   "--chest-item=0x33", "--format=json"},
                  &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output);
  const auto& placement = result.at("Place Object");
  EXPECT_EQ(placement.at("size"), 6);
  EXPECT_EQ(placement.at("preflight_status"), "success");
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest, PlaceObjectRejectsNoncanonicalFixedSize) {
  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--mock-rom", "--room=0x98", "--id=0xF99", "--x=1", "--y=2",
                   "--size=0", "--format=json"},
                  nullptr, &output);

  ExpectInvalidArgument(status,
                        "Size 0 is not encodable for object 0xF99; expected 6");
}

TEST(DungeonEditCommandsTest, PlaceObjectRejectsRoomIdOutOfRange) {
  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status = handler.Run({"--mock-rom", "--room=0x200", "--id=0x0031",
                                   "--x=1", "--y=2", "--format=json"},
                                  nullptr, &output);

  ExpectInvalidArgument(status, "Room ID out of range");
}

TEST(DungeonEditCommandsTest,
     DescribeChestUsesReceiptNamesAndReportsProvenance) {
  for (const auto& [id, name] : std::vector<std::pair<uint8_t, std::string>>{
           {0x00, "Fighter Sword"},
           {0x1B, "Power Glove"},
           {0x24, "Small Key"},
           {0x25, "Compass"},
           {0x32, "Big Key"},
           {0x3A, "Tossed Bow"},
           {0xFF, "Unknown item FF"}}) {
    SCOPED_TRACE(static_cast<int>(id));
    Rom rom;
    InitializeStatefulChestObjectRom(&rom);
    rom.mutable_data()[kChestTableDataPc + 2] = id;
    rom.set_dirty(false);
    const auto before = rom.vector();
    handlers::DungeonDescribeRoomCommandHandler handler;
    std::string output;
    ASSERT_TRUE(
        handler.Run({"--room=0x00", "--format=json"}, &rom, &output).ok());
    const auto result = nlohmann::json::parse(output);
    ASSERT_EQ(result.at("chests").size(), 1u);
    EXPECT_EQ(result.at("chests")[0].at("item_name"), name);
    EXPECT_EQ(result.at("chests")[0].at("item_name_source"),
              id == 0xFF ? "unknown" : "vanilla_receipt");
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest, StaircaseReportIsOptInAndReadOnly) {
  Rom rom;
  InitializeStatefulChestObjectRom(&rom);
  auto room = zelda3::LoadRoomHeaderFromRom(&rom, 0);
  const int layout_pc = SnesToPc(zelda3::kRoomLayoutPointers[room.layout_id()]);
  rom.mutable_data()[layout_pc] = 0xFF;
  rom.mutable_data()[layout_pc + 1] = 0xFF;
  // Replace the first object with a spiral stair; preserve stream delimiters.
  const auto encoded =
      zelda3::RoomObject(0x138, 10, 10, 0).EncodeObjectToBytes();
  rom.mutable_data()[kObjectDataPc + 2] = encoded.b1;
  rom.mutable_data()[kObjectDataPc + 3] = encoded.b2;
  rom.mutable_data()[kObjectDataPc + 4] = encoded.b3;
  // Give the stair an installed OOSS v1 dispatcher. The legacy header byte
  // stays zero, while the one override row sends room zero to staged $12F.
  auto& bytes = rom.mutable_vector();
  bytes.resize(0x400000);
  auto put = [&](size_t offset, std::initializer_list<uint8_t> data) {
    std::copy(data.begin(), data.end(), bytes.begin() + offset);
  };
  put(0xC3D0, {0x22, 0x0c, 0x9e, 0x6c, 0xea, 0xea});
  put(0x361E00, {'O', 'O', 'S', 'S', 1, 0, 1, 0, 0xca, 0x9e, 0x6c, 0});
  put(0x361E56, {0xbf, 0xca, 0x9e, 0x6c});
  put(0x361E66, {0xdf, 0xcc, 0x9e, 0x6c});
  put(0x361E6E, {0xbf, 0xcd, 0x9e, 0x6c});
  put(0x361ECA, {0, 0, 1, 0x2f, 1, 0xff, 0xff});
  put(0x110000 + 2 * 0x12f, {0, 0x80});
  rom.set_dirty(false);
  const auto before = rom.vector();
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  ASSERT_TRUE(handler
                  .Run({"--room=0x00", "--include-staircase-resolution",
                        "--format=json"},
                       &rom, &output)
                  .ok());
  const auto detailed = nlohmann::json::parse(output);
  const auto& stair = detailed.at("staircases").at(0);
  EXPECT_EQ(stair.at("label"), "To 0x12F");
  EXPECT_EQ(stair.at("destination_room"), "0x12F");
  EXPECT_EQ(stair.at("vanilla_destination_room"), "0x000");
  EXPECT_EQ(stair.at("destination_source"), "ooss_override");
  const auto& report = detailed.at("staircase_resolution");
  EXPECT_EQ(report.at("model"), "vanilla_collision_preview");
  EXPECT_FALSE(report.at("runtime_qualified").get<bool>());
  ASSERT_EQ(report.at("objects").size(), 1u);
  EXPECT_EQ(report.at("objects")[0].at("vanilla_slot"), 0);
  EXPECT_EQ(report.at("objects")[0].at("status"), "resolved");
  ASSERT_TRUE(
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output).ok());
  const auto basic = nlohmann::json::parse(output);
  EXPECT_FALSE(basic.contains("staircase_resolution"));
  EXPECT_EQ(basic.at("staircases"), detailed.at("staircases"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());

  // A broken dispatcher still exposes the vanilla candidate, but it must not
  // appear as the label or the usable destination.
  put(0xC3D0, {0, 0, 0, 0, 0, 0});
  ASSERT_TRUE(
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output).ok());
  const auto unknown = nlohmann::json::parse(output).at("staircases").at(0);
  EXPECT_EQ(unknown.at("label"), "Unresolved stair");
  EXPECT_EQ(unknown.at("status"), "unsupported_dispatch");
  EXPECT_EQ(unknown.at("vanilla_destination_room"), "0x000");
  EXPECT_FALSE(unknown.contains("destination_room"));
}

TEST(DungeonEditCommandsTest, ChestReadbackHonorsExplicitProjectReceiptLabel) {
  zelda3::ResourceLabelProvider::ProjectLabels labels;
  labels["item_receipt"]["0x3A"] = "Wolf Mask";
  struct ResetLabels {
    ~ResetLabels() { zelda3::GetResourceLabels().SetProjectLabels(nullptr); }
  } reset;
  zelda3::GetResourceLabels().SetProjectLabels(&labels);
  Rom rom;
  InitializeStatefulChestObjectRom(&rom);
  rom.mutable_data()[kChestTableDataPc + 2] = 0x3A;
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  ASSERT_TRUE(
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output).ok());
  const auto result = nlohmann::json::parse(output);
  EXPECT_EQ(result.at("chests")[0].at("item_id"), "0x3A");
  EXPECT_EQ(result.at("chests")[0].at("item_name"), "Wolf Mask");
  EXPECT_EQ(result.at("chests")[0].at("item_name_source"), "project");
}

TEST(DungeonEditCommandsTest, ChestSummaryCountsReceiptZeroAsReward) {
  Rom rom;
  InitializeStatefulChestObjectRom(&rom);
  rom.mutable_data()[zelda3::kChestsLengthPointer] = 6;
  for (int i = 0; i < 6; ++i)
    rom.mutable_data()[kChestTableDataPc + i] = 0;
  rom.set_dirty(false);
  const auto before = rom.vector();
  handlers::DungeonListChestsCommandHandler handler;
  std::string output;
  ASSERT_TRUE(
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output).ok());
  const auto result = nlohmann::json::parse(output).at("Dungeon Chests");
  EXPECT_EQ(result.at("summary").at("unique_items"), 1);
  const auto& duplicates = result.at("summary").at("duplicate_items");
  ASSERT_EQ(duplicates.size(), 1u);
  EXPECT_EQ(duplicates[0].at("item_name"), "Fighter Sword");
  EXPECT_EQ(duplicates[0].at("count"), 2);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, PotReadbackKeepsOddRowBitOutOfXCoordinate) {
  Rom rom;
  InitializePotItemRom(&rom);
  rom.mutable_data()[kPotDataPc] = 0xCE;
  rom.mutable_data()[kPotDataPc + 1] = 0x04;
  rom.set_dirty(false);
  const auto before = rom.vector();
  handlers::DungeonListPotItemsCommandHandler handler;
  std::string output;
  ASSERT_TRUE(
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output).ok());
  const auto result = nlohmann::json::parse(output).at("Dungeon Pot Items");
  EXPECT_EQ(result.at("items")[0].at("position"), "0x04CE");
  EXPECT_EQ(result.at("items")[0].at("tile_x"), 39);
  EXPECT_EQ(result.at("items")[0].at("tile_y"), 9);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     DescribeRoomWithoutObjectsFlagPreservesLegacyShapeAndCount) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output);
  EXPECT_FALSE(result.contains("objects"));
  EXPECT_FALSE(result.contains("staircase_resolution"));
  EXPECT_FALSE(result.contains("inspection"));
  EXPECT_FALSE(result.contains("pot_items"));
  // The legacy count includes the synthesized lightable-torch table object.
  EXPECT_EQ(result.at("properties").at("object_count"), 4);
  ASSERT_EQ(result.at("doors").size(), 1u);
  EXPECT_EQ(result.at("doors").at(0).at("index"), 0);
  EXPECT_EQ(result.at("doors").at(0).at("type_id"), "0x04");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     DescribeRoomIncludesEncodedObjectsInStreamOrderAndIsReadOnly) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--include-objects", "--format=json"}, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output);
  const auto& objects = result.at("objects");
  ASSERT_EQ(objects.size(), 3u);
  EXPECT_EQ(result.at("properties").at("object_count"), objects.size());

  EXPECT_EQ(objects.at(0).at("object_id"), "0x031");
  EXPECT_EQ(objects.at(0).at("subtype"), 1);
  EXPECT_EQ(objects.at(0).at("x"), 1);
  EXPECT_EQ(objects.at(0).at("y"), 2);
  EXPECT_EQ(objects.at(0).at("size"), 6);
  EXPECT_EQ(objects.at(0).at("stream_index"), 0);
  EXPECT_EQ(objects.at(0).at("entity_kind"), "room_object");
  EXPECT_EQ(objects.at(0).at("coordinate_space"), "room_tile8");
  EXPECT_EQ(objects.at(0).at("name_source"), "vanilla_object_catalog");
  EXPECT_FALSE(objects.at(0).at("name").get<std::string>().empty());

  EXPECT_EQ(objects.at(1).at("object_id"), "0x112");
  EXPECT_EQ(objects.at(1).at("subtype"), 2);
  EXPECT_EQ(objects.at(1).at("x"), 17);
  EXPECT_EQ(objects.at(1).at("y"), 34);
  EXPECT_EQ(objects.at(1).at("size"), 0);
  EXPECT_EQ(objects.at(1).at("stream_index"), 1);

  EXPECT_EQ(objects.at(2).at("object_id"), "0xF92");
  EXPECT_EQ(objects.at(2).at("subtype"), 3);
  EXPECT_EQ(objects.at(2).at("x"), 3);
  EXPECT_EQ(objects.at(2).at("y"), 4);
  EXPECT_EQ(objects.at(2).at("size"), 8);
  EXPECT_EQ(objects.at(2).at("stream_index"), 2);

  // The table-backed torch is intentionally absent, while the door parsed
  // from the encoded stream remains available through the existing array.
  ASSERT_EQ(result.at("doors").size(), 1u);
  const auto& door = result.at("doors").at(0);
  EXPECT_EQ(door.at("entity_kind"), "door");
  EXPECT_EQ(door.at("bounds_px").at("coordinate_space"), "room_pixels");
  EXPECT_EQ(door.at("bounds_px").at("x"), door.at("tile_x").get<int>() * 8);
  // This fixture's south door is drawn one tile below its encoded anchor.
  // Scene overlays need the render bounds, not anchor * 8 on every axis.
  EXPECT_EQ(door.at("tile_y"), 26);
  EXPECT_EQ(door.at("bounds_px").at("y"), 216);
  EXPECT_GT(door.at("bounds_px").at("width").get<int>(), 0);
  EXPECT_GT(door.at("bounds_px").at("height").get<int>(), 0);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest, ExportRoomPreservesCompleteObjectStream) {
  const auto fixture = test::FindOracleRomFixture();
  if (fixture.empty())
    GTEST_SKIP() << "Oracle room fixture required";
  const auto root = test::UniqueTempPath("room_export");
  ASSERT_TRUE(std::filesystem::create_directories(root));
  const absl::Cleanup cleanup = [&] {
    std::filesystem::remove_all(root);
  };
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(fixture).ok());
  const auto before = rom.vector();
  const auto target = root / "room.bin";
  handlers::DungeonExportRoomCommandHandler handler;
  std::string text;
  auto run = [&](const std::filesystem::path& out) {
    return handler.Run({"--room=0x28", "--objects-out=" + out.string(),
                        "--include-relationships", "--format=json"},
                       &rom, &text);
  };
  const auto status = run(target);
  ASSERT_TRUE(status.ok()) << status;
  const auto doc = nlohmann::json::parse(text);
  const auto& inspection = doc.at("inspection");
  EXPECT_EQ(doc.at("objects_sha256"), inspection.at("object_stream_sha256"));
  const auto start = std::stoul(
      inspection.at("object_stream_pc").get<std::string>(), nullptr, 16);
  const auto exported = ReadFile(target);
  ASSERT_EQ(exported.size(), doc.at("objects_bytes").get<size_t>());
  ASSERT_GT(exported.size(), 8u);
  ASSERT_LE(start + exported.size(), before.size());
  EXPECT_TRUE(
      std::equal(exported.begin(), exported.end(), before.begin() + start));
  EXPECT_FALSE(run(root / "invalid.sfc").ok());
  EXPECT_FALSE(std::filesystem::exists(root / "invalid.sfc"));
  EXPECT_FALSE(run(target).ok());
  EXPECT_EQ(ReadFile(target), exported);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest, KeyBlockLabelRequiresBoundOracleProject) {
  const auto root = test::UniqueTempPath("key_block_label");
  ASSERT_TRUE(std::filesystem::create_directories(root));
  const absl::Cleanup cleanup = [&] {
    std::filesystem::remove_all(root);
  };
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  const auto encoded =
      zelda3::RoomObject(0xF98, 52, 42, 2).EncodeObjectToBytes();
  rom.mutable_data()[kObjectDataPc + 2] = encoded.b1;
  rom.mutable_data()[kObjectDataPc + 3] = encoded.b2;
  rom.mutable_data()[kObjectDataPc + 4] = encoded.b3;
  const auto before = rom.vector();
  rom.set_filename((root / "rom").string());
  WriteRomFile(rom, root / "rom");
  rom.set_dirty(false);
  project::YazeProject project;
  project.name = "Oracle of Secrets";
  project.filepath = (root / "project.yaze").string();
  project.rom_filename = rom.filename();
  project.hack_manifest_file = (root / "manifest.json").string();
  const std::string manifest =
      R"({"manifest_version":3,"hack_name":"Oracle of Secrets"})";
  std::ofstream(project.hack_manifest_file) << manifest;
  ASSERT_TRUE(project.Save().ok());

  const auto resolve = [&](int id, int room) {
    return zelda3::ResolveDungeonObjectLabel(id, room, &project, &rom);
  };
  EXPECT_EQ(resolve(0xF98, 0x48).name, "Big key lock");
  ASSERT_TRUE(project.hack_manifest.LoadFromString(manifest).ok());
  EXPECT_EQ(resolve(0xF98, 0x48).name, "Small Key Block");
  EXPECT_THAT(resolve(0xF98, 0x65).interaction,
              testing::HasSubstr("spends no key"));
  EXPECT_EQ(resolve(0xFB1, 0x48).name, zelda3::GetObjectName(0xFB1));
  EXPECT_EQ(resolve(0xFB1, 0x48).interaction, nullptr);
  project.rom_filename = (root / "unrelated.sfc").string();
  EXPECT_EQ(resolve(0xF98, 0x48).name, "Big key lock");

  for (const std::string flag : {"--project=", "--project-context=", ""}) {
    handlers::DungeonDescribeRoomCommandHandler handler;
    std::vector<std::string> args = {"--room=0", "--include-objects",
                                     "--format=json"};
    if (!flag.empty())
      args.push_back(flag + project.filepath);
    std::string output;
    const auto status = handler.Run(args, &rom, &output);
    ASSERT_TRUE(status.ok()) << status;
    const auto obj = nlohmann::json::parse(output).at("objects").at(0);
    ASSERT_EQ(obj.at("object_id"), "0xF98");
    EXPECT_EQ(obj.at("name"),
              flag.empty() ? "Big key lock" : "Small Key Block");
    EXPECT_EQ(obj.at("name_source"), flag.empty() ? "vanilla_object_catalog"
                                                  : "oracle_project_keyblock");
    EXPECT_EQ(obj.contains("interaction_note"), !flag.empty());
  }
  handlers::DungeonExportRoomCommandHandler export_room;
  std::string output;
  EXPECT_FALSE(export_room
                   .Run({"--room=0x48", "--project=one.yaze",
                         "--project-context=other.yaze"},
                        &rom, &output)
                   .ok());
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(root / "rom"), before);
}

TEST(DungeonEditCommandsTest, DescribeRoomKeepsUnicodeObjectNames) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  const auto encoded =
      zelda3::RoomObject(0x005, 45, 35, 0).EncodeObjectToBytes();
  rom.mutable_data()[kObjectDataPc + 2] = encoded.b1;
  rom.mutable_data()[kObjectDataPc + 3] = encoded.b2;
  rom.mutable_data()[kObjectDataPc + 4] = encoded.b3;
  const auto before = rom.vector();
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  ASSERT_TRUE(handler
                  .Run({"--room=0x00", "--include-objects", "--format=json"},
                       &rom, &output)
                  .ok());
  const auto result = nlohmann::json::parse(output);
  EXPECT_EQ(result.at("objects").at(0).at("name"), "Wall columns (north) ↔");
  EXPECT_EQ(rom.vector(), before);
}

// Room $AF's 0x121 barrels were once reported as "ice pillars" because this
// list printed ids without names.
TEST(DungeonEditCommandsTest, ListObjectsNamesEveryObject) {
  const auto root = test::UniqueTempPath("list_objects_names");
  ASSERT_TRUE(std::filesystem::create_directories(root));
  const absl::Cleanup cleanup = [&] {
    std::filesystem::remove_all(root);
  };
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  const auto barrel =
      zelda3::RoomObject(0x121, 50, 20, 0).EncodeObjectToBytes();
  rom.mutable_data()[kObjectDataPc + 2] = barrel.b1;
  rom.mutable_data()[kObjectDataPc + 3] = barrel.b2;
  rom.mutable_data()[kObjectDataPc + 4] = barrel.b3;
  const auto before = rom.vector();

  const auto list = [&](std::vector<std::string> args) {
    handlers::DungeonListObjectsCommandHandler handler;
    args.insert(args.begin(), {"--room=0x00", "--format=json"});
    std::string output;
    const auto status = handler.Run(args, &rom, &output);
    EXPECT_TRUE(status.ok()) << status;
    return status.ok()
               ? nlohmann::json::parse(output).at("Dungeon Room Objects")
               : nlohmann::json();
  };
  const auto find = [](const nlohmann::json& objects, int id) {
    for (const auto& object : objects) {
      if (object.at("id") == id)
        return object;
    }
    return nlohmann::json();
  };

  const auto plain = list({});
  ASSERT_TRUE(plain.contains("objects"));
  EXPECT_FALSE(plain.contains("object_labels"));
  for (const auto& object : plain.at("objects")) {
    EXPECT_FALSE(object.at("name").get<std::string>().empty()) << object;
    EXPECT_TRUE(object.contains("name_source")) << object;
    EXPECT_TRUE(object.contains("id_hex")) << object;  // existing field kept
  }
  const auto barrel_entry = find(plain.at("objects"), 0x121);
  ASSERT_FALSE(barrel_entry.is_null());
  EXPECT_EQ(barrel_entry.at("name"), "Barrel");
  EXPECT_EQ(barrel_entry.at("name_source"), "vanilla");
  EXPECT_FALSE(barrel_entry.contains("vanilla_name"));
  EXPECT_EQ(find(plain.at("objects"), 0x112).at("name"),
            zelda3::FindVanillaObjectName(0x112));
  EXPECT_EQ(find(plain.at("objects"), 0xF92).at("name"),
            zelda3::FindVanillaObjectName(0xF92));
  const auto torch = find(plain.at("objects"), 0x150);
  if (!torch.is_null()) {
    EXPECT_EQ(torch.at("name"), "Lightable torch");
  }

  // A project table renames a repurposed vanilla id and keeps the vanilla
  // name beside it.
  const auto labels = root / "object_labels.json";
  std::ofstream(labels)
      << R"({"schema_version":1,"objects":[{"id":"0x112","name":"Hack pot"}]})";
  const auto labeled = list({"--object-labels=" + labels.string()});
  EXPECT_EQ(labeled.at("object_labels"), labels.string());
  const auto renamed = find(labeled.at("objects"), 0x112);
  EXPECT_EQ(renamed.at("name"), "Hack pot");
  EXPECT_EQ(renamed.at("name_source"), "custom");
  EXPECT_EQ(renamed.at("vanilla_name"), zelda3::FindVanillaObjectName(0x112));
  EXPECT_EQ(find(labeled.at("objects"), 0x121).at("name_source"), "vanilla");

  // describe-room uses the same table under its own name_source vocabulary.
  handlers::DungeonDescribeRoomCommandHandler describe;
  std::string output;
  ASSERT_TRUE(describe
                  .Run({"--room=0x00", "--include-objects", "--format=json",
                        "--object-labels=" + labels.string()},
                       &rom, &output)
                  .ok());
  const auto described = nlohmann::json::parse(output).at("objects");
  EXPECT_EQ(described.at(0).at("name"), "Barrel");
  EXPECT_EQ(described.at(0).at("name_source"), "vanilla_object_catalog");
  EXPECT_EQ(described.at(1).at("name"), "Hack pot");
  EXPECT_EQ(described.at(1).at("name_source"), "project_object_labels");
  EXPECT_EQ(described.at(1).at("vanilla_name"),
            zelda3::FindVanillaObjectName(0x112));

  // A table found next to --manifest is used without --object-labels.
  std::filesystem::create_directories(root / "Data/dungeons");
  std::filesystem::copy_file(labels, root / "Data/dungeons/object_labels.json");
  std::filesystem::create_directories(root / "Roms");
  std::ofstream(root / "Roms/hack_manifest.json")
      << R"({"manifest_version":3,"hack_name":"Test Hack"})";
  const auto discovered =
      list({"--manifest=" + (root / "Roms/hack_manifest.json").string()});
  EXPECT_EQ(find(discovered.at("objects"), 0x112).at("name"), "Hack pot");

  // A missing explicit table is an error, not a silent vanilla fallback.
  handlers::DungeonListObjectsCommandHandler handler;
  EXPECT_FALSE(handler
                   .Run({"--room=0x00", "--format=json",
                         "--object-labels=" + (root / "missing").string()},
                        &rom, &output)
                   .ok());
  EXPECT_EQ(rom.vector(), before);
}

// A broken table found by discovery must not stop a read-only listing; the
// same file passed explicitly is an error.
TEST(DungeonEditCommandsTest, DiscoveredMalformedObjectLabelsWarnAndFallBack) {
  const auto root = test::UniqueTempPath("list_objects_bad_labels");
  ASSERT_TRUE(std::filesystem::create_directories(root / "Data/dungeons"));
  ASSERT_TRUE(std::filesystem::create_directories(root / "Roms"));
  const absl::Cleanup cleanup = [&] {
    std::filesystem::remove_all(root);
  };
  const auto labels = root / "Data/dungeons/object_labels.json";
  std::ofstream(labels) << R"({"objects": [{"id": "0x112"}]})";
  const auto manifest = root / "Roms/hack_manifest.json";
  std::ofstream(manifest) << R"({"manifest_version":3,"hack_name":"Test"})";
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);

  handlers::DungeonListObjectsCommandHandler list;
  std::string output;
  const auto status = list.Run(
      {"--room=0x00", "--format=json", "--manifest=" + manifest.string()}, &rom,
      &output);
  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output).at("Dungeon Room Objects");
  EXPECT_FALSE(result.contains("object_labels"));
  EXPECT_THAT(result.at("object_labels_warning").get<std::string>(),
              testing::HasSubstr(labels.string()));
  for (const auto& object : result.at("objects")) {
    if (object.at("id") == 0x112) {
      EXPECT_EQ(object.at("name"), zelda3::FindVanillaObjectName(0x112));
      EXPECT_EQ(object.at("name_source"), "vanilla");
    }
  }

  handlers::DungeonDescribeRoomCommandHandler describe;
  ASSERT_TRUE(describe
                  .Run({"--room=0x00", "--include-objects", "--format=json",
                        "--manifest=" + manifest.string()},
                       &rom, &output)
                  .ok());
  EXPECT_TRUE(nlohmann::json::parse(output).contains("object_labels_warning"));

  handlers::DungeonListObjectsCommandHandler explicit_list;
  EXPECT_FALSE(explicit_list
                   .Run({"--room=0x00", "--format=json",
                         "--object-labels=" + labels.string()},
                        &rom, &output)
                   .ok());
}

TEST(DungeonEditCommandsTest, SetCollisionTileRejectsRoomIdOutOfRange) {
  handlers::DungeonSetCollisionTileCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--mock-rom", "--room=0x200", "--tiles=10,5,0xB7", "--format=json"},
      nullptr, &output);

  ExpectInvalidArgument(status, "Room ID out of range");
}

TEST(DungeonEditCommandsTest, SetCollisionTileRejectsMalformedTileTuple) {
  handlers::DungeonSetCollisionTileCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--mock-rom", "--room=0xB8", "--tiles=10,5", "--format=json"}, nullptr,
      &output);

  ExpectInvalidArgument(status, "Invalid tile spec");
}

TEST(DungeonEditCommandsTest,
     CollisionFloorPreviewReportsPresenceWithoutChangingRomOrDisk) {
  Rom rom;
  InitializeCollisionEditRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  handlers::DungeonSetCollisionTileCommandHandler handler;
  std::string output;
  ASSERT_TRUE(handler
                  .Run({"--room=0x00", "--tiles=10,5,0x00", "--format=json"},
                       &rom, &output)
                  .ok());
  const auto result = ExpectRomFailedClosed(output, rom, baseline);
  const auto& report = result.at("Set Collision Tiles");
  EXPECT_EQ(report.at("mode"), "dry-run");
  ASSERT_EQ(report.at("changes").size(), 1u);
  EXPECT_EQ(report.at("changes")[0].at("old_tile"), "0x00");
  EXPECT_EQ(report.at("changes")[0].at("new_tile"), "0x00");
  EXPECT_FALSE(report.at("changes")[0].at("old_override_present"));
  EXPECT_TRUE(report.at("changes")[0].at("new_override_present"));
}

TEST(DungeonEditCommandsTest,
     CollisionFloorWriteReopensWithAbsentNeighborAndUnrelatedRoomIntact) {
  for (const bool mixed : {false, true}) {
    SCOPED_TRACE(mixed);
    Rom rom;
    InitializeCollisionEditRom(&rom);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_filename(cleanup.rom_path.string());
    const auto before = rom.vector();
    const auto other = zelda3::LoadCustomCollisionMap(&rom, 1);
    ASSERT_TRUE(other.ok()) << other.status();
    handlers::DungeonSetCollisionTileCommandHandler handler;
    std::string output;
    ASSERT_TRUE(
        handler
            .Run({"--room=0x00",
                  mixed ? "--tiles=10,5,0x00;11,5,0xB7" : "--tiles=10,5,0x00",
                  "--write", "--format=json"},
                 &rom, &output)
            .ok());
    EXPECT_EQ(nlohmann::json::parse(output)
                  .at("Set Collision Tiles")
                  .at("save_status"),
              "saved");

    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    const auto map = zelda3::LoadCustomCollisionMap(&reopened, 0);
    ASSERT_TRUE(map.ok()) << map.status();
    ASSERT_TRUE(map->has_data);
    EXPECT_TRUE(map->HasOverride(5 * 64 + 10));
    EXPECT_EQ(map->tiles[5 * 64 + 10], 0);
    EXPECT_FALSE(map->HasOverride(5 * 64 + 12));
    EXPECT_EQ(map->tiles[5 * 64 + 12], 0);
    EXPECT_EQ(map->HasOverride(5 * 64 + 11), mixed);
    const auto other_after = zelda3::LoadCustomCollisionMap(&reopened, 1);
    ASSERT_TRUE(other_after.ok()) << other_after.status();
    EXPECT_EQ(*other_after, *other);
    EXPECT_EQ(rom.vector(), reopened.vector());

    // Only room 0's pointer and its newly allocated sparse stream may change.
    const int pointer_pc = zelda3::kCustomCollisionRoomPointers;
    const uint32_t pointer = reopened.data()[pointer_pc] |
                             (reopened.data()[pointer_pc + 1] << 8) |
                             (reopened.data()[pointer_pc + 2] << 16);
    const int data_pc = SnesToPc(pointer);
    const int stream_bytes = mixed ? 10 : 7;
    ASSERT_GE(data_pc, zelda3::kCustomCollisionDataPosition);
    ASSERT_LE(data_pc + stream_bytes, zelda3::kCustomCollisionDataSoftEnd);
    ASSERT_EQ(reopened.size(), before.size());
    for (size_t pc = 0; pc < before.size(); ++pc) {
      if (before[pc] != reopened.data()[pc]) {
        EXPECT_TRUE((pc >= static_cast<size_t>(pointer_pc) &&
                     pc < static_cast<size_t>(pointer_pc + 3)) ||
                    (pc >= static_cast<size_t>(data_pc) &&
                     pc < static_cast<size_t>(data_pc + stream_bytes)))
            << "Unexpected write at PC " << pc;
      }
    }
    const auto backups = FindBackupArtifacts(cleanup.rom_path);
    ASSERT_EQ(backups.size(), 1u);
    EXPECT_EQ(ReadFile(backups.front()), before);

    handlers::DungeonListCustomCollisionCommandHandler list;
    ASSERT_TRUE(
        list.Run({"--room=0x00", "--all", "--format=json"}, &reopened, &output)
            .ok());
    const auto readback =
        nlohmann::json::parse(output).at("Dungeon Custom Collision");
    EXPECT_EQ(readback.at("override_tiles"), mixed ? 2 : 1);
    EXPECT_EQ(readback.at("nonzero_tiles"), mixed ? 1 : 0);
    ASSERT_EQ(readback.at("tiles").size(), 4096u);
    EXPECT_TRUE(readback.at("tiles")[5 * 64 + 10].at("override_present"));
    EXPECT_FALSE(readback.at("tiles")[5 * 64 + 12].at("override_present"));

    output.clear();
    ASSERT_TRUE(
        list.Run({"--room=0x00", "--format=json"}, &reopened, &output).ok());
    const auto default_readback =
        nlohmann::json::parse(output).at("Dungeon Custom Collision");
    EXPECT_EQ(default_readback.at("filter_mode"), "overrides");
    EXPECT_EQ(default_readback.at("match_count"), mixed ? 2 : 1);
    ASSERT_EQ(default_readback.at("tiles").size(), mixed ? 2u : 1u);
    EXPECT_EQ(default_readback.at("tiles")[0].at("x"), 10);
    EXPECT_EQ(default_readback.at("tiles")[0].at("y"), 5);
    EXPECT_EQ(default_readback.at("tiles")[0].at("tile"), "0x00");
    EXPECT_TRUE(default_readback.at("tiles")[0].at("override_present"));
  }
}

TEST(DungeonEditCommandsTest,
     CollisionFloorSaveFailureRollsBackAndKeepsBackup) {
  Rom rom;
  InitializeCollisionEditRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  yaze::test::ScopedRomStagingFailure fault;
  handlers::DungeonSetCollisionTileCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--room=0x00", "--tiles=10,5,0x00", "--write", "--format=json"}, &rom,
      &output);
  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_TRUE(nlohmann::json::parse(output)
                  .at("Set Collision Tiles")
                  .contains("save_error"));
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(rom.size(), baseline.size);
  EXPECT_EQ(rom.filename(), baseline.filename);
  EXPECT_EQ(rom.dirty(), baseline.dirty);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyRejectsMalformedValueWithStructuredError) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--mock-rom", "--room=0x00", "--property=palette",
                   "--value=nope", "--format=json"},
                  &rom, &output);

  ExpectInvalidArgument(status, "Invalid value format");
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Room Property Set");
  EXPECT_EQ(result.at("status"), "error");
  EXPECT_THAT(result.at("error").get<std::string>(),
              HasSubstr("Invalid value format"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyRejectsUnsupportedPropertyWithStructuredError) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--mock-rom", "--room=0x00", "--property=unknown",
                   "--value=0x01", "--format=json"},
                  &rom, &output);

  ExpectInvalidArgument(status, "Unsupported property");
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Room Property Set");
  EXPECT_EQ(result.at("status"), "error");
  EXPECT_THAT(result.at("error").get<std::string>(),
              HasSubstr("Unsupported property"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyRejectsOutOfRangeRoomIdWithoutMutation) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--mock-rom", "--room=0x128", "--property=palette",
                   "--value=0x01", "--format=json"},
                  &rom, &output);

  ExpectInvalidArgument(status, "Invalid room ID");
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Room Property Set");
  EXPECT_EQ(result.at("status"), "error");
  EXPECT_THAT(result.at("error").get<std::string>(),
              HasSubstr("Invalid room ID"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, SetRoomPropertyPreviewsBareHexAsNumber) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  const auto before = rom.vector();
  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--mock-rom", "--room=0x00", "--property=palette",
                   "--value=12", "--dry-run", "--format=json"},
                  &rom, &output);
  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  EXPECT_EQ(report.at("Dungeon Room Property Set").at("parsed_value"), 18);
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest, SetRoomPropertyMockRomCommitsSerializedHeader) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--mock-rom", "--room=0x00", "--property=palette",
                   "--value=0x02", "--format=json"},
                  &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(rom.data()[kRoomHeaderDataPc + 1], 0x02);
  EXPECT_TRUE(rom.dirty());
  EXPECT_THAT(output, HasSubstr("\"save_status\": \"mock-rom-skipped\""));
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyHeaderManifestConflictsCreateNoSaveArtifacts) {
  struct Case {
    const char* name;
    const char* property;
    const char* value;
    int protected_pc;
  };
  const std::array<Case, 3> cases = {{
      {"palette byte", "palette", "0x02", kRoomHeaderDataPc + 1},
      {"tag2 byte", "tag2", "0x07", kRoomHeaderDataPc + 6},
      {"message ID footprint", "palette", "0x02", zelda3::kMessagesIdDungeon},
  }};

  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Rom rom;
    InitializeRoomHeaderRom(&rom);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                       ".manifest.json");
    WriteOwnershipOnlyManifest(manifest_cleanup.file_path,
                               test_case.protected_pc);
    const std::vector<uint8_t> before = rom.vector();
    const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--property=" + std::string(test_case.property),
         "--value=" + std::string(test_case.value),
         "--manifest=" + manifest_cleanup.file_path.string(), "--format=json"},
        &rom, &output);

    EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Write conflict with Hack Manifest"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
    EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
    EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
    EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
  }
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyHeaderAcceptsOwnershipOnlyManifest) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path, kObjectDataPc);

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--mock-rom", "--room=0x00", "--property=palette", "--value=0x02",
       "--manifest=" + manifest_cleanup.file_path.string(), "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(rom.data()[kRoomHeaderDataPc + 1], 0x02);
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Room Property Set");
  EXPECT_EQ(result.at("manifest"), manifest_cleanup.file_path.string());
  EXPECT_FALSE(result.contains("allocator_capability"));
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyPersistsObjectStreamHeaderFieldsWithPerFieldRmw) {
  struct Case {
    const char* property;
    const char* value;
    uint8_t expected_byte0;
    uint8_t expected_byte1;
    uint8_t expected_layout;
    uint8_t expected_floor1;
    uint8_t expected_floor2;
  };
  const std::array<Case, 4> cases = {{
      {"layout", "0x03", kObjectHeaderByte0, 0xEF, 3, 5, 10},
      {"layout_id", "0x04", kObjectHeaderByte0, 0xF3, 4, 5, 10},
      {"floor1", "0x02", 0xA2, kObjectHeaderByte1, 0, 2, 10},
      {"floor2", "0x03", 0x35, kObjectHeaderByte1, 0, 5, 3},
  }};

  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.property);
    Rom rom;
    InitializeRoomHeaderRom(&rom);
    const std::vector<uint8_t> payload_before(rom.data() + kObjectDataPc + 2,
                                              rom.data() + kObjectDataPc + 10);

    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--mock-rom", "--room=0x00",
         "--property=" + std::string(test_case.property),
         "--value=" + std::string(test_case.value), "--format=json"},
        &rom, &output);

    ASSERT_TRUE(status.ok()) << status;
    EXPECT_EQ(rom.data()[kObjectDataPc], test_case.expected_byte0);
    EXPECT_EQ(rom.data()[kObjectDataPc + 1], test_case.expected_byte1);
    EXPECT_TRUE(std::equal(payload_before.begin(), payload_before.end(),
                           rom.data() + kObjectDataPc + 2));
    const zelda3::Room reloaded = zelda3::LoadRoomFromRom(&rom, 0);
    EXPECT_EQ(reloaded.layout_id(), test_case.expected_layout);
    EXPECT_EQ(reloaded.floor1(), test_case.expected_floor1);
    EXPECT_EQ(reloaded.floor2(), test_case.expected_floor2);
    EXPECT_THAT(output, HasSubstr("\"status\": \"success\""));
    EXPECT_THAT(output, HasSubstr("\"save_status\": \"mock-rom-skipped\""));
  }
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyRejectsObjectStreamHeaderValuesOutsideEncodedRange) {
  const std::array<std::pair<const char*, const char*>, 3> cases = {{
      {"layout", "0x08"},
      {"floor1", "0x10"},
      {"floor2", "0x10"},
  }};
  for (const auto& [property, value] : cases) {
    SCOPED_TRACE(property);
    Rom rom;
    InitializeRoomHeaderRom(&rom);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    const auto before = rom.vector();

    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x00", "--property=" + std::string(property),
                     "--value=" + std::string(value), "--format=json"},
                    &rom, &output);

    ExpectInvalidArgument(status, "must be in range");
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
    EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
    EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
  }
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertySharedObjectHeaderFailsClosedWithoutManifest) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  SetRoomObjectPointer(&rom, 1, kObjectDataPc);
  rom.set_dirty(false);
  const auto before = rom.vector();

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--mock-rom", "--room=0x00", "--property=layout",
                   "--value=0x03", "--format=json"},
                  &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("copy-on-write"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertySharedObjectHeaderUsesManifestCopyOnWrite) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  SetRoomObjectPointer(&rom, 1, kObjectDataPc);
  rom.set_dirty(false);
  const std::vector<uint8_t> old_stream(rom.data() + kObjectDataPc,
                                        rom.data() + kObjectDataPc + 10);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--mock-rom", "--room=0x00", "--property=layout", "--value=0x03",
       "--manifest=" + manifest_cleanup.file_path.string(), "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), kObjectAllocationPc);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 1), kObjectDataPc);
  EXPECT_TRUE(std::equal(old_stream.begin(), old_stream.end(),
                         rom.data() + kObjectDataPc));
  EXPECT_EQ(rom.data()[kObjectAllocationPc], kObjectHeaderByte0);
  EXPECT_EQ(rom.data()[kObjectAllocationPc + 1], 0xEF);
  EXPECT_TRUE(std::equal(old_stream.begin() + 2, old_stream.end(),
                         rom.data() + kObjectAllocationPc + 2));
  EXPECT_THAT(output, HasSubstr("\"allocator_capability\": \"copy_on_write\""));
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyManifestPreflightFailureCreatesNoSaveArtifacts) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  SetRoomObjectPointer(&rom, 1, kObjectDataPc);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path,
                         /*protect_allocation=*/true);
  const auto before = rom.vector();
  const auto disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=layout", "--value=0x03",
       "--manifest=" + manifest_cleanup.file_path.string(), "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyRequiredBackupFailureRollsBackCallerRom) {
#if defined(_WIN32)
  GTEST_SKIP() << "NAME_MAX backup failure fixture is POSIX-only";
#else
  Rom rom;
  InitializeRoomHeaderRom(&rom);

  const auto parent = std::filesystem::temp_directory_path();
  const long name_max = pathconf(parent.c_str(), _PC_NAME_MAX);
  if (name_max < 128) {
    GTEST_SKIP() << "Filesystem does not expose a usable NAME_MAX";
  }
  const auto nonce =
      std::chrono::steady_clock::now().time_since_epoch().count();
  std::string filename = "yaze_room_property_backup_" + std::to_string(nonce);
  const size_t target_length = static_cast<size_t>(name_max) - 4;
  ASSERT_LT(filename.size(), target_length);
  filename.append(target_length - filename.size(), 'r');

  ScopedRomArtifactsCleanup cleanup(parent / filename);
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const size_t size_before = rom.size();
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=palette", "--value=0x02", "--format=json"},
      &rom, &output);

  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("required ROM backup"));
  EXPECT_THAT(output, HasSubstr("\"status\": \"error\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.size(), size_before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
#endif
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyDiskSaveFailureRollsBackCallerRom) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  yaze::test::ScopedRomStagingFailure staging_failure;

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const size_t size_before = rom.size();
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=palette", "--value=0x02", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Could not create temp ROM file"));
  EXPECT_THAT(output, HasSubstr("\"status\": \"error\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.size(), size_before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);
}

TEST(DungeonEditCommandsTest, SetRoomPropertyBg2ChangesOnlyTheModeBits) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  const uint8_t byte_before = rom.vector()[kRoomHeaderDataPc];
  handlers::DungeonSetRoomPropertyCommandHandler handler;

  for (const int mode : {4, 0, 6}) {
    SCOPED_TRACE(mode);
    std::vector<uint8_t> expected = rom.vector();
    // The dark bit and the collision mode below bits 5-7 must survive.
    expected[kRoomHeaderDataPc] =
        static_cast<uint8_t>((byte_before & 0x1F) | (mode << 5));
    std::string output;
    const absl::Status status =
        handler.Run({"--mock-rom", "--room=0x00", "--property=bg2",
                     absl::StrFormat("--value=%d", mode), "--format=json"},
                    &rom, &output);
    ASSERT_TRUE(status.ok()) << status;
    EXPECT_EQ(rom.vector(), expected);
  }

  const std::vector<uint8_t> before = rom.vector();
  std::string output;
  const absl::Status status =
      handler.Run({"--mock-rom", "--room=0x00", "--property=bg2",
                   "--value=0x08", "--format=json"},
                  &rom, &output);
  ExpectInvalidArgument(status, "bg2 must be in range 0..7");
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest, SetRoomPropertySavesBackupAndReopens) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=palette", "--value=0x02", "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"save_status\": \"saved\""));
  std::vector<uint8_t> expected = disk_before;
  expected[kRoomHeaderDataPc + 1] = 0x02;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
  EXPECT_FALSE(rom.dirty());
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  const zelda3::Room room = zelda3::LoadRoomHeaderFromRom(&reopened, 0);
  EXPECT_EQ(room.bg2(), background2::DarkRoom);
  EXPECT_EQ(room.collision(), static_cast<zelda3::CollisionKey>(3));
  EXPECT_EQ(room.palette(), 0x02);
  EXPECT_EQ(room.blockset(), 0x22);
  EXPECT_EQ(room.spriteset(), 0x33);
  EXPECT_EQ(room.effect(), static_cast<zelda3::EffectKey>(0x04));
  EXPECT_EQ(room.tag1(), static_cast<zelda3::TagKey>(0x05));
  EXPECT_EQ(room.tag2(), static_cast<zelda3::TagKey>(0x06));
  EXPECT_EQ(room.staircase_plane(0), 0x01);
  EXPECT_EQ(room.staircase_plane(1), 0x02);
  EXPECT_EQ(room.staircase_plane(2), 0x03);
  EXPECT_EQ(room.staircase_plane(3), 0x03);
  EXPECT_EQ(room.holewarp(), 0x77);
  EXPECT_EQ(room.staircase_room(0), 0x88);
  EXPECT_EQ(room.staircase_room(1), 0x99);
  EXPECT_EQ(room.staircase_room(2), 0xAA);
  EXPECT_EQ(room.staircase_room(3), 0xBB);
  EXPECT_EQ(room.message_id(), kRoomMessageSentinel);
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyObjectHeaderDiskFailureRollsBackCallerRom) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  yaze::test::ScopedRomStagingFailure staging_failure;

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=layout", "--value=0x03", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyObjectHeaderRequiredBackupFailureRollsBackCallerRom) {
#if defined(_WIN32)
  GTEST_SKIP() << "NAME_MAX backup failure fixture is POSIX-only";
#else
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  const auto parent = std::filesystem::temp_directory_path();
  const long name_max = pathconf(parent.c_str(), _PC_NAME_MAX);
  if (name_max < 128) {
    GTEST_SKIP() << "Filesystem does not expose a usable NAME_MAX";
  }
  std::string filename =
      "yaze_object_header_backup_" +
      std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count());
  const size_t target_length = static_cast<size_t>(name_max) - 4;
  ASSERT_LT(filename.size(), target_length);
  filename.append(target_length - filename.size(), 'h');
  ScopedRomArtifactsCleanup cleanup(parent / filename);
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=floor1", "--value=0x02", "--format=json"},
      &rom, &output);

  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("required ROM backup"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
#endif
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyObjectHeaderSavesBackupAndReopens) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=layout", "--value=0x03", "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  std::vector<uint8_t> expected = disk_before;
  expected[kObjectDataPc + 1] = 0xEF;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
  EXPECT_FALSE(rom.dirty());
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0);
  EXPECT_EQ(room.layout_id(), 3);
  EXPECT_EQ(room.floor1(), 5);
  EXPECT_EQ(room.floor2(), 10);
}

TEST(DungeonEditCommandsTest,
     PlaceSpriteWriteFailsClosedWhenRepackingRequired) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());

  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  {
    std::ofstream seed(cleanup.rom_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(seed.is_open());
    seed.write(reinterpret_cast<const char*>(rom.data()),
               static_cast<std::streamsize>(rom.size()));
    ASSERT_TRUE(seed.good());
  }
  rom.set_filename(cleanup.rom_path.string());

  rom.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
  rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
  const int table_pc = SnesToPc(0x098000);

  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomSpritePointer(&rom, table_pc, room_id, zelda3::kSpritesEndData - 2);
  }
  SetRoomSpritePointer(&rom, table_pc, 0, zelda3::kSpritesData);
  SetRoomSpritePointer(&rom, table_pc, 1, zelda3::kSpritesData + 0x02);

  const std::vector<uint8_t> empty_payload = {0xFF};
  WriteSpriteStream(&rom, zelda3::kSpritesData, 0x00, empty_payload);
  WriteSpriteStream(&rom, zelda3::kSpritesData + 0x02, 0x00, empty_payload);
  WriteSpriteStream(&rom, zelda3::kSpritesEndData - 2, 0x00, empty_payload);

  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  const auto before = rom.vector();
  handlers::DungeonPlaceSpriteCommandHandler place_handler;

  std::string dry_output;
  auto dry_status =
      place_handler.Run({"--room=0x00", "--id=0xA3", "--x=16", "--y=21",
                         "--subtype=4", "--format=json"},
                        &rom, &dry_output);
  EXPECT_TRUE(absl::IsResourceExhausted(dry_status)) << dry_status;
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_THAT(dry_output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(dry_output, HasSubstr("\"preflight_status\": \"failed\""));

  std::string write_output;
  auto write_status =
      place_handler.Run({"--room=0x00", "--id=0xA3", "--x=16", "--y=21",
                         "--subtype=4", "--write", "--format=json"},
                        &rom, &write_output);
  EXPECT_TRUE(absl::IsResourceExhausted(write_status))
      << write_status.message();
  EXPECT_EQ(write_status.code(), dry_status.code());
  EXPECT_EQ(write_status.message(), dry_status.message());
  EXPECT_THAT(write_output, HasSubstr("repacking is required"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadRoomSpritePointerPc(rom, table_pc, 0), zelda3::kSpritesData);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     PlaceSpriteWriteRelocatesWhenTailFitsAndRoundTrips) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());

  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
  rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
  const int table_pc = SnesToPc(0x098000);
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomSpritePointer(&rom, table_pc, room_id, zelda3::kSpritesData + 0x20);
  }
  SetRoomSpritePointer(&rom, table_pc, 0, zelda3::kSpritesData);
  SetRoomSpritePointer(&rom, table_pc, 1, zelda3::kSpritesData + 0x02);
  WriteSpriteStream(&rom, zelda3::kSpritesData, 0x01, {0xFF});
  WriteSpriteStream(&rom, zelda3::kSpritesData + 0x02, 0x00, {0xFF});
  WriteSpriteStream(&rom, zelda3::kSpritesData + 0x20, 0x00, {0xFF});
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  handlers::DungeonPlaceSpriteCommandHandler place_handler;

  std::string dry_output;
  ASSERT_TRUE(place_handler
                  .Run({"--room=0x00", "--id=0xA3", "--x=16", "--y=21",
                        "--subtype=4", "--format=json"},
                       &rom, &dry_output)
                  .ok())
      << dry_output;
  const auto dry_json = nlohmann::json::parse(dry_output).at("Place Sprite");
  EXPECT_EQ(dry_json.at("allocator_capability"), "bank09_tail");
  EXPECT_EQ(dry_json.at("storage_strategy"), "relocate");
  EXPECT_EQ(dry_json.at("source_snes_address"), "0x09D8B0");
  EXPECT_EQ(dry_json.at("planned_snes_address"), "0x09D8D2");
  EXPECT_EQ(dry_json.at("bytes_written"), 7);
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  std::string write_output;
  ASSERT_TRUE(place_handler
                  .Run({"--room=0x00", "--id=0xA3", "--x=16", "--y=21",
                        "--subtype=4", "--write", "--format=json"},
                       &rom, &write_output)
                  .ok())
      << write_output;
  const auto write_json =
      nlohmann::json::parse(write_output).at("Place Sprite");
  EXPECT_EQ(write_json.at("storage_strategy"), "relocate");
  EXPECT_EQ(write_json.at("planned_snes_address"), "0x09D8D2");
  EXPECT_EQ(write_json.at("verified_reload"), true);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 1);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, table_pc, 0),
            zelda3::kSpritesData + 0x22);
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, table_pc, 1),
            zelda3::kSpritesData + 0x02);
  EXPECT_EQ(reopened.data()[zelda3::kSpritesData + 0x22], 0x01);
  auto room0 = zelda3::LoadRoomHeaderFromRom(&reopened, 0);
  room0.LoadSprites();
  ASSERT_EQ(room0.GetSprites().size(), 1u);
  EXPECT_EQ(room0.GetSprites()[0].id(), 0xA3);
}

TEST(DungeonEditCommandsTest,
     RemoveAndMoveSpriteSharedStreamRelocateWhenTailFits) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());

  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
  rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
  const int table_pc = SnesToPc(0x098000);
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomSpritePointer(&rom, table_pc, room_id, zelda3::kSpritesData + 0x30);
  }
  SetRoomSpritePointer(&rom, table_pc, 0, zelda3::kSpritesData);
  SetRoomSpritePointer(&rom, table_pc, 1, zelda3::kSpritesData);  // Shared!
  WriteSpriteStream(&rom, zelda3::kSpritesData, 0x00, EncodeSpritePayload(2));
  WriteSpriteStream(&rom, zelda3::kSpritesData + 0x30, 0x00, {0xFF});
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  handlers::DungeonMoveSpriteCommandHandler move_handler;
  std::string move_out;
  ASSERT_TRUE(move_handler
                  .Run({"--room=0x00", "--index=0", "--x=15", "--y=16",
                        "--write", "--format=json"},
                       &rom, &move_out)
                  .ok())
      << move_out;
  EXPECT_EQ(
      nlohmann::json::parse(move_out).at("Move Sprite").at("storage_strategy"),
      "relocate");
  EXPECT_EQ(ReadRoomSpritePointerPc(rom, table_pc, 0),
            zelda3::kSpritesData + 0x32);
  EXPECT_EQ(ReadRoomSpritePointerPc(rom, table_pc, 1), zelda3::kSpritesData);

  handlers::DungeonRemoveSpriteCommandHandler remove_handler;
  SetRoomSpritePointer(&rom, table_pc, 2, zelda3::kSpritesData);
  WriteRomFile(rom, cleanup.rom_path);
  std::string rm_out;
  ASSERT_TRUE(remove_handler
                  .Run({"--room=0x01", "--index=0", "--write", "--format=json"},
                       &rom, &rm_out)
                  .ok())
      << rm_out;
  EXPECT_EQ(
      nlohmann::json::parse(rm_out).at("Remove Sprite").at("storage_strategy"),
      "relocate");
  EXPECT_EQ(ReadRoomSpritePointerPc(rom, table_pc, 2), zelda3::kSpritesData);
  auto room2 = zelda3::LoadRoomHeaderFromRom(&rom, 2);
  room2.LoadSprites();
  EXPECT_EQ(room2.GetSprites().size(), 2u);
  auto room1 = zelda3::LoadRoomHeaderFromRom(&rom, 1);
  room1.LoadSprites();
  EXPECT_EQ(room1.GetSprites().size(), 1u);
}

TEST(DungeonEditCommandsTest,
     PlaceSpriteRequiredBackupFailureRollsBackCallerRom) {
#if defined(_WIN32)
  GTEST_SKIP() << "NAME_MAX backup failure fixture is POSIX-only";
#else
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());

  rom.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
  rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
  const int table_pc = SnesToPc(0x098000);
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomSpritePointer(&rom, table_pc, room_id, zelda3::kSpritesData + 0x20);
  }
  SetRoomSpritePointer(&rom, table_pc, 0, zelda3::kSpritesData);
  WriteSpriteStream(&rom, zelda3::kSpritesData, 0x00, EncodeSpritePayload(0));
  WriteSpriteStream(&rom, zelda3::kSpritesData + 0x20, 0x00,
                    EncodeSpritePayload(0));

  const auto parent = std::filesystem::temp_directory_path();
  const long name_max = pathconf(parent.c_str(), _PC_NAME_MAX);
  if (name_max < 128) {
    GTEST_SKIP() << "Filesystem does not expose a usable NAME_MAX";
  }
  const auto nonce =
      std::chrono::steady_clock::now().time_since_epoch().count();
  std::string filename = "yaze_required_backup_" + std::to_string(nonce);
  const size_t target_length = static_cast<size_t>(name_max) - 4;
  ASSERT_LT(filename.size(), target_length);
  filename.append(target_length - filename.size(), 'r');

  ScopedRomArtifactsCleanup cleanup(parent / filename);
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const int pointer_before = ReadRoomSpritePointerPc(rom, table_pc, 0);
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  handlers::DungeonPlaceSpriteCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--id=0xA3", "--x=16", "--y=21",
                   "--subtype=4", "--write", "--format=json"},
                  &rom, &output);

  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("required ROM backup"));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadRoomSpritePointerPc(rom, table_pc, 0), pointer_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
#endif
}

TEST(DungeonEditCommandsTest,
     PlaceObjectDryRunMatchesManifestlessWriteFailure) {
  Rom rom;
  InitializeTightObjectRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  handlers::DungeonPlaceObjectCommandHandler handler;
  const std::vector<std::string> args = {"--room=0x00", "--id=0x0031",
                                         "--x=1",       "--y=2",
                                         "--size=6",    "--format=json"};

  std::string dry_output;
  const absl::Status dry_status = handler.Run(args, &rom, &dry_output);
  EXPECT_TRUE(absl::IsResourceExhausted(dry_status)) << dry_status;
  EXPECT_THAT(dry_output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(dry_output, HasSubstr("\"preflight_status\": \"failed\""));
  EXPECT_THAT(dry_output, HasSubstr("object data too large"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), kObjectDataPc);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  std::vector<std::string> write_args = args;
  write_args.push_back("--write");
  std::string write_output;
  const absl::Status write_status =
      handler.Run(write_args, &rom, &write_output);
  EXPECT_EQ(write_status.code(), dry_status.code());
  EXPECT_EQ(write_status.message(), dry_status.message());
  EXPECT_THAT(write_output, HasSubstr("\"mode\": \"write\""));
  EXPECT_THAT(write_output, HasSubstr("\"preflight_status\": \"failed\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), kObjectDataPc);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     PlaceAndRemoveSpriteOnOosrRoom012CWithAndWithoutManifest) {
  auto make_oosr_sprite_rom = [](Rom* rom) {
    InitializeRoomHeaderRom(rom);
    // OOSR v2 split tables live in bank $22 (PC 0x117E00+), requiring >= 2 MiB.
    rom->Expand(0x200000);
    const uint32_t d = zelda3::kExpandedRoomMetadataPc;
    auto* bytes = rom->mutable_data();
    std::fill(bytes + d, bytes + d + zelda3::kExpandedRoomMetadataSize, 0);
    std::copy(zelda3::kExpandedRoomMetadataMagic.begin(),
              zelda3::kExpandedRoomMetadataMagic.end(), bytes + d);
    bytes[d + 4] = 0x02;
    bytes[d + 6] = zelda3::kMaxOosrV2DungeonRooms & 0xFF;
    bytes[d + 7] = zelda3::kMaxOosrV2DungeonRooms >> 8;
    WriteLong(rom, d + 0x08, zelda3::kOosrV1SpritePointersSnes);
    WriteLong(rom, d + 0x0C, zelda3::kOosrV1MessageIdsSnes);
    bytes[d + 0x10] = 0xFF;
    bytes[d + 0x12] = zelda3::kOosrV2RoomBase & 0xFF;
    bytes[d + 0x13] = zelda3::kOosrV2RoomBase >> 8;
    WriteLong(rom, d + 0x14, zelda3::kOosrV2HeaderPointersSnes);
    WriteLong(rom, d + 0x18, zelda3::kOosrV2SpritePointersSnes);
    WriteLong(rom, d + 0x1C, zelda3::kOosrV2MessageIdsSnes);

    // Stage room $012C header pointer at v1 expanded header slot.
    const int header_slot = kRoomHeaderPointerTablePc + 0x012C * 2;
    const uint32_t header_snes = PcToSnes(kRoomHeaderDataPc);
    bytes[header_slot] = header_snes & 0xFF;
    bytes[header_slot + 1] = (header_snes >> 8) & 0xFF;

    // Standard bank-$09 sprite pointer table ($09:D2B2).
    constexpr int kTablePc = 0x04D2B2;
    const uint32_t table_snes = PcToSnes(kTablePc);
    bytes[zelda3::kRoomsSpritePointer] = table_snes & 0xFF;
    bytes[zelda3::kRoomsSpritePointer + 1] = (table_snes >> 8) & 0xFF;

    const int v1_pc = SnesToPc(zelda3::kOosrV1SpritePointersSnes);
    const int v2_pc = SnesToPc(zelda3::kOosrV2SpritePointersSnes);
    const int empty_pc = v1_pc + 24 * 2;  // 0x04EAEC
    // 1-sprite stream is 5 bytes (sort_mode + 3-byte sprite + 0xFF terminator).
    const int tail_pc = zelda3::kSpritesDataEndExclusive - 5;
    WriteSpriteStream(rom, zelda3::kSpritesData, 0x00, EncodeSpritePayload(0));
    WriteSpriteStream(rom, empty_pc, 0x00, EncodeSpritePayload(0));
    WriteSpriteStream(rom, tail_pc, 0x00, EncodeSpritePayload(1, 0x20));
    for (int r = 0; r < zelda3::kNumberOfRooms; ++r) {
      SetRoomSpritePointer(rom, kTablePc, r,
                           r == 0xF7 ? tail_pc : zelda3::kSpritesData);
    }
    for (int r = zelda3::kNumberOfRooms; r < zelda3::kMaxOosrV1DungeonRooms;
         ++r) {
      const uint16_t word = PcToSnes(empty_pc) & 0xFFFF;
      const int slot = v1_pc + (r - zelda3::kNumberOfRooms) * 2;
      bytes[slot] = word & 0xFF;
      bytes[slot + 1] = (word >> 8) & 0xFF;
    }
    for (int r = zelda3::kOosrV2RoomBase; r < zelda3::kMaxOosrV2DungeonRooms;
         ++r) {
      const uint16_t word = PcToSnes(empty_pc) & 0xFFFF;
      const int slot = v2_pc + (r - zelda3::kOosrV2RoomBase) * 2;
      bytes[slot] = word & 0xFF;
      bytes[slot + 1] = (word >> 8) & 0xFF;
    }
    rom->set_dirty(false);
  };

  // Case 1: With --manifest (COW through OOSR split table).
  {
    Rom rom;
    make_oosr_sprite_rom(&rom);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_filename(cleanup.rom_path.string());

    const auto manifest_path = cleanup.rom_path.string() + ".manifest.json";
    {
      std::ofstream out(manifest_path, std::ios::trunc);
      ASSERT_TRUE(out.is_open());
      out << R"json({
  "manifest_version": 3,
  "dungeon_stream_regions": {
    "sprites": {
      "pointer_table": "0x09D2B2",
      "pointer_count": 296,
      "pointer_encoding": "bank16",
      "pointer_bank": "0x09",
      "strategy": "copy_on_write",
      "data_regions": [{"start": "0x09D502", "end": "0x09EC9F"}],
      "allocation_regions": [{"start": "0x09D502", "end": "0x09EC9F"}]
    }
  }
})json";
    }

    handlers::DungeonPlaceSpriteCommandHandler place_handler;
    std::string out_json;
    const absl::Status status = place_handler.Run(
        {"--room=0x012C", "--id=0xD3", "--x=7", "--y=23",
         "--manifest=" + manifest_path, "--write", "--format=json"},
        &rom, &out_json);
    ASSERT_TRUE(status.ok()) << status << "\n" << out_json;
    EXPECT_THAT(out_json, HasSubstr("\"preflight_status\": \"passed\""));
    EXPECT_THAT(out_json, HasSubstr("\"storage_strategy\": \"relocate\""));

    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    zelda3::Room check_room = zelda3::LoadRoomHeaderFromRom(&reopened, 0x012C);
    check_room.LoadSprites();
    ASSERT_EQ(check_room.GetSprites().size(), 1u);
    EXPECT_EQ(check_room.GetSprites()[0].id(), 0xD3);
    EXPECT_EQ(check_room.GetSprites()[0].x(), 7);
    EXPECT_EQ(check_room.GetSprites()[0].y(), 23);

    // Sibling OOSR room $012B remains empty (shared $09:EAEC preserved).
    zelda3::Room sibling = zelda3::LoadRoomHeaderFromRom(&reopened, 0x012B);
    sibling.LoadSprites();
    EXPECT_TRUE(sibling.GetSprites().empty());

    // Remove sprite back to empty cleanly.
    handlers::DungeonRemoveSpriteCommandHandler remove_handler;
    std::string remove_out;
    const absl::Status remove_status = remove_handler.Run(
        {"--room=0x012C", "--index=0", "--manifest=" + manifest_path, "--write",
         "--format=json"},
        &reopened, &remove_out);
    ASSERT_TRUE(remove_status.ok()) << remove_status << "\n" << remove_out;
    Rom reopened_after;
    ASSERT_TRUE(reopened_after.LoadFromFile(cleanup.rom_path.string()).ok());
    zelda3::Room empty_room =
        zelda3::LoadRoomHeaderFromRom(&reopened_after, 0x012C);
    empty_room.LoadSprites();
    EXPECT_TRUE(empty_room.GetSprites().empty());

    std::error_code ec;
    std::filesystem::remove(manifest_path, ec);
  }

  // Case 2: Without --manifest (verified-zero OOSR bank-$09 pool fallback).
  {
    Rom rom;
    make_oosr_sprite_rom(&rom);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_filename(cleanup.rom_path.string());

    handlers::DungeonPlaceSpriteCommandHandler place_handler;
    std::string out_json;
    const absl::Status status =
        place_handler.Run({"--room=0x012C", "--id=0xD3", "--x=7", "--y=23",
                           "--write", "--format=json"},
                          &rom, &out_json);
    ASSERT_TRUE(status.ok()) << status << "\n" << out_json;
    EXPECT_THAT(out_json, HasSubstr("\"preflight_status\": \"passed\""));

    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    zelda3::Room check_room = zelda3::LoadRoomHeaderFromRom(&reopened, 0x012C);
    check_room.LoadSprites();
    ASSERT_EQ(check_room.GetSprites().size(), 1u);
    EXPECT_EQ(check_room.GetSprites()[0].id(), 0xD3);
    EXPECT_EQ(check_room.GetSprites()[0].x(), 7);
    EXPECT_EQ(check_room.GetSprites()[0].y(), 23);
  }
}

}  // namespace
}  // namespace yaze::cli
