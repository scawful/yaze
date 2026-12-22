#include "unit/cli/dungeon_edit_commands_test_support.h"

namespace yaze::cli {
namespace {

using namespace dungeon_edit_test_support;

TEST(DungeonEditCommandsTest,
     PlaceObjectManifestDryRunAndWriteRelocatesAndReopens) {
  Rom rom;
  InitializeTightObjectRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  handlers::DungeonPlaceObjectCommandHandler handler;
  const std::vector<std::string> args = {
      "--room=0x00",
      "--id=0x0031",
      "--x=1",
      "--y=2",
      "--size=6",
      absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
      "--format=json"};

  std::string dry_output;
  const absl::Status dry_status = handler.Run(args, &rom, &dry_output);
  ASSERT_TRUE(dry_status.ok()) << dry_status;
  EXPECT_THAT(dry_output,
              HasSubstr("\"allocator_capability\": \"copy_on_write\""));
  EXPECT_THAT(dry_output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), kObjectDataPc);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  std::vector<std::string> write_args = args;
  write_args.push_back("--write");
  std::string write_output;
  const absl::Status write_status =
      handler.Run(write_args, &rom, &write_output);
  ASSERT_TRUE(write_status.ok()) << write_status;
  EXPECT_THAT(write_output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(write_output, HasSubstr("\"save_status\": \"saved\""));
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), kObjectAllocationPc);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 1);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  EXPECT_EQ(ReadRoomObjectPointerPc(reopened, 0), kObjectAllocationPc);
  zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0);
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  const zelda3::RoomObject& object = room.GetTileObjects().front();
  EXPECT_EQ(object.id_, 0x0031);
  EXPECT_EQ(object.x(), 1);
  EXPECT_EQ(object.y(), 2);
  EXPECT_EQ(object.size(), 6);
  EXPECT_EQ(object.GetLayerValue(), 0);

  zelda3::Room untouched = zelda3::LoadRoomFromRom(&reopened, 1);
  EXPECT_TRUE(untouched.GetTileObjects().empty());
  EXPECT_EQ(ReadRoomObjectPointerPc(reopened, 1), kObjectDataPc + 10);
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectDryRunAndWritePairsRewardAtFinalGlobalSlot) {
  for (const int object_id : {0xF99, 0xFB1}) {
    SCOPED_TRACE(object_id);
    Rom rom;
    InitializePairedChestPlacementRom(&rom,
                                      zelda3::kChestTableCapacityRecords - 1);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                       ".manifest.json");
    WriteRomFile(rom, cleanup.rom_path);
    WriteObjectCowManifest(manifest_cleanup.file_path);
    rom.set_filename(cleanup.rom_path.string());
    const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
    handlers::DungeonPlaceObjectCommandHandler handler;
    const std::vector<std::string> args = {
        "--room=0x00",
        absl::StrFormat("--id=0x%03X", object_id),
        "--x=20",
        "--y=52",
        "--layer=0",
        "--chest-item=0x33",
        absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
        "--format=json"};

    std::string dry_output;
    ASSERT_TRUE(handler.Run(args, &rom, &dry_output).ok()) << dry_output;
    const auto dry = ExpectRomFailedClosed(dry_output, rom, baseline);
    EXPECT_EQ(dry.at("Place Object").at("mode"), "dry-run");
    EXPECT_EQ(dry.at("Place Object").at("chest_item"), "0x33");
    EXPECT_EQ(dry.at("Place Object").at("chest_index"), 0);
    EXPECT_EQ(dry.at("Place Object").at("preflight_status"), "success");

    auto write_args = args;
    write_args.push_back("--write");
    std::string output;
    const auto status = handler.Run(write_args, &rom, &output);
    ASSERT_TRUE(status.ok()) << status << output;
    const auto result = nlohmann::json::parse(output).at("Place Object");
    EXPECT_EQ(result.at("write_status"), "success");
    EXPECT_EQ(result.at("save_status"), "saved");
    EXPECT_EQ(result.at("chest_index"), 0);
    EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), kObjectAllocationPc);
    EXPECT_EQ(rom.data()[kObjectAllocationPc], kObjectHeaderByte0);
    EXPECT_EQ(rom.data()[kObjectAllocationPc + 1], kObjectHeaderByte1);
    const auto door_pointer = rom.ReadLong(zelda3::kDoorPointers);
    ASSERT_TRUE(door_pointer.ok()) << door_pointer.status();
    EXPECT_EQ(SnesToPc(*door_pointer), kObjectAllocationPc + 11);
    EXPECT_EQ(rom.data()[kObjectAllocationPc + 11], 0x81);
    EXPECT_EQ(rom.data()[kObjectAllocationPc + 12], 0x18);

    constexpr int kOldChestBytes = (zelda3::kChestTableCapacityRecords - 1) *
                                   zelda3::kChestTableRecordSize;
    EXPECT_EQ(
        std::vector<uint8_t>(rom.data() + kChestTableDataPc,
                             rom.data() + kChestTableDataPc + kOldChestBytes),
        std::vector<uint8_t>(
            baseline.bytes.begin() + kChestTableDataPc,
            baseline.bytes.begin() + kChestTableDataPc + kOldChestBytes));
    EXPECT_EQ(rom.data()[kChestTableDataPc + kOldChestBytes], 0x00);
    EXPECT_EQ(rom.data()[kChestTableDataPc + kOldChestBytes + 1],
              object_id == 0xFB1 ? 0x80 : 0x00);
    EXPECT_EQ(rom.data()[kChestTableDataPc + kOldChestBytes + 2], 0x33);
    EXPECT_EQ(rom.data()[zelda3::kChestsLengthPointer], 0xF8);
    EXPECT_EQ(rom.data()[zelda3::kChestsLengthPointer + 1], 0x01);
    EXPECT_EQ(
        std::vector<uint8_t>(rom.data() + kObjectDataPc,
                             rom.data() + kObjectDataPc + 12),
        std::vector<uint8_t>(baseline.bytes.begin() + kObjectDataPc,
                             baseline.bytes.begin() + kObjectDataPc + 12));
    EXPECT_EQ(
        std::vector<uint8_t>(
            rom.data() + kObjectPointerTablePc + 3,
            rom.data() + kObjectPointerTablePc + zelda3::kNumberOfRooms * 3),
        std::vector<uint8_t>(baseline.bytes.begin() + kObjectPointerTablePc + 3,
                             baseline.bytes.begin() + kObjectPointerTablePc +
                                 zelda3::kNumberOfRooms * 3));
    EXPECT_EQ(
        std::vector<uint8_t>(
            rom.data() + zelda3::kDoorPointers + 3,
            rom.data() + zelda3::kDoorPointers + zelda3::kNumberOfRooms * 3),
        std::vector<uint8_t>(baseline.bytes.begin() + zelda3::kDoorPointers + 3,
                             baseline.bytes.begin() + zelda3::kDoorPointers +
                                 zelda3::kNumberOfRooms * 3));
    const auto backups = FindBackupArtifacts(cleanup.rom_path);
    ASSERT_EQ(backups.size(), 1u);
    EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);

    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    const auto reopened_door_pointer = reopened.ReadLong(zelda3::kDoorPointers);
    ASSERT_TRUE(reopened_door_pointer.ok()) << reopened_door_pointer.status();
    EXPECT_EQ(SnesToPc(*reopened_door_pointer), kObjectAllocationPc + 11);
    auto room = zelda3::LoadRoomFromRom(&reopened, 0);
    ASSERT_EQ(room.GetTileObjects().size(), 1u);
    EXPECT_EQ(room.GetTileObjects().front().id_, object_id);
    EXPECT_EQ(room.GetTileObjects().front().x(), 20);
    EXPECT_EQ(room.GetTileObjects().front().y(), 52);
    EXPECT_EQ(room.GetTileObjects().front().GetLayerValue(), 0);
    ASSERT_EQ(room.GetChests().size(), 1u);
    EXPECT_EQ(room.GetChests().front().id, 0x33);
    EXPECT_EQ(room.GetChests().front().size, object_id == 0xFB1);
    ASSERT_EQ(room.GetDoors().size(), 1u);
    EXPECT_EQ(room.GetDoors().front().type,
              zelda3::DoorType::DoubleSidedShutter);
    auto other = zelda3::LoadRoomFromRom(&reopened, 1);
    ASSERT_EQ(other.GetChests().size(), 1u);
    EXPECT_EQ(other.GetChests().front().id, 0x24);
    EXPECT_FALSE(other.GetChests().front().size);
    EXPECT_EQ(ReadRoomObjectPointerPc(reopened, 2), kObjectDataPc);
  }
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectRejectsMissingOrMisappliedReceiptWithoutMutation) {
  const std::vector<std::pair<std::vector<std::string>, std::string>> cases = {
      {{"--id=0xF99"}, "requires --chest-item"},
      {{"--id=0xFB1"}, "requires --chest-item"},
      {{"--id=0x031", "--chest-item=0x33"}, "only valid for stateful chest"}};
  for (const auto& [options, error] : cases) {
    for (const bool write : {false, true}) {
      SCOPED_TRACE(error);
      SCOPED_TRACE(write);
      Rom rom;
      InitializePairedChestPlacementRom(&rom);
      ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
      WriteRomFile(rom, cleanup.rom_path);
      rom.set_filename(cleanup.rom_path.string());
      const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
      std::vector<std::string> args = {"--room=0x00", "--x=20", "--y=52",
                                       "--format=json"};
      args.insert(args.end(), options.begin(), options.end());
      if (write)
        args.push_back("--write");
      handlers::DungeonPlaceObjectCommandHandler handler;
      std::string output;
      const auto status = handler.Run(args, &rom, &output);
      ExpectInvalidArgument(status, error);
      ExpectRomFailedClosed(output, rom, baseline);
    }
  }
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectFullGlobalTableRejectsBothModesWithoutMutation) {
  Rom rom;
  InitializePairedChestPlacementRom(&rom, zelda3::kChestTableCapacityRecords);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  for (const bool write : {false, true}) {
    auto args = std::vector<std::string>{
        "--room=0x00",
        "--id=0xF99",
        "--x=20",
        "--y=52",
        "--chest-item=0x33",
        absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
        "--format=json"};
    if (write)
      args.push_back("--write");
    handlers::DungeonPlaceObjectCommandHandler handler;
    std::string output;
    const auto status = handler.Run(args, &rom, &output);
    EXPECT_TRUE(absl::IsResourceExhausted(status)) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr("capacity is 168"));
    ExpectRomFailedClosed(output, rom, baseline);
  }
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectProtectedRewardRejectsBothModesBeforeSave) {
  Rom rom;
  InitializePairedChestPlacementRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path, false,
                         kChestTableDataPc + zelda3::kChestTableRecordSize + 2);
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  for (const bool write : {false, true}) {
    std::vector<std::string> args = {
        "--room=0x00",
        "--id=0xF99",
        "--x=20",
        "--y=52",
        "--chest-item=0x33",
        absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
        "--format=json"};
    if (write)
      args.push_back("--write");
    handlers::DungeonPlaceObjectCommandHandler handler;
    std::string output;
    const auto status = handler.Run(args, &rom, &output);
    EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr("Hack Manifest"));
    ExpectRomFailedClosed(output, rom, baseline);
  }
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectOverlappingCowAndTableRejectsBothModes) {
  Rom rom;
  InitializePairedChestPlacementRom(&rom);
  rom.mutable_data()[zelda3::kChestsLengthPointer] = 0;
  rom.mutable_data()[zelda3::kChestsLengthPointer + 1] = 0;
  ASSERT_TRUE(rom.WriteVector(kChestTableDataPc,
                              std::vector<uint8_t>(
                                  zelda3::kChestTableCapacityBytes, 0xFF))
                  .ok());
  rom.set_dirty(false);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  {
    std::ifstream input(manifest_cleanup.file_path);
    auto manifest = nlohmann::json::parse(input);
    // The 15-byte object stream would end with FF FF at the table's first
    // two FF bytes, so stale-preimage comparison alone cannot detect aliasing.
    const auto overlap = nlohmann::json{
        {"start", absl::StrFormat("0x%06X", PcToSnes(kChestTableDataPc - 13))},
        {"end", absl::StrFormat("0x%06X", PcToSnes(kChestTableDataPc + 2))}};
    auto& objects = manifest["dungeon_stream_regions"]["objects"];
    objects["data_regions"].push_back(overlap);
    objects["allocation_regions"] = nlohmann::json::array({overlap});
    std::ofstream output(manifest_cleanup.file_path, std::ios::trunc);
    output << manifest;
    ASSERT_TRUE(output.good());
  }
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  for (const bool write : {false, true}) {
    std::vector<std::string> args = {
        "--room=0x00",
        "--id=0xF99",
        "--x=20",
        "--y=52",
        "--chest-item=0x33",
        absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
        "--format=json"};
    if (write)
      args.push_back("--write");
    handlers::DungeonPlaceObjectCommandHandler handler;
    std::string output;
    const auto status = handler.Run(args, &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Object and chest save ranges overlap"));
    ExpectRomFailedClosed(output, rom, baseline);
  }
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectSaveFailureRollsBackObjectRewardAndCallerState) {
  Rom rom;
  InitializePairedChestPlacementRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  yaze::test::ScopedRomStagingFailure staging_failure;
  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--room=0x00", "--id=0xF99", "--x=20", "--y=52", "--chest-item=0x33",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);
  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(rom.size(), baseline.size);
  EXPECT_EQ(rom.dirty(), baseline.dirty);
  EXPECT_EQ(rom.filename(), baseline.filename);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectRequiredBackupFailureLeavesObjectAndRewardUnchanged) {
#if defined(_WIN32)
  GTEST_SKIP() << "NAME_MAX backup failure fixture is POSIX-only";
#else
  Rom rom;
  InitializePairedChestPlacementRom(&rom);
  const auto parent = std::filesystem::temp_directory_path();
  const long name_max = pathconf(parent.c_str(), _PC_NAME_MAX);
  if (name_max < 128) {
    GTEST_SKIP() << "Filesystem does not expose a usable NAME_MAX";
  }
  std::string filename =
      "yaze_paired_chest_backup_" +
      std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count());
  const size_t target_length = static_cast<size_t>(name_max) - 4;
  ASSERT_LT(filename.size(), target_length);
  filename.append(target_length - filename.size(), 'c');
  ScopedRomArtifactsCleanup cleanup(parent / filename);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--room=0x00", "--id=0xF99", "--x=20", "--y=52", "--chest-item=0x33",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("required ROM backup"));
  ExpectRomFailedClosed(output, rom, baseline);
#endif
}

