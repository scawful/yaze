#include "unit/cli/dungeon_edit_commands_test_support.h"

namespace yaze::cli {
namespace {

using namespace dungeon_edit_test_support;

TEST(DungeonEditCommandsTest, ListPotItemsRejectsUnreadableOperandBank) {
  for (const int bank_value : {0x7E, 0x7F, 0xFE, 0xFF}) {
    const auto bank = static_cast<uint8_t>(bank_value);
    SCOPED_TRACE(absl::StrFormat("bank 0x%02X", bank));
    Rom rom;
    InitializeRelocatedPotItemRom(&rom);
    SetPotItemBankOperand(&rom, bank);
    rom.set_dirty(false);
    const std::vector<uint8_t> before = rom.vector();

    handlers::DungeonListPotItemsCommandHandler handler;
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr(absl::StrFormat("pot-item data bank 0x%02X", bank)));
    EXPECT_THAT(std::string(status.message()), HasSubstr("0x00E6C8"));
    EXPECT_EQ(rom.vector(), before);
  }
}

TEST(DungeonEditCommandsTest,
     SetPotItemAcceptsBank5AManifestWhenOperandIsBank5A) {
  Rom rom;
  InitializeRelocatedPotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteRelocatedPotItemManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const std::string manifest_arg =
      absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string());

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string dry_output;
  const absl::Status dry = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06", manifest_arg, "--format=json"},
      &rom, &dry_output);
  ASSERT_TRUE(dry.ok()) << dry << "\n" << dry_output;
  EXPECT_THAT(dry_output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(dry_output, HasSubstr("0x2D0002"));
  EXPECT_THAT(dry_output, HasSubstr("0x5A8002"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--index=0", "--expect-position=0x1234",
                   "--expect-item=0x56", "--item=0x06", manifest_arg, "--write",
                   "--format=json"},
                  &rom, &output);
  ASSERT_TRUE(status.ok()) << status << "\n" << output;
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_status\": \"saved\""));
  std::vector<uint8_t> expected = before;
  expected[kRelocatedPotItemBytePc] = 0x06;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);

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

// A region written as 0x5A8000-0x5AFFFF is half-open: it ends one byte before
// the bank end and is still a valid bank-$5A layout.
TEST(DungeonEditCommandsTest, SetPotItemAcceptsBank5AManifestEndingAt5AFFFF) {
  Rom rom;
  InitializeRelocatedPotItemRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteRelocatedPotItemManifest(manifest_cleanup.file_path, 0x5AFFFF);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status << "\n" << output;
  EXPECT_THAT(output, HasSubstr("0x2D0002"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetPotItemRefusesBank5AManifestWhenOperandIsStillBank01) {
  for (const bool write : {false, true}) {
    SCOPED_TRACE(write ? "write" : "dry-run");
    Rom rom;
    InitializeRelocatedPotItemRom(&rom);
    SetPotItemBankOperand(&rom, 0x01);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                       ".manifest.json");
    WriteRomFile(rom, cleanup.rom_path);
    WriteRelocatedPotItemManifest(manifest_cleanup.file_path);
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    const std::vector<uint8_t> before = rom.vector();
    const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

    std::vector<std::string> args = {
        "--room=0x00",
        "--index=0",
        "--expect-position=0x1234",
        "--expect-item=0x56",
        "--item=0x06",
        absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
        "--format=json"};
    if (write) {
      args.push_back("--write");
    }
    handlers::DungeonSetPotItemCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(args, &rom, &output);

    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("layout pointer bank 0x5A"));
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("ROM pot-item data bank 0x01"));
    EXPECT_THAT(std::string(status.message()), HasSubstr("0x00E6C8"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
    EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
    EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  }
}

TEST(DungeonEditCommandsTest,
     SetPotItemRefusesBank01ManifestWhenOperandIsBank5A) {
  Rom rom;
  InitializeRelocatedPotItemRom(&rom);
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
              HasSubstr("layout pointer bank 0x01"));
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("ROM pot-item data bank 0x5A"));
  EXPECT_THAT(std::string(status.message()), HasSubstr("0x00E6C8"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, SetPotItemDiskSaveFailureRollsBackCallerRom) {
  Rom rom;
  InitializePotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WritePotItemManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  yaze::test::ScopedRomStagingFailure staging_failure;
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Could not create temp ROM file"));
  EXPECT_THAT(output, HasSubstr("\"readback_status\": \"pre_save_verified\""));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 1);
}

constexpr char kEmptyPotStreamSha256[] =
    "ca2fd00fa001190744c15c317643ab092e7048ce086a243e2be9437c898de1bb";