TEST(DungeonEditCommandsTest,
     PlaceObjectDiskSaveFailureRollsBackCowPlanAndCallerRom) {
  Rom rom;
  InitializeTightObjectRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  yaze::test::ScopedRomStagingFailure staging_failure;

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const int pointer_before = ReadRoomObjectPointerPc(rom, 0);
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--id=0x0031", "--x=1", "--y=2", "--size=6",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Could not create temp ROM file"));
  EXPECT_THAT(output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), pointer_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 1);
}

TEST(DungeonEditCommandsTest,
     PlaceObjectProtectedCowRangeRejectsDryRunAndWriteBeforeMutation) {
  Rom rom;
  InitializeTightObjectRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path,
                         /*protect_allocation=*/true);
  rom.set_filename(cleanup.rom_path.string());

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  auto disk_hash_before = zelda3::ComputeSha256(cleanup.rom_path.string());
  ASSERT_TRUE(disk_hash_before.ok()) << disk_hash_before.status();
  const int pointer_before = ReadRoomObjectPointerPc(rom, 0);
  const bool dirty_before = rom.dirty();

  handlers::DungeonPlaceObjectCommandHandler handler;
  const std::vector<std::string> args = {
      "--room=0x00",
      "--id=0x0031",
      "--x=1",
      "--y=2",
      "--size=6",
      absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
      "--format=json"};

  std::string dry_output;
  const absl::Status dry_status = handler.Run(args, &rom, &dry_output);
  EXPECT_EQ(dry_status.code(), absl::StatusCode::kPermissionDenied)
      << dry_status;
  EXPECT_EQ(dry_status.message(), "Write conflict with Hack Manifest");
  EXPECT_THAT(dry_output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(dry_output, HasSubstr("\"manifest_write_policy\": \"block\""));
  EXPECT_THAT(dry_output, HasSubstr("\"preflight_status\": \"failed\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  auto disk_hash_after_dry = zelda3::ComputeSha256(cleanup.rom_path.string());
  ASSERT_TRUE(disk_hash_after_dry.ok()) << disk_hash_after_dry.status();
  EXPECT_EQ(*disk_hash_after_dry, *disk_hash_before);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), pointer_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  std::vector<std::string> write_args = args;
  write_args.push_back("--write");
  std::string write_output;
  const absl::Status write_status =
      handler.Run(write_args, &rom, &write_output);
  EXPECT_EQ(write_status.code(), dry_status.code()) << write_status;
  EXPECT_EQ(write_status.message(), dry_status.message());
  EXPECT_THAT(write_output, HasSubstr("\"mode\": \"write\""));
  EXPECT_THAT(write_output, HasSubstr("\"preflight_status\": \"failed\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  auto disk_hash_after_write = zelda3::ComputeSha256(cleanup.rom_path.string());
  ASSERT_TRUE(disk_hash_after_write.ok()) << disk_hash_after_write.status();
  EXPECT_EQ(*disk_hash_after_write, *disk_hash_before);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), pointer_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeDryRunLeavesRomDiskAndBackupsUnchanged) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"door_index\": 0"));
  EXPECT_THAT(output, HasSubstr("\"direction\": \"South\""));
  EXPECT_THAT(output, HasSubstr("\"old_type\": \"0x18\""));
  EXPECT_THAT(output, HasSubstr("\"new_type\": \"0x00\""));
  EXPECT_THAT(output, HasSubstr("\"type_pc\": \"0x060009\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     RemoveDoorDryRunLeavesRomDiskAndBackupsUnchanged) {
  Rom rom;
  InitializeTwoDoorTypeRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const auto target = zelda3::LoadRoomFromRom(&rom, 0).GetDoors()[1];
  const auto [tx, ty] = target.GetTileCoords();
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonRemoveDoorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", absl::StrFormat("--x=%d", tx),
       absl::StrFormat("--y=%d", ty), "--expect-type=0x02",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status << "\n" << output;
  EXPECT_THAT(output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"door_index\": 1"));
  EXPECT_THAT(output, HasSubstr("\"doors_before\": 2"));
  EXPECT_THAT(output, HasSubstr("\"doors_after\": 1"));
  EXPECT_THAT(output, HasSubstr("\"preserved_door_count\": 1"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     RemoveDoorAcceptsLegacyManifestOnOosrRomAndGuardsReservedRooms) {
  for (const bool reserved_room_aliases_target : {false, true}) {
    SCOPED_TRACE(reserved_room_aliases_target);
    Rom rom;
    InitializeTwoDoorTypeRom(&rom);
    // Rooms 0x128..0x13F share the empty stream after room 0's, or room
    // 0x12F shares room 0's stream, which an in-place edit would change.
    AddOosrV1Descriptor(&rom, kObjectDataPc + 0x20);
    if (reserved_room_aliases_target) {
      SetRoomObjectPointer(&rom, 0x12F, kObjectDataPc);
      rom.set_dirty(false);
    }
    ASSERT_EQ(zelda3::ResolveRoomCount(rom.vector()),
              zelda3::kMaxOosrV1DungeonRooms);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                       ".manifest.json");
    WriteRomFile(rom, cleanup.rom_path);
    WriteObjectCowManifest(manifest_cleanup.file_path);
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);

    const auto target = zelda3::LoadRoomFromRom(&rom, 0).GetDoors()[1];
    const auto [tx, ty] = target.GetTileCoords();
    const std::vector<uint8_t> before = rom.vector();
    handlers::DungeonRemoveDoorCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", absl::StrFormat("--x=%d", tx),
         absl::StrFormat("--y=%d", ty), "--expect-type=0x02",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_EQ(rom.vector(), before);
    if (reserved_room_aliases_target) {
      EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
      EXPECT_THAT(std::string(status.message()),
                  HasSubstr("shared by 2 rooms"));
      continue;
    }
    ASSERT_TRUE(status.ok()) << status << "\n" << output;
    EXPECT_THAT(output, HasSubstr("\"doors_after\": 1"));
  }
}

TEST(DungeonEditCommandsTest, RemoveDoorRejectsManifestOfAnotherTableSize) {
  Rom rom;
  InitializeTwoDoorTypeRom(&rom);
  AddOosrV1Descriptor(&rom, kObjectDataPc + 0x20);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path, false, -1,
                         zelda3::kNumberOfRooms - 1);
  const auto target = zelda3::LoadRoomFromRom(&rom, 0).GetDoors()[1];
  const auto [tx, ty] = target.GetTileCoords();
  handlers::DungeonRemoveDoorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", absl::StrFormat("--x=%d", tx),
       absl::StrFormat("--y=%d", ty), "--expect-type=0x02",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("pointer_count must equal 296 or 320 rooms (got 295)"));
}

TEST(DungeonEditCommandsTest,
     RemoveDoorRejectsStaleExpectedTypeWithoutMutation) {
  Rom rom;
  InitializeTwoDoorTypeRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonRemoveDoorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--expect-type=0x02",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("compare-and-swap"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     RemoveDoorWriteRemovesTargetAndPreservesOtherDoor) {
  Rom rom;
  InitializeTwoDoorTypeRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const zelda3::Room before_room = zelda3::LoadRoomFromRom(&rom, 0);
  ASSERT_EQ(before_room.GetDoors().size(), 2u);
  const auto [remove_x, remove_y] = before_room.GetDoors()[1].GetTileCoords();
  const auto preserved = before_room.GetDoors()[0];

  handlers::DungeonRemoveDoorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", absl::StrFormat("--x=%d", remove_x),
       absl::StrFormat("--y=%d", remove_y), "--expect-type=0x02",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status << "\n" << output;
  EXPECT_THAT(output, HasSubstr("\"mode\": \"write\""));
  EXPECT_THAT(output, HasSubstr("\"doors_after\": 1"));

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0);
  ASSERT_EQ(room.GetDoors().size(), 1u);
  EXPECT_EQ(room.GetDoors().front().EncodeBytes(), preserved.EncodeBytes());
  EXPECT_EQ(room.GetDoors().front().GetTileCoords(), preserved.GetTileCoords());
}

TEST(DungeonEditCommandsTest, RemoveDoorExpectTypePicksOneOfStackedDoors) {
  // Room 0 stacks door 0 (type 0x18) and door 1 (type 0x00) on (46,58).
  const auto run_remove = [](Rom* rom, const std::string& manifest,
                             const std::string& expect_type, bool write,
                             std::string* output) {
    handlers::DungeonRemoveDoorCommandHandler handler;
    std::vector<std::string> args = {"--room=0x00",
                                     "--x=46",
                                     "--y=58",
                                     "--expect-type=" + expect_type,
                                     "--manifest=" + manifest,
                                     "--format=json"};
    if (write) {
      args.push_back("--write");
    }
    return handler.Run(args, rom, output);
  };

  for (const auto& [expect_type, removed_index, kept_type] :
       std::vector<std::tuple<std::string, int, int>>{{"0x18", 0, 0x00},
                                                      {"0x00", 1, 0x18}}) {
    SCOPED_TRACE(expect_type);
    Rom rom;
    InitializeDoorTypeRom(&rom, /*duplicate_coordinate=*/true);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                       ".manifest.json");
    WriteRomFile(rom, cleanup.rom_path);
    WriteObjectCowManifest(manifest_cleanup.file_path);
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    ASSERT_EQ(zelda3::LoadRoomFromRom(&rom, 0).GetDoors().size(), 2u);

    std::string output;
    const absl::Status status =
        run_remove(&rom, manifest_cleanup.file_path.string(), expect_type,
                   /*write=*/true, &output);
    ASSERT_TRUE(status.ok()) << status << "\n" << output;
    EXPECT_THAT(output, HasSubstr(absl::StrFormat("\"door_index\": %d",
                                                  removed_index)));
    EXPECT_THAT(output, HasSubstr("\"doors_after\": 1"));

    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0);
    ASSERT_EQ(room.GetDoors().size(), 1u);
    EXPECT_EQ(static_cast<int>(room.GetDoors().front().type), kept_type);
    EXPECT_EQ(room.GetDoors().front().GetTileCoords(), std::make_pair(46, 58));
  }

  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);

  // No stacked door has the expected type.
  {
    Rom rom;
    InitializeDoorTypeRom(&rom, /*duplicate_coordinate=*/true);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status =
        run_remove(&rom, manifest_cleanup.file_path.string(), "0x02",
                   /*write=*/false, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr("compare-and-swap"));
    EXPECT_EQ(rom.vector(), before);
  }

  // An exact (x, y, type) duplicate stays ambiguous.
  {
    Rom rom;
    InitializeDoorTypeRom(&rom, /*duplicate_coordinate=*/true);
    rom.mutable_data()[kObjectDataPc + 11] = 0x18;
    rom.set_dirty(false);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status =
        run_remove(&rom, manifest_cleanup.file_path.string(), "0x18",
                   /*write=*/false, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Multiple doors match"));
    EXPECT_EQ(rom.vector(), before);
  }
}