TEST(DungeonEditCommandsTest,
     AppendPotItemCowFromAliasedEmptyPreservesSharedTerminator) {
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
  const std::vector<uint8_t> shared_before(
      before.begin() + kOtherPotDataPc, before.begin() + kOtherPotDataPc + 2);

  handlers::DungeonAppendPotItemCommandHandler handler;
  std::string dry_output;
  const absl::Status dry = handler.Run(
      {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=0",
       absl::StrFormat("--expect-stream-sha256=%s", kEmptyPotStreamSha256),
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &dry_output);
  ASSERT_TRUE(dry.ok()) << dry << "\n" << dry_output;
  EXPECT_THAT(dry_output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(dry_output, HasSubstr("\"storage_strategy\": \"copy_on_write\""));
  EXPECT_THAT(dry_output,
              HasSubstr("\"stream_alias_status\": \"exact_alias\""));
  EXPECT_THAT(dry_output, HasSubstr("\"position\": \"0x0C70\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());

  std::string write_output;
  const absl::Status written = handler.Run(
      {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=0",
       absl::StrFormat("--expect-stream-sha256=%s", kEmptyPotStreamSha256),
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &write_output);
  ASSERT_TRUE(written.ok()) << written << "\n" << write_output;
  EXPECT_THAT(write_output, HasSubstr("\"verified_reload\": true"));
  EXPECT_THAT(write_output, HasSubstr("\"status\": \"success\""));
  EXPECT_NE(rom.vector(), before);
  EXPECT_EQ(std::vector<uint8_t>(rom.vector().begin() + kOtherPotDataPc,
                                 rom.vector().begin() + kOtherPotDataPc + 2),
            shared_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  zelda3::Room room1(1, &reopened);
  room1.LoadPotItems();
  ASSERT_EQ(room1.GetPotItems().size(), 1u);
  EXPECT_EQ(room1.GetPotItems()[0].position, 0x0C70);
  EXPECT_EQ(room1.GetPotItems()[0].item, 0x0B);
  EXPECT_EQ(room1.GetPotItems()[0].GetTileX(), 56);
  EXPECT_EQ(room1.GetPotItems()[0].GetTileY(), 24);

  zelda3::Room peer(2, &reopened);
  peer.LoadPotItems();
  EXPECT_TRUE(peer.GetPotItems().empty());
}

TEST(DungeonEditCommandsTest,
     LegacyPotManifestOnOosrRomGuardsUncoveredLiveLists) {
  // Room 0x131 sits past a 296-room manifest: the $FFFE sentinel, a live
  // list elsewhere, or a live list inside room 0's stream.
  struct Case {
    uint16_t room_131_word;
    bool set_ok;
  };
  for (const Case c :
       {Case{0xFFFE, true}, Case{0xE040, true}, Case{0xE003, false}}) {
    SCOPED_TRACE(absl::StrFormat("0x%04X", c.room_131_word));
    Rom rom;
    InitializePotItemRom(&rom);
    AddOosrV1Descriptor(&rom, kObjectDataPc);
    for (int room_id = zelda3::kNumberOfRooms;
         room_id < zelda3::kMaxOosrV1DungeonRooms; ++room_id) {
      const uint16_t word = room_id == 0x131 ? c.room_131_word : 0xFFFE;
      rom.mutable_data()[zelda3::kRoomItemsPointers + room_id * 2] =
          word & 0xFF;
      rom.mutable_data()[zelda3::kRoomItemsPointers + room_id * 2 + 1] =
          word >> 8;
    }
    rom.set_dirty(false);
    ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                       ".manifest.json");
    WritePotItemManifest(manifest_cleanup.file_path);
    const std::vector<uint8_t> before = rom.vector();

    // An in-place set may run beside an uncovered list it does not touch.
    handlers::DungeonSetPotItemCommandHandler set_handler;
    std::string output;
    const absl::Status set = set_handler.Run(
        {"--room=0x00", "--index=0", "--expect-position=0x1234",
         "--expect-item=0x56", "--item=0x06",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_EQ(rom.vector(), before);
    if (c.set_ok) {
      EXPECT_TRUE(set.ok()) << set << "\n" << output;
    } else {
      EXPECT_TRUE(absl::IsFailedPrecondition(set)) << set;
      EXPECT_THAT(std::string(set.message()),
                  HasSubstr("overlaps the live list of room 0x131"));
    }

    // Append allocates, so any uncovered live list refuses it.
    handlers::DungeonAppendPotItemCommandHandler append_handler;
    const absl::Status append = append_handler.Run(
        {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=0",
         absl::StrFormat("--expect-stream-sha256=%s", kEmptyPotStreamSha256),
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_EQ(rom.vector(), before);
    if (c.room_131_word == 0xFFFE) {
      EXPECT_TRUE(append.ok()) << append << "\n" << output;
    } else {
      EXPECT_TRUE(absl::IsFailedPrecondition(append)) << append;
      EXPECT_THAT(std::string(append.message()),
                  HasSubstr("room 0x131 has a live list"));
    }
  }
}

TEST(DungeonEditCommandsTest, AppendPotItemStaysInsideRelocatedBank) {
  Rom rom;
  InitializeRelocatedPotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteRelocatedPotItemManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonAppendPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=0",
       absl::StrFormat("--expect-stream-sha256=%s", kEmptyPotStreamSha256),
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);
  ASSERT_TRUE(status.ok()) << status << "\n" << output;
  EXPECT_THAT(output, HasSubstr("\"verified_reload\": true"));

  const int table_begin = zelda3::kRoomItemsPointers;
  const int table_end = table_begin + zelda3::kNumberOfRooms * 2;
  ASSERT_EQ(rom.vector().size(), before.size());
  size_t changed = 0;
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (rom.vector()[pc] == before[pc]) {
      continue;
    }
    ++changed;
    const bool in_table = pc >= static_cast<size_t>(table_begin) &&
                          pc < static_cast<size_t>(table_end);
    const bool in_bank = pc >= static_cast<size_t>(kRelocatedPotDataPc) &&
                         pc < static_cast<size_t>(kRelocatedPotDataEndPc);
    ASSERT_TRUE(in_table || in_bank)
        << absl::StrFormat("unexpected write at PC 0x%06X", pc);
  }
  EXPECT_GT(changed, 0u);
  EXPECT_EQ(rom.vector()[zelda3::kRoomItemsBankOperand], kRelocatedPotBank);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  zelda3::Room room1(1, &reopened);
  room1.LoadPotItems();
  ASSERT_EQ(room1.GetPotItems().size(), 1u);
  EXPECT_EQ(room1.GetPotItems()[0].position, 0x0C70);
  EXPECT_EQ(room1.GetPotItems()[0].item, 0x0B);
  zelda3::Room room0(0, &reopened);
  room0.LoadPotItems();
  ASSERT_EQ(room0.GetPotItems().size(), 2u);
  EXPECT_EQ(room0.GetPotItems()[0].position, 0x1234);
  zelda3::Room peer(2, &reopened);
  peer.LoadPotItems();
  EXPECT_TRUE(peer.GetPotItems().empty());
}

TEST(DungeonEditCommandsTest, AppendPotItemRejectsCountAndHashCasMisses) {
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path);
  handlers::DungeonAppendPotItemCommandHandler handler;

  {
    Rom rom;
    InitializePotItemRom(&rom);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=1",
         absl::StrFormat("--expect-stream-sha256=%s", kEmptyPotStreamSha256),
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("count compare-and-swap failed"));
    EXPECT_EQ(rom.vector(), before);
  }
  {
    Rom rom;
    InitializePotItemRom(&rom);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=0",
         "--expect-stream-sha256="
         "0000000000000000000000000000000000000000000000000000000000000000",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("stream sha256 compare-and-swap failed"));
    EXPECT_EQ(rom.vector(), before);
  }
}

TEST(DungeonEditCommandsTest, AppendPotItemRejectsWhenAllocationExhausted) {
  Rom rom;
  InitializePotItemRom(&rom);
  // Shrink allocation to only the already-occupied bytes so first-fit fails.
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path, /*protected_pc=*/-1,
                       /*pointer_count=*/zelda3::kNumberOfRooms,
                       /*data_start_pc=*/kPotDataPc);
  // Overwrite allocation_regions end to equal the occupied unique stream end.
  {
    std::ofstream out(manifest_cleanup.file_path, std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << absl::StrFormat(
        R"json({
  "manifest_version": 3,
  "dungeon_stream_regions": {
    "pot_items": {
      "pointer_table": "0x%06X",
      "pointer_count": %d,
      "pointer_encoding": "bank16",
      "pointer_bank": "0x01",
      "strategy": "repack_all",
      "data_regions": [
        {"start": "0x%06X", "end": "0x%06X"}
      ],
      "allocation_regions": [
        {"start": "0x%06X", "end": "0x%06X"}
      ]
    }
  }
})json",
        PcToSnes(zelda3::kRoomItemsPointers), zelda3::kNumberOfRooms,
        PcToSnes(kPotDataPc), PcToSnes(kPotDataEndPc), PcToSnes(kPotDataPc),
        PcToSnes(kPotDataPc + 8));
  }
  const std::vector<uint8_t> before = rom.vector();
  handlers::DungeonAppendPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=0",
       absl::StrFormat("--expect-stream-sha256=%s", kEmptyPotStreamSha256),
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);
  EXPECT_TRUE(absl::IsResourceExhausted(status)) << status;
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsStaleExpectedTypeWithoutMutation) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x1A",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("compare-and-swap failed"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, SetDoorTypeRejectsInvalidDoorTypeValues) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();
  handlers::DungeonSetDoorTypeCommandHandler handler;

  for (const std::string& type : {"0x19", "0x68"}) {
    SCOPED_TRACE(type);
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--x=46", "--y=58", "--type=" + type,
         "--expect-type=0x18",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    ExpectInvalidArgument(status, "even door type");
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsMissingAndAmbiguousCoordinates) {
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  handlers::DungeonSetDoorTypeCommandHandler handler;

  {
    Rom rom;
    InitializeDoorTypeRom(&rom);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--x=45", "--y=58", "--type=0x00", "--expect-type=0x18",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsNotFound(status)) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr("No door matches"));
    EXPECT_EQ(rom.vector(), before);
  }

  {
    Rom rom;
    InitializeDoorTypeRom(&rom, /*duplicate_coordinate=*/true);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Multiple doors match"));
    EXPECT_EQ(rom.vector(), before);
  }
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsAliasedSelectedStreamWithoutMutation) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  SetRoomObjectPointer(&rom, 1, kObjectDataPc);
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("shared by 2 rooms"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsOverlappingSelectedStreamWithoutMutation) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ASSERT_TRUE(
      rom.WriteVector(kObjectDataPc, {0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                      0xFF, 0xF0, 0xFF, 0x81, 0x18, 0xFF, 0xFF})
          .ok());
  SetRoomObjectPointer(&rom, 0, kObjectDataPc + 2);
  SetRoomObjectPointer(&rom, 1, kObjectDataPc);
  WriteLong(&rom, zelda3::kDoorPointers, PcToSnes(kObjectDataPc + 10));
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("overlaps PC range"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, SetDoorTypeAllowsUnrelatedMalformedObjectStream) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  SetRoomObjectPointer(&rom, 1, kObjectDataPc + 0x80);
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsMalformedPointerInsideSelectedStream) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  constexpr int kSelectedStreamPc = kObjectDataEndPc - 12;
  constexpr int kSelectedDoorPc = kSelectedStreamPc + 8;
  constexpr int kSelectedTypePc = kSelectedDoorPc + 1;
  ASSERT_TRUE(
      rom.WriteVector(kSelectedStreamPc,
                      {kObjectHeaderByte0, kObjectHeaderByte1, 0xFF, 0xFF, 0xFF,
                       0xFF, 0xF0, 0xFF, 0x81, 0x18, 0xFF, 0xFF})
          .ok());
  SetRoomObjectPointer(&rom, 0, kSelectedStreamPc);
  SetRoomObjectPointer(&rom, 1, kSelectedTypePc);
  WriteLong(&rom, zelda3::kDoorPointers, PcToSnes(kSelectedDoorPc));
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("starts inside selected object stream"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsPartialManifestPointerInventory) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path,
                         /*protect_allocation=*/false,
                         /*protected_pc=*/-1,
                         /*pointer_count=*/zelda3::kNumberOfRooms - 1);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("pointer_count must equal 296 rooms"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsOtherRoomDoorPointerInsideSelectedStream) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  WriteLong(&rom, zelda3::kDoorPointers + 3, PcToSnes(kDoorTypePc));
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("door pointer PC 0x060009 points inside selected"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsProtectedByteWithoutMutationOrArtifacts) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path,
                         /*protect_allocation=*/false, kDoorTypePc);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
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
}