TEST(DungeonEditCommandsTest,
     ListPotItemsReportsExactPositionsCoordinatesAndAddresses) {
  Rom rom;
  InitializePotItemRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonListPotItemsCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Pot Items");
  EXPECT_EQ(result.at("room_id"), "0x000");
  EXPECT_EQ(result.at("stream_pc"), "0x00E000");
  EXPECT_EQ(result.at("stream_end_pc"), "0x00E008");
  ASSERT_EQ(result.at("items").size(), 2u);
  EXPECT_EQ(result.at("items")[0].at("index"), 0);
  EXPECT_EQ(result.at("items")[0].at("position"), "0x1234");
  EXPECT_EQ(result.at("items")[0].at("tile_x"), 26);
  EXPECT_EQ(result.at("items")[0].at("tile_y"), 36);
  EXPECT_EQ(result.at("items")[0].at("item_id"), "0x56");
  EXPECT_EQ(result.at("items")[0].at("item_pc"), "0x00E002");
  EXPECT_EQ(result.at("items")[0].at("item_snes"), "0x01E002");
  EXPECT_EQ(result.at("items")[1].at("index"), 1);
  EXPECT_EQ(result.at("items")[1].at("position"), "0x5678");
  EXPECT_EQ(result.at("items")[1].at("item_id"), "0x9A");
  EXPECT_EQ(result.at("items")[1].at("item_pc"), "0x00E005");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, ListPotItemsRejectsMalformedTerminator) {
  Rom rom;
  InitializePotItemRom(&rom);
  rom.mutable_data()[kPotDataPc + 6] = 0xFF;
  rom.mutable_data()[kPotDataPc + 7] = 0x00;
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonListPotItemsCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

  EXPECT_TRUE(absl::IsDataLoss(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("truncated record"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

void SetDispatchEntry(Rom* rom, int object_id, uint16_t routine) {
  const int pc = object_id >= 0xF80 ? 0x0085F0 + (object_id - 0xF80) * 2
                                    : 0x008200 + object_id * 2;
  rom->mutable_data()[pc] = routine & 0xFF;
  rom->mutable_data()[pc + 1] = routine >> 8;
}

// Room 0: pots at (10,10), (20,10), (22,10), a hammer peg at (40,10), a pot
// object 0xFB0 whose routine is not the vanilla one at (50,20) and an
// expanded-code object 0x031 at (60,40) on the upper list, and a pot at
// (30,30) on the lower list, with one row per status.
void InitializePotPairingRom(Rom* rom) {
  InitializeTightObjectRom(rom);
  constexpr int kOtherRoomsObjectDataPc = kObjectDataPc + 0x40;
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomObjectPointer(rom, room_id, kOtherRoomsObjectDataPc);
  }
  WriteEmptyObjectStream(rom, kOtherRoomsObjectDataPc);

  std::vector<uint8_t> stream = {0x00, 0x00};
  const auto append_object = [&stream](const zelda3::RoomObject& object) {
    const auto bytes = object.EncodeObjectToBytes();
    stream.insert(stream.end(), {bytes.b1, bytes.b2, bytes.b3});
  };
  append_object(zelda3::RoomObject(0xFAF, 10, 10, 0, 0));
  append_object(zelda3::RoomObject(0x0BC, 20, 10, 1, 0));
  append_object(zelda3::RoomObject(0xF96, 40, 10, 0, 0));
  append_object(zelda3::RoomObject(0xFB0, 50, 20, 0, 0));
  append_object(zelda3::RoomObject(0x031, 60, 40, 0, 0));
  stream.insert(stream.end(), {0xFF, 0xFF});
  append_object(zelda3::RoomObject(0xFAF, 30, 30, 0, 1));
  stream.insert(stream.end(), {0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF});
  ASSERT_TRUE(rom->WriteVector(kObjectDataPc, std::move(stream)).ok());

  SetDispatchEntry(rom, 0x0BC, 0xB376);
  SetDispatchEntry(rom, 0xF96, 0xB493);
  SetDispatchEntry(rom, 0xFAF, 0xB395);
  SetDispatchEntry(rom, 0xFB0, 0xB540);
  SetDispatchEntry(rom, 0x031, 0xB53C);
  ASSERT_TRUE(rom->WriteVector(0x00B53C, {0x22, 0x17, 0x80, 0x2C}).ok());

  SetRoomPotItemPointer(rom, 0, kPotDataPc);
  ASSERT_TRUE(rom->WriteVector(kPotDataPc, {0x14, 0x05, 0x0B,  // paired
                                            0x2C, 0x25, 0x0C,  // lower plane
                                            0x96, 0x05, 0x0D,  // (11,11)
                                            0x50, 0x05, 0x0E,  // the peg
                                            0x00, 0x0A, 0x0F,  // nothing
                                            0x15, 0x05, 0x10,  // bit 0 set
                                            0x3C, 0x2F, 0x11,  // lower pot
                                            0x7C, 0x15, 0x12,  // (62,42)
                                            0xFF, 0xFF})
                  .ok());
  rom->set_dirty(false);
}

TEST(DungeonEditCommandsTest,
     DescribeRelationshipsBindsLiftableAndSpriteSources) {
  Rom rom;
  InitializePotPairingRom(&rom);
  WriteLong(&rom, zelda3::kRoomHeaderPointer,
            PcToSnes(kRoomHeaderPointerTablePc));
  const uint32_t header_snes = PcToSnes(kRoomHeaderDataPc);
  rom.mutable_data()[zelda3::kRoomHeaderPointerBank] = header_snes >> 16;
  rom.mutable_data()[kRoomHeaderPointerTablePc] = header_snes & 0xFF;
  rom.mutable_data()[kRoomHeaderPointerTablePc + 1] = (header_snes >> 8) & 0xFF;
  rom.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
  rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
  for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
    SetRoomSpritePointer(&rom, SnesToPc(0x098000), room, zelda3::kSpritesData);
  }
  // A small-key marker belongs to the preceding sprite and consumes no actor slot.
  WriteSpriteStream(&rom, zelda3::kSpritesData, 0,
                    {3, 4, 0x10, 0xFE, 0, 0xE4, 0xFF});
  rom.set_dirty(false);
  const auto before = rom.vector();
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--room=0x00", "--include-relationships", "--format=json"},
                  &rom, &output);
  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  EXPECT_EQ(report.at("inspection").at("runtime_qualified"), false);
  EXPECT_EQ(
      report.at("inspection").at("rom_body_sha256").get<std::string>().size(),
      64u);
  EXPECT_EQ(report.at("shared_palette").at("status"), "unavailable");
  EXPECT_EQ(report.at("direct_entrances").at("layout"), "legacy");
  EXPECT_TRUE(report.contains("staircase_resolution"));
  const auto& pot = report.at("pot_items");
  const int slot = pot.at("items").at(0).at("liftable_slot");
  const int index = pot.at("liftables").at("slots").at(slot).at("object_index");
  EXPECT_EQ(report.at("objects").at(index).at("object_id"), "0xFAF");
  EXPECT_EQ(report.at("objects").at(index).at("decoded_object_index"), index);
  EXPECT_EQ(pot.at("liftables").at("slots").at(slot).at("object_source"),
            "room_object_stream");
  EXPECT_EQ(report.at("objects").at(index).at("object_list"), 0);
  ASSERT_EQ(report.at("sprites").size(), 1u);
  EXPECT_EQ(report.at("sprites").at(0).at("index"), 0);
  EXPECT_EQ(report.at("sprites").at(0).at("key_drop"), 1);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     DescribeRelationshipsRejectsUnreadableSelectedHeader) {
  Rom rom;
  InitializePotPairingRom(
      &rom);  // Valid room objects, invalid header pointer table.
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--room=0x00", "--include-relationships", "--format=json"},
                  &rom, &output);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("room-header pointer"),
            std::string::npos);
}

TEST(DungeonEditCommandsTest,
     ResolveRoomHeaderPcStrictSupportsOosrV2BehindJslAndRejectsBadLayouts) {
  Rom base_rom;
  InitializePotPairingRom(&base_rom);
  base_rom.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
  base_rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
  for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
    SetRoomSpritePointer(&base_rom, SnesToPc(0x098000), room,
                         zelda3::kSpritesData);
  }
  WriteSpriteStream(&base_rom, zelda3::kSpritesData, 0, {0xFF});

  std::vector<uint8_t> bytes = base_rom.vector();
  bytes.resize(0x240000, 0);
  yaze::test::InstallExpandedEntranceLoader(bytes);
  const auto put16 = [&](size_t pc, uint16_t v) {
    bytes[pc] = v & 0xFF;
    bytes[pc + 1] = (v >> 8) & 0xFF;
  };
  constexpr uint8_t descriptor[] = {'O',  'O',  'S',  'R', 2,    0,    0x50, 1,
                                    0xBC, 0xEA, 9,    0,   0xA0, 0xFE, 0x0F, 0,
                                    0xFF, 0,    0x40, 1,   0,    0xFE, 0x22, 0,
                                    0,    0xEC, 9,    0,   0xF0, 0xFE, 0x0F, 0};
  std::copy(std::begin(descriptor), std::end(descriptor),
            bytes.begin() + zelda3::kExpandedRoomMetadataPc);
  // $01:B5DC JSL OOSR2_LoadHeaderPtr ($6C:A879) overwrites kRoomHeaderPointer.
  constexpr std::array<uint8_t, 4> jsl_hook{0x22, 0x79, 0xA8, 0x6C};
  std::copy(jsl_hook.begin(), jsl_hook.end(),
            bytes.begin() + zelda3::kRoomHeaderPointer - 1);

  put16(zelda3::Oosr2RoomInspection::HeaderSlot(0x065), 0x8806);
  put16(zelda3::Oosr2RoomInspection::HeaderSlot(0x130), 0x8840);
  put16(zelda3::Oosr2RoomInspection::HeaderSlot(0x14C), 0x9020);
  // Leave room 0x14D unstaged (0x0000).

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  const auto orig_pc = handlers::ResolveRoomHeaderPcStrict(rom, 0x065);
  ASSERT_TRUE(orig_pc.ok()) << orig_pc.status();
  EXPECT_EQ(*orig_pc, 0x110806u);

  const auto v1_pc = handlers::ResolveRoomHeaderPcStrict(rom, 0x130);
  ASSERT_TRUE(v1_pc.ok()) << v1_pc.status();
  EXPECT_EQ(*v1_pc, 0x110840u);

  const auto v2_pc = handlers::ResolveRoomHeaderPcStrict(rom, 0x14C);
  ASSERT_TRUE(v2_pc.ok()) << v2_pc.status();
  EXPECT_EQ(*v2_pc, 0x111020u);

  const auto unstaged = handlers::ResolveRoomHeaderPcStrict(rom, 0x14D);
  EXPECT_EQ(unstaged.status().code(), absl::StatusCode::kFailedPrecondition);

  handlers::DungeonDescribeRoomCommandHandler describe_handler;
  std::string output;
  const auto describe_status = describe_handler.Run(
      {"--room=0x65", "--include-relationships", "--format=json"}, &rom,
      &output);
  ASSERT_TRUE(describe_status.ok()) << describe_status;
  const auto report = nlohmann::json::parse(output);
  EXPECT_EQ(report.at("inspection").at("room_header_pc"), "0x110806");

  // Malformed OOSR v2 descriptor fails closed instead of using JSL operand.
  auto bad_desc = bytes;
  bad_desc[zelda3::kExpandedRoomMetadataPc + 0x14] = 1;
  ASSERT_TRUE(rom.LoadFromData(bad_desc).ok());
  EXPECT_EQ(handlers::ResolveRoomHeaderPcStrict(rom, 0x065).status().code(),
            absl::StatusCode::kFailedPrecondition);

  // Bare $01:B5DC JSL without an OOSR v2 descriptor also fails strictly.
  auto bare_jsl = bytes;
  std::fill(bare_jsl.begin() + zelda3::kExpandedRoomMetadataPc,
            bare_jsl.begin() + zelda3::kExpandedRoomMetadataPc + 6, 0);
  ASSERT_TRUE(rom.LoadFromData(bare_jsl).ok());
  EXPECT_EQ(handlers::ResolveRoomHeaderPcStrict(rom, 0x065).status().code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(DungeonEditCommandsTest, DescribeRelationshipsRejectsUnknownObjectLoader) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  // The ordinary table operand still looks usable, but the compiled loader
  // jumps elsewhere. A dossier must inspect the actual object owner.
  for (uint8_t opcode : {0x22, 0x4C, 0x5C}) {
    SCOPED_TRACE(static_cast<int>(opcode));
    rom.mutable_data()[0x8745] = opcode;
    const auto before = rom.vector();
    handlers::DungeonDescribeRoomCommandHandler handler;
    std::string output;
    const auto status =
        handler.Run({"--room=0", "--include-relationships", "--format=json"},
                    &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status));
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Unsupported compiled room-object loader"));
    EXPECT_EQ(rom.vector(), before);
  }
}

TEST(DungeonEditCommandsTest,
     DescribeWithoutRelationshipsRejectsObjectLoadFailure) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  rom.mutable_data()[0x8745] = 0x22;
  const auto before = rom.vector();
  for (bool include_objects : {false, true}) {
    SCOPED_TRACE(include_objects);
    handlers::DungeonDescribeRoomCommandHandler handler;
    std::vector<std::string> args = {"--room=0", "--format=json"};
    if (include_objects)
      args.push_back("--include-objects");
    std::string output;
    const auto status = handler.Run(args, &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status));
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Unsupported compiled room-object loader"));
    EXPECT_EQ(rom.vector(), before);
  }
}

TEST(DungeonEditCommandsTest, DescribeRelationshipsRefusesUnknownRoom) {
  Rom rom;
  InitializePotPairingRom(&rom);
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  EXPECT_EQ(
      handler.Run({"--room=0x128", "--include-relationships"}, &rom, &output)
          .code(),
      absl::StatusCode::kOutOfRange);
}