TEST(DungeonEditCommandsTest, SetDoorTypeWriteChangesOneByteBacksUpAndReopens) {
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
       "--write", "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"mode\": \"write\""));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_status\": \"saved\""));
  EXPECT_THAT(output, HasSubstr("\"readback_status\": \"pre_save_verified\""));
  std::vector<uint8_t> expected = before;
  expected[kDoorTypePc] = 0x00;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
  EXPECT_FALSE(rom.dirty());

  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0);
  ASSERT_EQ(room.GetDoors().size(), 1u);
  const auto& door = room.GetDoors().front();
  EXPECT_EQ(door.GetTileCoords(), std::make_pair(46, 58));
  EXPECT_EQ(door.direction, zelda3::DoorDirection::South);
  EXPECT_EQ(door.position, 8);
  EXPECT_EQ(door.type, zelda3::DoorType::NormalDoor);
}

TEST(DungeonEditCommandsTest, SetDoorTypeDiskSaveFailureRollsBackCallerRom) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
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
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Could not create temp ROM file"));
  EXPECT_THAT(output, HasSubstr("\"readback_status\": \"pre_save_verified\""));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 1);
}

TEST(DungeonEditCommandsTest,
     DungeonPaletteCommandsAreRegisteredWithSafetyHelp) {
  auto& registry = CommandRegistry::Instance();
  EXPECT_TRUE(registry.HasCommand("dungeon-get-palette"));
  EXPECT_TRUE(registry.HasCommand("dungeon-set-palette-color"));

  const std::string get_help = registry.GenerateHelp("dungeon-get-palette");
  EXPECT_THAT(get_help, HasSubstr("--room"));
  EXPECT_THAT(get_help, HasSubstr("--index"));

  const std::string set_help =
      registry.GenerateHelp("dungeon-set-palette-color");
  EXPECT_THAT(set_help, HasSubstr("--expect-palette-set"));
  EXPECT_THAT(set_help, HasSubstr("--expect-palette-index"));
  EXPECT_THAT(set_help, HasSubstr("--expect-color"));
  EXPECT_THAT(set_help, HasSubstr("--manifest"));
  EXPECT_THAT(set_help, HasSubstr("--write"));
}

TEST(DungeonEditCommandsTest,
     DungeonRoomHeaderReportsFullEightBitPaletteSetId) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  rom.mutable_data()[kRoomHeaderDataPc + 1] = 0xC1;
  rom.set_dirty(false);

  handlers::DungeonRoomHeaderCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  EXPECT_EQ(report.at("Room Header Debug").at("decoded").at("palette"), 0xC1);
}

TEST(DungeonEditCommandsTest,
     GetDungeonPaletteResolvesFullSetAndSharedAliasFanout) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonGetPaletteCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Palette");
  EXPECT_EQ(result.at("room_id"), "0x000");
  EXPECT_EQ(result.at("palette_set_id"), "0x40");
  EXPECT_EQ(result.at("resolved_palette_index"), kDungeonPaletteIndex);
  EXPECT_EQ(result.at("palette_pointer_offset"), "0x08");
  EXPECT_EQ(result.at("palette_pointer_word"), "0x02D0");
  EXPECT_EQ(result.at("scope"), "shared_global_dungeon_palette");
  EXPECT_EQ(result.at("affected_room_count"), 2);
  ASSERT_EQ(result.at("affected_rooms").size(), 2u);
  EXPECT_EQ(result.at("affected_rooms")[0], "0x000");
  EXPECT_EQ(result.at("affected_rooms")[1], "0x001");
  ASSERT_EQ(result.at("colors").size(), 90u);
  EXPECT_EQ(result.at("colors")[kDungeonPaletteColorIndex].at("index"),
            kDungeonPaletteColorIndex);
  EXPECT_EQ(result.at("colors")[kDungeonPaletteColorIndex].at("snes_color"),
            "0x1234");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());

  // The decimal-or-0x parser must accept the last legal color index.
  std::string indexed_output;
  const absl::Status indexed_status = handler.Run(
      {"--room=0x00", "--index=0x59", "--format=json"}, &rom, &indexed_output);
  ASSERT_TRUE(indexed_status.ok()) << indexed_status;
  const auto indexed_report = nlohmann::json::parse(indexed_output);
  EXPECT_EQ(indexed_report.at("Dungeon Palette").at("color_index"), 89);
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest,
     DungeonPaletteCommandsRejectUnsupportedJapaneseAndEuropeanLayouts) {
  handlers::DungeonGetPaletteCommandHandler handler;
  for (const uint8_t destination_code : {uint8_t{0x00}, uint8_t{0x02}}) {
    SCOPED_TRACE(static_cast<int>(destination_code));
    Rom rom;
    InitializeDungeonPaletteRom(&rom);
    rom.mutable_data()[0x7FD9] = destination_code;
    rom.set_dirty(false);
    const std::vector<uint8_t> before = rom.vector();

    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("support only the US/OOS table layout"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteDryRunIsManifestCheckedAndImmutable) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      DungeonPaletteSetArgs(manifest_cleanup.file_path), &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Set Dungeon Palette Color");
  EXPECT_EQ(result.at("mode"), "dry-run");
  EXPECT_EQ(result.at("status"), "dry-run");
  EXPECT_EQ(result.at("preflight_status"), "success");
  EXPECT_EQ(result.at("palette_set_id"), "0x40");
  EXPECT_EQ(result.at("resolved_palette_index"), kDungeonPaletteIndex);
  EXPECT_EQ(result.at("affected_rooms"),
            nlohmann::json::array({"0x000", "0x001"}));
  EXPECT_EQ(result.at("color_pc"),
            absl::StrFormat("0x%06X", kDungeonPaletteColorPc));
  EXPECT_EQ(result.at("old_color"), "0x1234");
  EXPECT_EQ(result.at("new_color"), "0x4321");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
}

TEST(DungeonEditCommandsTest, SetDungeonPaletteRequiresManifestAndExactCas) {
  handlers::DungeonSetPaletteColorCommandHandler handler;

  {
    Rom rom;
    InitializeDungeonPaletteRom(&rom);
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x00", "--index=7", "--expect-palette-set=0x40",
                     "--expect-palette-index=4", "--expect-color=0x1234",
                     "--color=0x4321", "--format=json"},
                    &rom, &output);
    ExpectInvalidArgument(status, "manifest");
  }

  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  struct CasCase {
    size_t argument_index;
    const char* replacement;
    const char* message;
  };
  const std::array<CasCase, 3> cases = {{
      {2, "--expect-palette-set=0x00", "Palette-set CAS failed"},
      {3, "--expect-palette-index=5", "Resolved palette CAS failed"},
      {4, "--expect-color=0x1235", "Color CAS failed"},
  }};
  for (const CasCase& test_case : cases) {
    auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
    args[test_case.argument_index] = test_case.replacement;
    std::string output;
    const absl::Status status = handler.Run(args, &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr(test_case.message));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest,
     DungeonPaletteRejectsMalformedReferencedMappingButIgnoresUnusedRows) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  const std::vector<uint8_t> valid_before = rom.vector();

  handlers::DungeonGetPaletteCommandHandler get_handler;
  std::string valid_output;
  ASSERT_TRUE(
      get_handler.Run({"--room=0x00", "--format=json"}, &rom, &valid_output)
          .ok());
  EXPECT_EQ(rom.vector(), valid_before);

  rom.mutable_data()[zelda3::kPalettesetIdsAddress + kDungeonPaletteSetId * 4] =
      0x01;
  rom.set_dirty(false);
  const std::vector<uint8_t> malformed_before = rom.vector();
  std::string output;
  const absl::Status status =
      get_handler.Run({"--room=0x00", "--format=json"}, &rom, &output);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("malformed dungeon palette pointer offset"));
  EXPECT_EQ(rom.vector(), malformed_before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, SetDungeonPaletteRejectsRangeBit15AndNoOp) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  handlers::DungeonSetPaletteColorCommandHandler handler;
  const std::vector<uint8_t> before = rom.vector();

  {
    auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
    args[1] = "--index=90";
    std::string output;
    const absl::Status status = handler.Run(args, &rom, &output);
    ExpectInvalidArgument(status, "--index");
  }
  {
    auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
    args[5] = "--color=0x8000";
    std::string output;
    const absl::Status status = handler.Run(args, &rom, &output);
    ExpectInvalidArgument(status, "15-bit");
  }
  {
    auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path, "0x1234");
    std::string output;
    const absl::Status status = handler.Run(args, &rom, &output);
    ExpectInvalidArgument(status, "no-op");
  }
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());

  rom.mutable_data()[kDungeonPaletteColorPc] = 0x34;
  rom.mutable_data()[kDungeonPaletteColorPc + 1] = 0x92;
  rom.set_dirty(false);
  const std::vector<uint8_t> bit15_before = rom.vector();
  std::string output;
  const absl::Status status = handler.Run(
      DungeonPaletteSetArgs(manifest_cleanup.file_path), &rom, &output);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("not a 15-bit"));
  EXPECT_EQ(rom.vector(), bit15_before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteRejectsManifestProtectedSecondByte) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path,
                             kDungeonPaletteColorPc + 1);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      DungeonPaletteSetArgs(manifest_cleanup.file_path), &rom, &output);

  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("conflicts with Hack Manifest"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteWriteRejectsPreexistingDirtyCallerRom) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  ASSERT_TRUE(rom.WriteByte(kUnrelatedPaletteBaselinePc, 0x5A).ok());
  ASSERT_TRUE(rom.dirty());
  const std::vector<uint8_t> caller_before = rom.vector();

  auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
  args.push_back("--write");
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(args, &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("requires a clean file-backed ROM"));
  EXPECT_EQ(rom.vector(), caller_before);
  EXPECT_TRUE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteWriteRejectsCleanFlagWithDiskByteMismatch) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.mutable_data()[kUnrelatedPaletteBaselinePc] = 0x5A;
  rom.set_dirty(false);
  const std::vector<uint8_t> caller_before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
  args.push_back("--write");
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(args, &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("exactly match the current file"));
  EXPECT_EQ(rom.vector(), caller_before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteWriteBacksUpAtomicallyDiffsAndExternallyReopens) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
  args.push_back("--write");
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(args, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Set Dungeon Palette Color");
  EXPECT_EQ(result.at("mode"), "write");
  EXPECT_EQ(result.at("write_status"), "success");
  EXPECT_EQ(result.at("whole_rom_diff_status"), "verified");
  EXPECT_EQ(result.at("changed_byte_count"), 2);
  EXPECT_EQ(result.at("changed_byte_pcs"),
            nlohmann::json::array(
                {absl::StrFormat("0x%06X", kDungeonPaletteColorPc),
                 absl::StrFormat("0x%06X", kDungeonPaletteColorPc + 1)}));
  EXPECT_EQ(result.at("save_status"), "saved");
  EXPECT_EQ(result.at("readback_status"), "external_reopen_verified");
  EXPECT_EQ(result.at("status"), "success");

  std::vector<uint8_t> expected = before;
  expected[kDungeonPaletteColorPc] = kDungeonPaletteNewColor & 0xFF;
  expected[kDungeonPaletteColorPc + 1] = (kDungeonPaletteNewColor >> 8) & 0xFF;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
  EXPECT_FALSE(rom.dirty());
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));

  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  ASSERT_EQ(reopened.vector(), expected);
  auto reopened_color = reopened.ReadWord(kDungeonPaletteColorPc);
  ASSERT_TRUE(reopened_color.ok()) << reopened_color.status();
  EXPECT_EQ(*reopened_color, kDungeonPaletteNewColor);
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteWholeRomDiffAllowsOneChangedByte) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path, "0x5634");
  args.push_back("--write");
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(args, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result =
      nlohmann::json::parse(output).at("Set Dungeon Palette Color");
  EXPECT_EQ(result.at("changed_byte_count"), 1);
  EXPECT_EQ(result.at("changed_byte_pcs"),
            nlohmann::json::array(
                {absl::StrFormat("0x%06X", kDungeonPaletteColorPc + 1)}));
  EXPECT_EQ(result.at("readback_status"), "external_reopen_verified");
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteDiskSaveFailureRollsBackAndRetainsBackup) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  yaze::test::ScopedRomStagingFailure staging_failure;
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
  args.push_back("--write");
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(args, &rom, &output);

  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Could not create temp ROM file"));
  EXPECT_THAT(output, HasSubstr("\"whole_rom_diff_status\": \"verified\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteRequiredBackupFailureRollsBackWithoutArtifacts) {
#if defined(_WIN32)
  GTEST_SKIP() << "NAME_MAX backup failure fixture is POSIX-only";
#else
  Rom rom;
  InitializeDungeonPaletteRom(&rom);

  const auto parent = std::filesystem::temp_directory_path();
  const long name_max = pathconf(parent.c_str(), _PC_NAME_MAX);
  if (name_max < 128) {
    GTEST_SKIP() << "Filesystem does not expose a usable NAME_MAX";
  }
  const auto nonce =
      std::chrono::steady_clock::now().time_since_epoch().count();
  std::string filename = "yaze_dungeon_palette_backup_" + std::to_string(nonce);
  const size_t target_length = static_cast<size_t>(name_max) - 4;
  ASSERT_LT(filename.size(), target_length);
  filename.append(target_length - filename.size(), 'r');

  ScopedRomArtifactsCleanup cleanup(parent / filename);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
  args.push_back("--write");
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(args, &rom, &output);

  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("required ROM backup"));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
#endif
}