TEST(DungeonEditCommandsTest, ListPotItemsPairsRowsWithReplayedLiftables) {
  Rom rom;
  InitializePotPairingRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonListPotItemsCommandHandler handler;
  std::string output;
  ASSERT_TRUE(
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output).ok());
  const auto plain = nlohmann::json::parse(output).at("Dungeon Pot Items");
  EXPECT_FALSE(plain.contains("liftables"));
  EXPECT_FALSE(plain.at("items")[0].contains("pair_status"));

  output.clear();
  const absl::Status status = handler.Run(
      {"--room=0x00", "--pair-liftables", "--format=json"}, &rom, &output);
  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output).at("Dungeon Pot Items");
  const auto& items = result.at("items");
  ASSERT_EQ(items.size(), 8u);
  const char* statuses[] = {
      "paired",   "plane_mismatch", "off_anchor", "non_revealing_target",
      "orphaned", "extra_bits",     "paired",     "unmodeled_target"};
  const int matched_slots[] = {0, 2, 0, 3, -1, 0, 5, -1};
  for (int i = 0; i < 8; ++i) {
    EXPECT_EQ(items[i].at("pair_status"), statuses[i]) << i;
    if (matched_slots[i] >= 0) {
      EXPECT_EQ(items[i].at("liftable_slot"), matched_slots[i]) << i;
    } else {
      EXPECT_FALSE(items[i].contains("liftable_slot")) << i;
    }
  }
  EXPECT_EQ(items[1].at("plane"), "lower");
  EXPECT_EQ(items[6].at("pixel_x"), 240);
  EXPECT_EQ(items[6].at("pixel_y"), 240);
  EXPECT_FALSE(items[0].contains("liftable_routine_hooked"));
  EXPECT_EQ(items[7].at("unmodeled_object_index"), 4);
  EXPECT_FALSE(items[4].contains("unmodeled_object_index"));

  const auto& liftables = result.at("liftables");
  const auto& slots = liftables.at("slots");
  ASSERT_EQ(slots.size(), 6u);
  EXPECT_EQ(slots[0].at("draw_routine"), "vanilla");
  EXPECT_EQ(slots[0].at("routine"), "0x01B395");
  EXPECT_EQ(slots[0].at("kind"), "pot");
  EXPECT_EQ(slots[0].at("attribute"), "0x70");
  EXPECT_EQ(slots[0].at("position"), "0x0514");
  EXPECT_EQ(slots[0].at("object_id"), "0xFAF");
  EXPECT_EQ(slots[0].at("drop"), "paired");
  EXPECT_EQ(slots[0].at("drop_index"), 0);
  EXPECT_EQ(slots[1].at("object_index"), 1);
  EXPECT_EQ(slots[1].at("tile_x"), 20);
  EXPECT_EQ(slots[1].at("drop"), "no_drop_row");
  EXPECT_EQ(slots[2].at("position"), "0x052C");
  EXPECT_EQ(slots[2].at("drop"), "no_drop_row");
  EXPECT_EQ(slots[3].at("kind"), "hammer_peg");
  EXPECT_FALSE(slots[3].contains("drop"));
  EXPECT_EQ(slots[3].at("draw_routine"), "vanilla");
  EXPECT_EQ(slots[4].at("object_id"), "0xFB0");
  EXPECT_EQ(slots[4].at("draw_routine"), "hooked");
  EXPECT_EQ(slots[4].at("routine"), "0x01B540");
  EXPECT_EQ(slots[4].at("drop"), "no_drop_row");
  EXPECT_EQ(slots[5].at("plane"), "lower");
  EXPECT_EQ(slots[5].at("object_list"), 1);
  EXPECT_EQ(slots[5].at("drop_index"), 6);
  EXPECT_EQ(liftables.at("paired_drops"), 2);
  EXPECT_EQ(liftables.at("unpaired_drops"), 6);
  EXPECT_EQ(liftables.at("liftables_without_drop"), 3);
  EXPECT_EQ(liftables.at("hooked_slots"), 1);
  const auto& unmodeled = liftables.at("unmodeled_objects");
  ASSERT_EQ(unmodeled.size(), 1u);
  EXPECT_EQ(unmodeled[0].at("object_index"), 4);
  EXPECT_EQ(unmodeled[0].at("object_id"), "0x031");
  EXPECT_EQ(unmodeled[0].at("routine"), "0x01B53C");
  EXPECT_EQ(unmodeled[0].at("jump_target"), "0x2C8017");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetPotItemDryRunLeavesRomDiskAndBackupsUnchanged) {
  Rom rom;
  InitializePotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WritePotItemManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"position\": \"0x1234\""));
  EXPECT_THAT(output, HasSubstr("\"old_item\": \"0x56\""));
  EXPECT_THAT(output, HasSubstr("\"new_item\": \"0x06\""));
  EXPECT_THAT(output, HasSubstr("\"item_pc\": \"0x00E002\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     SetPotItemRequiresManifestAndExactPositionItemCas) {
  handlers::DungeonSetPotItemCommandHandler handler;

  {
    Rom rom;
    InitializePotItemRom(&rom);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x00", "--index=0", "--expect-position=0x1234",
                     "--expect-item=0x56", "--item=0x06", "--format=json"},
                    &rom, &output);
    EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }

  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path);
  for (const auto& [position, item] :
       std::array<std::pair<const char*, const char*>, 2>{
           {{"0x1235", "0x56"}, {"0x1234", "0x57"}}}) {
    SCOPED_TRACE(absl::StrFormat("%s/%s", position, item));
    Rom rom;
    InitializePotItemRom(&rom);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--index=0",
         "--expect-position=" + std::string(position),
         "--expect-item=" + std::string(item), "--item=0x06",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("compare-and-swap failed"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest,
     SetPotItemRejectsSharedOverlappingAndInteriorPointers) {
  struct Case {
    int pointer_pc;
    const char* message;
  };
  const std::array<Case, 3> cases = {{
      {kPotDataPc, "shared by 2 rooms"},
      {kPotDataPc + 3, "overlaps PC range"},
      {kPotDataPc + 2, "Pot-item stream inventory is invalid at room 0x001"},
  }};
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path);

  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.message);
    Rom rom;
    InitializePotItemRom(&rom);
    SetRoomPotItemPointer(&rom, 1, test_case.pointer_pc);
    rom.set_dirty(false);
    const std::vector<uint8_t> before = rom.vector();

    handlers::DungeonSetPotItemCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--index=0", "--expect-position=0x1234",
         "--expect-item=0x56", "--item=0x06",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);

    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr(test_case.message));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest,
     SetPotItemRejectsMalformedSelectedStreamAndPartialInventory) {
  handlers::DungeonSetPotItemCommandHandler handler;

  {
    Rom rom;
    InitializePotItemRom(&rom);
    rom.mutable_data()[kPotDataPc + 6] = 0xFF;
    rom.mutable_data()[kPotDataPc + 7] = 0x00;
    rom.set_dirty(false);
    ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                       ".manifest.json");
    WritePotItemManifest(manifest_cleanup.file_path);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--index=0", "--expect-position=0x1234",
         "--expect-item=0x56", "--item=0x06",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Pot-item stream inventory is invalid"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }

  {
    Rom rom;
    InitializePotItemRom(&rom);
    ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                       ".manifest.json");
    WritePotItemManifest(manifest_cleanup.file_path, /*protected_pc=*/-1,
                         /*pointer_count=*/zelda3::kNumberOfRooms - 1);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--index=0", "--expect-position=0x1234",
         "--expect-item=0x56", "--item=0x06",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("pointer_count must equal 296 rooms"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest,
     SetPotItemRejectsMalformedPredecessorThatConsumesSelectedBytes) {
  Rom rom;
  InitializePotItemRom(&rom);
  constexpr int kMalformedPredecessorPc = kPotDataPc - 1;
  rom.mutable_data()[kMalformedPredecessorPc] = 0x00;
  SetRoomPotItemPointer(&rom, 1, kMalformedPredecessorPc);
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path, /*protected_pc=*/-1,
                       /*pointer_count=*/zelda3::kNumberOfRooms,
                       /*data_start_pc=*/kMalformedPredecessorPc);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Pot-item stream inventory is invalid at room 0x001"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetPotItemRejectsUnrelatedMalformedRoomInCompleteInventory) {
  Rom rom;
  InitializePotItemRom(&rom);
  SetRoomPotItemPointer(&rom, 1, kOtherPotDataPc + 2);
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Pot-item stream inventory is invalid at room 0x001"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetPotItemRejectsProtectedByteWithoutMutationOrArtifacts) {
  Rom rom;
  InitializePotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WritePotItemManifest(manifest_cleanup.file_path, kPotItemBytePc);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("conflicts with Hack Manifest"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
}

TEST(DungeonEditCommandsTest, SetPotItemWriteChangesOneByteBacksUpAndReopens) {
  Rom rom;
  InitializePotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WritePotItemManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"mode\": \"write\""));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_status\": \"saved\""));
  EXPECT_THAT(output, HasSubstr("\"readback_status\": \"pre_save_verified\""));
  std::vector<uint8_t> expected = before;
  expected[kPotItemBytePc] = 0x06;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
  EXPECT_FALSE(rom.dirty());

  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  zelda3::Room reopened_room(0, &reopened);
  reopened_room.LoadPotItems();
  ASSERT_EQ(reopened_room.GetPotItems().size(), 2u);
  EXPECT_EQ(reopened_room.GetPotItems()[0].position, 0x1234);
  EXPECT_EQ(reopened_room.GetPotItems()[0].item, 0x06);
  EXPECT_EQ(reopened_room.GetPotItems()[1].position, 0x5678);
  EXPECT_EQ(reopened_room.GetPotItems()[1].item, 0x9A);
}

TEST(DungeonEditCommandsTest,
     ListPotItemsReadsBankNamedByRevealPotItemOperand) {
  Rom rom;
  InitializeRelocatedPotItemRom(&rom);
  // Bank $01 decoy at the same pointer word must not be read.
  ASSERT_TRUE(rom.WriteVector(0x008000, {0xAA, 0xAA, 0xBB, 0xFF, 0xFF}).ok());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonListPotItemsCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Pot Items");
  EXPECT_EQ(result.at("stream_pc"), "0x2D0000");
  EXPECT_EQ(result.at("stream_end_pc"), "0x2D0008");
  ASSERT_EQ(result.at("items").size(), 2u);
  EXPECT_EQ(result.at("items")[0].at("position"), "0x1234");
  EXPECT_EQ(result.at("items")[0].at("item_id"), "0x56");
  EXPECT_EQ(result.at("items")[0].at("item_pc"), "0x2D0002");
  EXPECT_EQ(result.at("items")[0].at("item_snes"), "0x5A8002");
  EXPECT_EQ(result.at("items")[1].at("position"), "0x5678");
  EXPECT_EQ(result.at("items")[1].at("item_id"), "0x9A");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());

  // The same pointer word resolves into bank $01 once the operand says so.
  SetPotItemBankOperand(&rom, 0x01);
  rom.set_dirty(false);
  std::string vanilla_output;
  const absl::Status vanilla_status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &vanilla_output);
  ASSERT_TRUE(vanilla_status.ok()) << vanilla_status;
  const auto vanilla_report = nlohmann::json::parse(vanilla_output);
  const auto& vanilla_result = vanilla_report.at("Dungeon Pot Items");
  EXPECT_EQ(vanilla_result.at("stream_pc"), "0x008000");
  ASSERT_EQ(vanilla_result.at("items").size(), 1u);
  EXPECT_EQ(vanilla_result.at("items")[0].at("position"), "0xAAAA");
  EXPECT_EQ(vanilla_result.at("items")[0].at("item_snes"), "0x018002");
}

namespace {

void InitializeOosrV2ObjectDoorRom(Rom* rom) {
  InitializeTightObjectRom(rom);
  // Populate rooms 0x128..0x13F in the primary 320-room table.
  for (int room_id = zelda3::kNumberOfRooms;
       room_id < zelda3::kMaxOosrV1DungeonRooms; ++room_id) {
    SetRoomObjectPointer(rom, room_id, kObjectDataPc + 10);
  }
  for (int room_id = 0; room_id < zelda3::kMaxOosrV1DungeonRooms; ++room_id) {
    const int base = room_id == 0 ? kObjectDataPc : kObjectDataPc + 10;
    WriteLong(rom, zelda3::kDoorPointers + room_id * 3, PcToSnes(base + 8));
  }

  // Write a valid OOSR v2 descriptor (336 rooms) with unstaged v2 slots
  // (0x000000 in $22:FE20 object pointers and $22:FE50 door pointers).
  auto* bytes = rom->mutable_data();
  const uint32_t d = zelda3::kExpandedRoomMetadataPc;
  std::fill(bytes + d, bytes + d + zelda3::kExpandedRoomMetadataSize, 0);
  std::copy(zelda3::kExpandedRoomMetadataMagic.begin(),
            zelda3::kExpandedRoomMetadataMagic.end(), bytes + d);
  bytes[d + 4] = 0x02;
  bytes[d + 6] = zelda3::kMaxOosrV2DungeonRooms & 0xFF;
  bytes[d + 7] = zelda3::kMaxOosrV2DungeonRooms >> 8;
  WriteLong(rom, d + 0x08, zelda3::kOosrV1SpritePointersSnes);
  WriteLong(rom, d + 0x0C, zelda3::kOosrV1MessageIdsSnes);
  bytes[d + 0x10] = 0xFF;
  bytes[d + 0x11] = 0x00;
  bytes[d + 0x12] = zelda3::kOosrV2RoomBase & 0xFF;
  bytes[d + 0x13] = zelda3::kOosrV2RoomBase >> 8;
  WriteLong(rom, d + 0x14, zelda3::kOosrV2HeaderPointersSnes);
  WriteLong(rom, d + 0x18, zelda3::kOosrV2SpritePointersSnes);
  WriteLong(rom, d + 0x1C, zelda3::kOosrV2MessageIdsSnes);

  // Stage a valid v2 header pointer for room 0x0147 in bank $22.
  const uint32_t v2_hdr_slot =
      SnesToPc(zelda3::kOosrV2HeaderPointersSnes) + (0x147 - 0x140) * 2u;
  constexpr uint32_t kV2RoomHeaderPc = 0x117C00;
  const uint16_t header_word = PcToSnes(kV2RoomHeaderPc) & 0xFFFFu;
  bytes[v2_hdr_slot] = header_word & 0xFFu;
  bytes[v2_hdr_slot + 1] = (header_word >> 8) & 0xFFu;

  // Give every fixed layout an empty body ($FF $FF) so CheckDoorLayout sees
  // valid empty structure on the synthetic ROM.
  for (const int layout_snes : zelda3::kRoomLayoutPointers) {
    const uint32_t layout_pc = SnesToPc(layout_snes);
    bytes[layout_pc] = 0xFF;
    bytes[layout_pc + 1] = 0xFF;
  }
  rom->set_dirty(false);
}

}  // namespace

TEST(DungeonEditCommandsTest, SplitRoomsHaveNoWritablePotSlot) {
  Rom rom;
  InitializeOosrV2ObjectDoorRom(&rom);
  SetPotItemBankOperand(&rom, 1);
  SetRoomPotItemPointer(&rom, 0x13F, 0xE000);
  auto* bytes = rom.mutable_data();
  bytes[0xE000] = bytes[0xE001] = 0xFF;
  SetRoomPotItemPointer(&rom, 0x140, 0xE000);
  const int past = zelda3::kRoomItemsPointers + 2 * 0x14C;
  bytes[past] = 8;
  bytes[past + 1] = 9;
  rom.set_dirty(false);
  const auto before = rom.vector();
  handlers::DungeonListPotItemsCommandHandler list;
  handlers::DungeonSetPotItemCommandHandler set;
  handlers::DungeonAppendPotItemCommandHandler append;
  std::string output;
  ASSERT_TRUE(list.Run({"--room=0x13F", "--format=json"}, &rom, &output).ok());
  EXPECT_EQ(
      nlohmann::json::parse(output).at("Dungeon Pot Items").at("stream_pc"),
      "0x00E000");
  for (const std::string arg : {"--room=0x140", "--room=0x14C"}) {
    output.clear();
    const auto status = list.Run({arg, "--format=json"}, &rom, &output);
    ASSERT_TRUE(status.ok()) << status;
    const auto row = nlohmann::json::parse(output).at("Dungeon Pot Items");
    EXPECT_TRUE(row.at("implicit_empty").get<bool>());
    EXPECT_FALSE(row.contains("pointer_slot_pc"));
    EXPECT_TRUE(row.at("items").empty());
    const auto overwrite =
        set.Run({arg, "--index=0", "--expect-position=0", "--expect-item=0",
                 "--item=1", "--manifest=unused.json"},
                &rom, &output);
    const auto add =
        append.Run({arg, "--x=1", "--y=1", "--item=1", "--expect-count=0",
                    "--expect-stream-sha256=" + std::string(64, '0'),
                    "--manifest=unused.json"},
                   &rom, &output);
    for (const auto& denied : {overwrite, add}) {
      EXPECT_EQ(denied.code(), absl::StatusCode::kFailedPrecondition);
      EXPECT_EQ(denied.message(), "Room has no pot-item pointer slot");
    }
  }
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  bytes[zelda3::kRoomItemsPointers + 2 * 0x13F + 1] = 9;
  EXPECT_FALSE(list.Run({"--room=0x13F"}, &rom, &output).ok());
}