TEST(DungeonPageTile16AdmissionTest,
     WritersRequireExplicitFlagOrProjectOptInOnRevision5) {
  struct ScopedClearPageTile16Env {
    std::optional<std::string> previous;
    ScopedClearPageTile16Env() {
      if (const char* value = std::getenv("YAZE_EXPERIMENTAL_PAGE_TILE16")) {
        previous = value;
      }
#if defined(_WIN32)
      _putenv_s("YAZE_EXPERIMENTAL_PAGE_TILE16", "");
#else
      unsetenv("YAZE_EXPERIMENTAL_PAGE_TILE16");
#endif
    }
    ~ScopedClearPageTile16Env() {
#if defined(_WIN32)
      _putenv_s("YAZE_EXPERIMENTAL_PAGE_TILE16",
                previous ? previous->c_str() : "");
#else
      if (previous) {
        setenv("YAZE_EXPERIMENTAL_PAGE_TILE16", previous->c_str(), 1);
      } else {
        unsetenv("YAZE_EXPERIMENTAL_PAGE_TILE16");
      }
#endif
    }
  } clear_page_tile16_env;

  test::native_overworld::NativeDirectoryFixture fixture(192);
  fixture.UpgradeToRevision4();
  fixture.AddPageTile16();
  fixture.Seal();
  ASSERT_EQ(rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size())
                .revision,
            5);

  const auto root = test::UniqueTempPath("dungeon_page16_admission");
  std::filesystem::create_directories(root);
  const auto rom_path = root / "native.sfc";
  const auto project_path = root / "admit.yaze";
  test::native_overworld::WriteBytes(rom_path, fixture.bytes);

  auto load = [&] {
    Rom rom;
    EXPECT_TRUE(rom.LoadFromFile(rom_path.string()).ok());
    rom.set_dirty(false);
    return rom;
  };
  auto collision_args = [&](bool admit_flag) {
    std::vector<std::string> args = {"--room=0x00", "--tiles=1,1,0x00",
                                     "--format=json"};
    if (admit_flag)
      args.push_back("--experimental-page-tile16");
    return args;
  };
  auto cleared_admission = [](const absl::Status& status) {
    return status.message().find("explicit source-only prototype admission") ==
           std::string::npos;
  };

  {
    Rom plain = load();
    EXPECT_FALSE(handlers::IsNativeDungeonLayout(plain));
    const auto gate = handlers::RefuseInvalidDungeonLayout(plain);
    EXPECT_FALSE(gate.ok());
    EXPECT_THAT(std::string(gate.message()),
                HasSubstr("explicit source-only prototype admission"));
    handlers::DungeonSetCollisionTileCommandHandler writer;
    std::string output;
    const auto refused = writer.Run(collision_args(false), &plain, &output);
    EXPECT_FALSE(refused.ok());
    EXPECT_THAT(std::string(refused.message()),
                HasSubstr("explicit source-only prototype admission"));
    EXPECT_EQ(plain.vector(), fixture.bytes);
    EXPECT_EQ(test::native_overworld::ReadBytes(rom_path), fixture.bytes);
  }

  {
    Rom admitted = load();
    handlers::DungeonSetCollisionTileCommandHandler writer;
    std::string output;
    const auto status = writer.Run(collision_args(true), &admitted, &output);
    EXPECT_TRUE(cleared_admission(status)) << status;
    EXPECT_TRUE(admitted.experimental_page_tile16());
    EXPECT_TRUE(handlers::IsNativeDungeonLayout(admitted));
    EXPECT_EQ(test::native_overworld::ReadBytes(rom_path), fixture.bytes);
  }

  {
    Rom admitted = load();
    handlers::DungeonSetCollisionTileCommandHandler writer;
    std::string output;
    const auto status =
        writer.Run({"--room=0x00", "--tiles=1,1,0x00", "--format=json",
                    "--allow-lyra-layout-writes"},
                   &admitted, &output);
    EXPECT_TRUE(cleared_admission(status)) << status;
    EXPECT_TRUE(admitted.experimental_page_tile16());
    EXPECT_TRUE(handlers::IsNativeDungeonLayout(admitted));
    EXPECT_EQ(test::native_overworld::ReadBytes(rom_path), fixture.bytes);
  }

  {
    project::YazeProject project;
    project.name = "Dungeon Page16 Admission";
    project.filepath = project_path.string();
    project.rom_filename = rom_path.string();
    project.rom_metadata.expected_hash =
        ::yaze::util::ComputeRomIdentityHashes(fixture.bytes.data(),
                                               fixture.bytes.size())
            .crc32;
    project.experimental_page_tile16 = true;
    ASSERT_TRUE(project.Save().ok()) << "failed to persist project opt-in";

    Rom via_project = load();
    handlers::DungeonSetCollisionTileCommandHandler writer;
    std::string output;
    const auto status =
        writer.Run({"--room=0x00", "--tiles=1,1,0x00", "--format=json",
                    "--project-context=" + project_path.string()},
                   &via_project, &output);
    EXPECT_TRUE(cleared_admission(status)) << status;
    EXPECT_TRUE(via_project.experimental_page_tile16());
    EXPECT_TRUE(handlers::IsNativeDungeonLayout(via_project));
    EXPECT_EQ(test::native_overworld::ReadBytes(rom_path), fixture.bytes);
  }

  {
    // Unrelated overworld get-tile keeps the same explicit-flag contract.
    Rom ow = load();
    handlers::OverworldGetTileCommandHandler get;
    std::string output;
    const auto denied =
        get.Run({"--map=80", "--x=0", "--y=0", "--format=json"}, &ow, &output);
    EXPECT_FALSE(denied.ok());
    ow = load();
    const auto allowed =
        get.Run({"--map=80", "--x=0", "--y=0", "--experimental-page-tile16",
                 "--format=json"},
                &ow, &output);
    EXPECT_TRUE(cleared_admission(allowed)) << allowed;
    EXPECT_TRUE(ow.experimental_page_tile16());
  }

  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

}  // namespace
}  // namespace yaze::cli