TEST(DungeonEditCommandsTest,
     OosrV2ObjectBootstrapHouseExitStackingAndDoorRemoval) {
  Rom rom;
  InitializeOosrV2ObjectDoorRom(&rom);
  ASSERT_EQ(zelda3::ResolveRoomCount(rom.vector()),
            zelda3::kMaxOosrV2DungeonRooms);

  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path, false, -1,
                         zelda3::kMaxOosrV1DungeonRooms);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::string manifest_arg =
      absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string());
  const uint32_t v2_obj_slot =
      SnesToPc(zelda3::kOosrV2ObjectPointersSnes) + (0x147 - 0x140) * 3u;
  const uint32_t v2_door_slot =
      SnesToPc(zelda3::kOosrV2DoorPointersSnes) + (0x147 - 0x140) * 3u;

  // 1. Bootstrap an unstaged OOSR v2 room (0x0147) via dungeon-place-object.
  {
    handlers::DungeonPlaceObjectCommandHandler handler;
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x0147", "--id=0x0031", "--x=2", "--y=4",
                     "--size=2", manifest_arg, "--write", "--format=json"},
                    &rom, &output);
    ASSERT_TRUE(status.ok()) << status << "\n" << output;
    EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));

    const uint32_t obj_snes = *rom.ReadLong(v2_obj_slot);
    const uint32_t door_snes = *rom.ReadLong(v2_door_slot);
    EXPECT_NE(obj_snes, 0u);
    EXPECT_NE(door_snes, 0u);
    EXPECT_NE(obj_snes & 0x800000u, 0u);
    EXPECT_NE(door_snes & 0x800000u, 0u);

    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0x0147);
    ASSERT_EQ(room.GetTileObjects().size(), 1u);
    EXPECT_EQ(room.GetTileObjects()[0].id_, 0x0031);
  }

  // 2. Stack house exit door pair (0x00 + 0x12) on South pos=1, and reject an
  //    invalid duplicate/third door type on the same slot.
  {
    handlers::DungeonPlaceDoorCommandHandler handler;
    std::string output;
    ASSERT_TRUE(
        handler
            .Run({"--room=0x0147", "--dir=south", "--pos=1", "--type=0x00",
                  manifest_arg, "--write", "--format=json"},
                 &rom, &output)
            .ok())
        << output;

    output.clear();
    ASSERT_TRUE(
        handler
            .Run({"--room=0x0147", "--dir=south", "--pos=1", "--type=0x12",
                  manifest_arg, "--write", "--format=json"},
                 &rom, &output)
            .ok())
        << output;

    output.clear();
    ASSERT_TRUE(handler
                    .Run({"--room=0x0147", "--dir=south", "--type=0x00",
                          "--list-positions", "--format=json"},
                         &rom, &output)
                    .ok())
        << output;
    const auto placement =
        nlohmann::json::parse(output).at("Door Placement Candidates");
    const auto& slots = placement.at("candidates");
    ASSERT_EQ(slots.size(), 12u);
    EXPECT_EQ(slots.at(1).at("slot_available"), false);
    EXPECT_EQ(slots.at(0).at("slot_available"), true);
    EXPECT_EQ(slots.at(0).at("pre_edit_foot_route"), "unverified");
    EXPECT_EQ(slots.at(0).at("receiving_fixed_ceiling"), "interior_slot");
    EXPECT_EQ(placement.at("receiving_landing"), "unverified");

    // Duplicate 0x00 or conflicting 0x18 on the stacked slot must fail closed.
    for (const char* bad_type : {"--type=0x00", "--type=0x12", "--type=0x18"}) {
      output.clear();
      const absl::Status dup_status =
          handler.Run({"--room=0x0147", "--dir=south", "--pos=1", bad_type,
                       manifest_arg, "--format=json"},
                      &rom, &output);
      EXPECT_TRUE(absl::IsFailedPrecondition(dup_status))
          << bad_type << ": " << dup_status;
      EXPECT_THAT(std::string(dup_status.message()),
                  HasSubstr("Door slot already used"));
    }

    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0x0147);
    ASSERT_EQ(room.GetDoors().size(), 2u);
    EXPECT_EQ(static_cast<uint8_t>(room.GetDoors()[0].type), 0x00);
    EXPECT_EQ(static_cast<uint8_t>(room.GetDoors()[1].type), 0x12);
  }

  // 3. Remove the stacked 0x12 door via OOSR v2 split-table door removal and
  //    verify 0x00 survives cleanly on cold reopen.
  {
    const auto [tx, ty] =
        zelda3::LoadRoomFromRom(&rom, 0x0147).GetDoors()[1].GetTileCoords();
    handlers::DungeonRemoveDoorCommandHandler handler;
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x0147", absl::StrFormat("--x=%d", tx),
                     absl::StrFormat("--y=%d", ty), "--expect-type=0x12",
                     manifest_arg, "--write", "--format=json"},
                    &rom, &output);
    ASSERT_TRUE(status.ok()) << status << "\n" << output;
    EXPECT_THAT(output, HasSubstr("\"doors_before\": 2"));
    EXPECT_THAT(output, HasSubstr("\"doors_after\": 1"));

    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0x0147);
    ASSERT_EQ(room.GetDoors().size(), 1u);
    EXPECT_EQ(static_cast<uint8_t>(room.GetDoors()[0].type), 0x00);
  }

  // 4. The layer-swap marker shares the same slot, and nothing joins the pair.
  {
    handlers::DungeonPlaceDoorCommandHandler handler;
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x0147", "--dir=south", "--pos=1", "--type=0x16",
                     manifest_arg, "--write", "--format=json"},
                    &rom, &output);
    ASSERT_TRUE(status.ok()) << status << "\n" << output;
    for (const char* third :
         {"--type=0x00", "--type=0x12", "--type=0x16", "--type=0x18"}) {
      output.clear();
      const absl::Status refused =
          handler.Run({"--room=0x0147", "--dir=south", "--pos=1", third,
                       manifest_arg, "--format=json"},
                      &rom, &output);
      EXPECT_TRUE(absl::IsFailedPrecondition(refused))
          << third << ": " << refused;
      EXPECT_THAT(std::string(refused.message()),
                  HasSubstr("Door slot already used"));
    }

    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0x0147);
    ASSERT_EQ(room.GetDoors().size(), 2u);
    EXPECT_EQ(static_cast<uint8_t>(room.GetDoors()[0].type), 0x00);
    EXPECT_EQ(static_cast<uint8_t>(room.GetDoors()[1].type), 0x16);
  }
}

TEST(DungeonEditCommandsTest,
     OosrV2ProtectedPointerSlotsEnforceManifestBlocking) {
  Rom rom;
  InitializeOosrV2ObjectDoorRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const uint32_t v2_obj_slot =
      SnesToPc(zelda3::kOosrV2ObjectPointersSnes) + (0x147 - 0x140) * 3u;
  const uint32_t v2_door_slot =
      SnesToPc(zelda3::kOosrV2DoorPointersSnes) + (0x147 - 0x140) * 3u;

  for (const uint32_t protected_slot : {v2_obj_slot, v2_door_slot}) {
    SCOPED_TRACE(absl::StrFormat("protected_pc=0x%06X", protected_slot));
    WriteObjectCowManifest(manifest_cleanup.file_path, false,
                           static_cast<int>(protected_slot),
                           zelda3::kMaxOosrV1DungeonRooms);
    const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
    handlers::DungeonPlaceObjectCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x0147", "--id=0x0031", "--x=2", "--y=4", "--size=2",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--write", "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Write conflict with Hack Manifest"));
    EXPECT_EQ(rom.vector(), baseline.bytes);
    EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
    EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  }
}

}  // namespace
}  // namespace yaze::cli
