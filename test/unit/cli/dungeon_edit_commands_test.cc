#include "unit/cli/dungeon_edit_commands_test_support.h"
#include "unit/zelda3/dungeon/room_census_test_rom.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"

namespace yaze::cli {
namespace {

using namespace dungeon_edit_test_support;

constexpr int kPlacementRoomId = 0xB8;
constexpr int kPlacementNeighborRoomId = 0xB9;
constexpr int kPlacementSpriteTablePc = 0x048000;
constexpr int kPlacementSpriteDataPc = 0x048400;
constexpr int kPlacementSpriteOtherPc = 0x048408;
constexpr int kPlacementSpriteEmptyPc = 0x048420;
constexpr int kPlacementSpriteAllocationPc = 0x048440;
constexpr int kPlacementSpriteEndPc = 0x048480;

class DungeonPlaceSpriteStorageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
    rom_.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
    rom_.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
    for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
      SetRoomSpritePointer(&rom_, kPlacementSpriteTablePc, room_id,
                           kPlacementSpriteEmptyPc);
    }
    SetRoomSpritePointer(&rom_, kPlacementSpriteTablePc, kPlacementRoomId,
                         kPlacementSpriteDataPc);
    SetRoomSpritePointer(&rom_, kPlacementSpriteTablePc,
                         kPlacementNeighborRoomId, kPlacementSpriteOtherPc);
    WriteSpriteStream(&rom_, kPlacementSpriteDataPc, 1, EncodeSpritePayload(2));
    WriteSpriteStream(&rom_, kPlacementSpriteOtherPc, 0, {0xFF});
    WriteSpriteStream(&rom_, kPlacementSpriteEmptyPc, 0, {0xFF});
    PersistFixture();
    WriteManifest();
  }

  void PersistFixture() {
    rom_.set_filename(cleanup_.rom_path.string());
    rom_.set_dirty(false);
    WriteRomFile(rom_, cleanup_.rom_path);
  }

  void WriteManifest(int allocation_size = 0x40, int protected_pc = -1) {
    nlohmann::json manifest = {
        {"manifest_version", 3},
        {"dungeon_stream_regions",
         {{"sprites",
           {{"pointer_table", "0x098000"},
            {"pointer_count", zelda3::kNumberOfRooms},
            {"pointer_encoding", "bank16"},
            {"pointer_bank", "0x09"},
            {"strategy", "copy_on_write"},
            {"data_regions",
             {{{"start", "0x098400"},
               {"end",
                absl::StrFormat("0x%06X", PcToSnes(kPlacementSpriteEndPc))}}}},
            {"allocation_regions",
             {{{"start", "0x098440"},
               {"end", absl::StrFormat("0x%06X",
                                       PcToSnes(kPlacementSpriteAllocationPc +
                                                allocation_size))}}}}}}}}};
    if (protected_pc >= 0) {
      manifest["protected_regions"] = {
          {"total_hooks", 1},
          {"regions",
           {{{"start", absl::StrFormat("0x%06X", PcToSnes(protected_pc))},
             {"end", absl::StrFormat("0x%06X", PcToSnes(protected_pc + 1))},
             {"size", 1},
             {"hook_count", 1},
             {"module", "SpritePlacementGuard"}}}}};
    }
    std::ofstream output(manifest_cleanup_.file_path, std::ios::trunc);
    ASSERT_TRUE(output.is_open());
    output << manifest.dump(2);
    ASSERT_TRUE(output.good());
  }

  std::vector<std::string> Args(int id = 0xA3, int x = 7, int y = 20,
                                int subtype = 2, int layer = 0) const {
    return {"--room=0xB8",
            absl::StrFormat("--id=0x%02X", id),
            absl::StrFormat("--x=%d", x),
            absl::StrFormat("--y=%d", y),
            absl::StrFormat("--subtype=%d", subtype),
            absl::StrFormat("--layer=%d", layer),
            "--manifest=" + manifest_cleanup_.file_path.string(),
            "--format=json"};
  }

  void ExpectUnchanged(const RomFailClosedBaseline& baseline,
                       int backup_count = 0) const {
    EXPECT_EQ(rom_.vector(), baseline.bytes);
    EXPECT_EQ(rom_.size(), baseline.size);
    EXPECT_EQ(rom_.dirty(), baseline.dirty);
    EXPECT_EQ(rom_.filename(), baseline.filename);
    EXPECT_EQ(ReadFile(cleanup_.rom_path), baseline.disk_bytes);
    EXPECT_EQ(CountBackupArtifacts(cleanup_.rom_path), backup_count);
    EXPECT_FALSE(std::filesystem::exists(cleanup_.rom_path.string() + ".tmp"));
  }

  std::vector<uint8_t> ExpectedRelocation(
      const std::vector<uint8_t>& before) const {
    auto expected = before;
    const int pointer = kPlacementSpriteTablePc + kPlacementRoomId * 2;
    const uint32_t snes = PcToSnes(kPlacementSpriteAllocationPc);
    expected[pointer] = snes & 0xFF;
    expected[pointer + 1] = (snes >> 8) & 0xFF;
    const std::vector<uint8_t> stream = {1,    0x0A, 0x0B, 0x10, 0x0B, 0x0C,
                                         0x11, 0x14, 0x47, 0xA3, 0xFF};
    for (size_t i = 0; i < stream.size(); ++i) {
      expected[kPlacementSpriteAllocationPc + i] = stream[i];
    }
    return expected;
  }

  void ExpectRelocationPlan(const nlohmann::json& placement) const {
    EXPECT_EQ(placement.at("preflight_status"), "passed");
    EXPECT_EQ(placement.at("storage_strategy"), "relocate");
    EXPECT_EQ(placement.at("source_data_pc"), "0x048400");
    EXPECT_EQ(placement.at("planned_data_pc"), "0x048440");
    EXPECT_EQ(placement.at("allocator_capability"), "copy_on_write");
    const nlohmann::json expected = {
        {{"begin", "0x048440"}, {"end", "0x04844B"}},
        {{"begin", "0x048170"}, {"end", "0x048172"}}};
    ASSERT_EQ(placement.at("write_ranges").size(), expected.size());
    for (const auto& range : expected) {
      bool found = false;
      for (const auto& actual : placement.at("write_ranges")) {
        found = found || actual == range;
      }
      EXPECT_TRUE(found) << range;
    }
  }

  Rom rom_;
  ScopedRomArtifactsCleanup cleanup_{MakeUniqueTempRomPath()};
  ScopedFileCleanup manifest_cleanup_{cleanup_.rom_path.string() +
                                      ".manifest.json"};
  handlers::DungeonPlaceSpriteCommandHandler handler_;
};

TEST_F(DungeonPlaceSpriteStorageTest,
       FullB8PreviewAndWriteRelocateWithExactDeltaAndReopen) {
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  auto args = Args();
  std::string preview_output;
  ASSERT_TRUE(handler_.Run(args, &rom_, &preview_output).ok())
      << preview_output;
  const auto preview = nlohmann::json::parse(preview_output);
  ExpectRelocationPlan(preview.at("Place Sprite"));
  EXPECT_EQ(preview.at("Place Sprite").at("mode"), "dry-run");
  ExpectUnchanged(baseline);

  args.push_back("--write");
  std::string write_output;
  ASSERT_TRUE(handler_.Run(args, &rom_, &write_output).ok()) << write_output;
  const auto written = nlohmann::json::parse(write_output);
  ExpectRelocationPlan(written.at("Place Sprite"));
  EXPECT_EQ(written.at("Place Sprite").at("write_status"), "success");
  const auto expected = ExpectedRelocation(baseline.bytes);
  EXPECT_EQ(rom_.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup_.rom_path), expected);
  EXPECT_FALSE(rom_.dirty());
  const auto backups = FindBackupArtifacts(cleanup_.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup_.rom_path.string()).ok());
  EXPECT_EQ(reopened.vector(), expected);
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kPlacementSpriteTablePc,
                                    kPlacementRoomId),
            kPlacementSpriteAllocationPc);
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kPlacementSpriteTablePc,
                                    kPlacementNeighborRoomId),
            kPlacementSpriteOtherPc);
  auto room = zelda3::LoadRoomHeaderFromRom(&reopened, kPlacementRoomId);
  room.LoadSprites();
  ASSERT_EQ(room.GetSprites().size(), 3u);
  const auto& cart = room.GetSprites().back();
  EXPECT_EQ(cart.id(), 0xA3);
  EXPECT_EQ(cart.x(), 7);
  EXPECT_EQ(cart.y(), 20);
  EXPECT_EQ(cart.subtype(), 2);
  EXPECT_EQ(cart.layer(), 0);
  EXPECT_FALSE(cart.IsOverlord());
}

// A native special-overworld image whose B8 sprite stream lives at `data_pc`
// and is bounded by B9's stream at `data_pc + 8`. Bytes are placed directly
// because native layouts refuse generic writes.
std::vector<uint8_t> NativeSpriteRouteImage(int data_pc) {
  test::native_overworld::NativeDirectoryFixture fixture;
  auto& bytes = fixture.bytes;
  const auto point = [&bytes](int room_id, int pc) {
    const uint32_t snes = PcToSnes(pc);
    bytes[kPlacementSpriteTablePc + room_id * 2] = snes & 0xFF;
    bytes[kPlacementSpriteTablePc + room_id * 2 + 1] = (snes >> 8) & 0xFF;
  };
  bytes[zelda3::kRoomsSpritePointer] = 0x00;
  bytes[zelda3::kRoomsSpritePointer + 1] = 0x80;
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    point(room_id, kPlacementSpriteEmptyPc);
  }
  point(kPlacementRoomId, data_pc);
  point(kPlacementNeighborRoomId, data_pc + 8);
  const auto payload = EncodeSpritePayload(2);
  bytes[data_pc] = 1;
  std::copy(payload.begin(), payload.end(), bytes.begin() + data_pc + 1);
  for (int pc : {data_pc + 8, kPlacementSpriteEmptyPc}) {
    bytes[pc] = 0;
    bytes[pc + 1] = 0xFF;
  }
  return bytes;
}

class DungeonNativePlaceSpriteStorageTest
    : public DungeonPlaceSpriteStorageTest {
 protected:
  void SetUp() override {
    DungeonPlaceSpriteStorageTest::SetUp();
    ASSERT_TRUE(
        rom_.LoadFromData(NativeSpriteRouteImage(kPlacementSpriteDataPc)).ok());
    ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(rom_.InspectLyraLayout()));
    PersistFixture();
  }

  void ExpectNativeRelocation(const nlohmann::json& placement) const {
    EXPECT_EQ(placement.at("layout"), "native");
    EXPECT_EQ(placement.at("allocator_capability"), "copy_on_write");
    EXPECT_EQ(placement.at("storage_strategy"), "native_copy_on_write");
    EXPECT_EQ(placement.at("source_data_pc"), "0x048400");
    EXPECT_EQ(placement.at("planned_data_pc"), "0x048440");
    EXPECT_EQ(placement.at("planned_stream_bytes"), 11);
    EXPECT_EQ(placement.at("preflight_status"), "passed");
  }
};

TEST_F(DungeonNativePlaceSpriteStorageTest,
       GrowDryRunAndWritePreserveFullStreamsAndReopen) {
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  auto args = Args();
  std::string output;
  ASSERT_TRUE(handler_.Run(args, &rom_, &output).ok()) << output;
  ExpectNativeRelocation(nlohmann::json::parse(output).at("Place Sprite"));
  ExpectUnchanged(baseline);

  args.push_back("--write");
  ASSERT_TRUE(handler_.Run(args, &rom_, &output).ok()) << output;
  const auto placement = nlohmann::json::parse(output).at("Place Sprite");
  ExpectNativeRelocation(placement);
  EXPECT_EQ(placement.at("verified_reload"), true);
  const auto expected = ExpectedRelocation(baseline.bytes);
  EXPECT_EQ(rom_.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup_.rom_path), expected);
  EXPECT_TRUE(rom::IsNativeSpecialOverworldLayout(rom_.InspectLyraLayout()));
  const auto backups = FindBackupArtifacts(cleanup_.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup_.rom_path.string()).ok());
  EXPECT_EQ(reopened.vector(), expected);
  auto room = zelda3::LoadRoomHeaderFromRom(&reopened, kPlacementRoomId);
  room.LoadSprites();
  ASSERT_EQ(room.GetSprites().size(), 3u);
  EXPECT_EQ(room.GetSprites()[0].id(), 0x10);
  EXPECT_EQ(room.GetSprites()[1].id(), 0x11);
  EXPECT_EQ(room.GetSprites()[2].id(), 0xA3);
  EXPECT_EQ(room.GetSprites()[2].x(), 7);
  EXPECT_EQ(room.GetSprites()[2].y(), 20);
  EXPECT_EQ(room.GetSprites()[2].subtype(), 2);
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kPlacementSpriteTablePc,
                                    kPlacementNeighborRoomId),
            kPlacementSpriteOtherPc);
  EXPECT_EQ(reopened.data()[kPlacementSpriteAllocationPc], 1);
}

TEST_F(DungeonNativePlaceSpriteStorageTest,
       SharedAliasRelocationPreservesNeighborAndSortHeader) {
  SetRoomSpritePointer(&rom_, kPlacementSpriteTablePc, kPlacementNeighborRoomId,
                       kPlacementSpriteDataPc);
  PersistFixture();
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  auto args = Args();
  args.push_back("--write");
  std::string output;
  ASSERT_TRUE(handler_.Run(args, &rom_, &output).ok()) << output;
  ExpectNativeRelocation(nlohmann::json::parse(output).at("Place Sprite"));
  EXPECT_EQ(rom_.vector(), ExpectedRelocation(baseline.bytes));
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup_.rom_path.string()).ok());
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kPlacementSpriteTablePc,
                                    kPlacementNeighborRoomId),
            kPlacementSpriteDataPc);
  auto neighbor =
      zelda3::LoadRoomHeaderFromRom(&reopened, kPlacementNeighborRoomId);
  neighbor.LoadSprites();
  ASSERT_EQ(neighbor.GetSprites().size(), 2u);
  EXPECT_EQ(neighbor.GetSprites()[0].id(), 0x10);
  EXPECT_EQ(neighbor.GetSprites()[1].id(), 0x11);
  EXPECT_EQ(reopened.data()[kPlacementSpriteDataPc], 1);
  EXPECT_EQ(reopened.data()[kPlacementSpriteAllocationPc], 1);
}

TEST_F(DungeonNativePlaceSpriteStorageTest,
       MissingExhaustedAndProtectedOwnershipRefuseBothModes) {
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  for (int storage_case = 0; storage_case < 4; ++storage_case) {
    SCOPED_TRACE(storage_case);
    WriteManifest(storage_case == 1 ? 10 : 0x40,
                  storage_case == 2 ? kPlacementSpriteAllocationPc
                  : storage_case == 3
                      ? kPlacementSpriteTablePc + kPlacementRoomId * 2
                      : -1);
    for (const bool write : {false, true}) {
      auto args = Args();
      if (storage_case == 0)
        args.erase(args.end() - 2);  // No --manifest capability.
      if (write)
        args.push_back("--write");
      std::string output;
      const auto status = handler_.Run(args, &rom_, &output);
      EXPECT_EQ(status.code(), storage_case < 2
                                   ? absl::StatusCode::kResourceExhausted
                                   : absl::StatusCode::kPermissionDenied)
          << status;
      const auto result = ExpectRomFailedClosed(output, rom_, baseline);
      EXPECT_EQ(result.at("Place Sprite").at("preflight_status"), "failed");
    }
  }
}

TEST_F(DungeonNativePlaceSpriteStorageTest,
       ManifestCannotAllocateOverNativeOverworldStorage) {
  constexpr int kOwnedPc = 0x04C890;
  std::ifstream input(manifest_cleanup_.file_path);
  auto manifest = nlohmann::json::parse(input);
  auto& layout = manifest["dungeon_stream_regions"]["sprites"];
  // Keep the original streams in their own region. Extending that region
  // across $09C298 would hit pointer-source protection before the native fence.
  layout["data_regions"].push_back(
      {{"start", "0x09C890"}, {"end", "0x09C900"}});
  layout["allocation_regions"][0] = {{"start", "0x09C890"},
                                     {"end", "0x09C900"}};
  {
    std::ofstream output(manifest_cleanup_.file_path, std::ios::trunc);
    output << manifest.dump(2);
  }
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  for (const bool write : {false, true}) {
    auto args = Args();
    if (write)
      args.push_back("--write");
    std::string output;
    const auto status = handler_.Run(args, &rom_, &output);
    ASSERT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("overlaps native overworld storage"));
    const auto result = ExpectRomFailedClosed(output, rom_, baseline);
    EXPECT_EQ(result.at("Place Sprite").at("planned_data_pc"),
              absl::StrFormat("0x%06X", kOwnedPc));
  }
}

TEST_F(DungeonNativePlaceSpriteStorageTest,
       FailedDiskSaveRollsBackRelocatedPayloadAndPointer) {
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  auto args = Args();
  args.push_back("--write");
  std::string output;
  {
    test::ScopedRomStagingFailure fault;
    EXPECT_FALSE(handler_.Run(args, &rom_, &output).ok());
  }
  const auto placement = nlohmann::json::parse(output).at("Place Sprite");
  ExpectNativeRelocation(placement);
  EXPECT_TRUE(placement.contains("save_error"));
  ExpectUnchanged(baseline, 1);
  const auto backups = FindBackupArtifacts(cleanup_.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);
}

TEST_F(DungeonNativePlaceSpriteStorageTest,
       TailRelocatesWithoutManifestWhenVanillaRegionHasSpace) {
  test::native_overworld::NativeDirectoryFixture fixture;
  auto& bytes = fixture.bytes;
  // Move sprite pointer table to $09:D2B2 (pc 0x04D2B2, like Oracle) and
  // streams inside [kSpritesData, kSpritesDataEndExclusive) so tail space at
  // 0x04D8C0..0x04EC9F is inhabited and free of NativeOverworldOwnedRanges.
  bytes[zelda3::kRoomsSpritePointer] = 0xB2;
  bytes[zelda3::kRoomsSpritePointer + 1] = 0xD2;
  constexpr int kTablePc = 0x04D2B2;
  const auto point = [&bytes](int room_id, int pc) {
    const uint32_t snes = PcToSnes(pc);
    bytes[kTablePc + room_id * 2] = snes & 0xFF;
    bytes[kTablePc + room_id * 2 + 1] = (snes >> 8) & 0xFF;
  };
  constexpr int kRoom9aPc = 0x04D8B0;
  constexpr int kNeighborPc = 0x04D8B8;
  constexpr int kEmptyPc = 0x04D8C0;
  for (int r = 0; r < zelda3::kNumberOfRooms; ++r) {
    point(r, kEmptyPc);
  }
  point(0x9A, kRoom9aPc);
  point(0x9B, kNeighborPc);
  const auto p9a = EncodeSpritePayload(2);
  bytes[kRoom9aPc] = 0x01;
  std::copy(p9a.begin(), p9a.end(), bytes.begin() + kRoom9aPc + 1);
  bytes[kNeighborPc] = 0x00;
  bytes[kNeighborPc + 1] = 0xFF;
  bytes[kEmptyPc] = 0x00;
  bytes[kEmptyPc + 1] = 0xFF;

  ASSERT_TRUE(rom_.LoadFromData(bytes).ok());
  PersistFixture();
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);

  handlers::DungeonPlaceSpriteCommandHandler handler;
  const std::vector<std::string> base_args = {
      "--room=0x9A", "--id=0xB8", "--x=16", "--y=10", "--format=json"};
  std::string dry_output;
  ASSERT_TRUE(handler.Run(base_args, &rom_, &dry_output).ok()) << dry_output;
  const auto dry_json = nlohmann::json::parse(dry_output).at("Place Sprite");
  EXPECT_EQ(dry_json.at("layout"), "native");
  EXPECT_EQ(dry_json.at("allocator_capability"), "bank09_tail");
  EXPECT_EQ(dry_json.at("storage_strategy"), "native_relocate");
  EXPECT_EQ(dry_json.at("source_snes_address"), "0x09D8B0");
  EXPECT_EQ(dry_json.at("planned_snes_address"), "0x09D8C2");
  EXPECT_EQ(dry_json.at("planned_stream_bytes"), 11);
  EXPECT_EQ(dry_json.at("bytes_written"), 13);
  EXPECT_EQ(dry_json.at("preflight_status"), "passed");
  ExpectUnchanged(baseline);

  auto write_args = base_args;
  write_args.push_back("--write");
  std::string write_output;
  ASSERT_TRUE(handler.Run(write_args, &rom_, &write_output).ok())
      << write_output;
  const auto write_json =
      nlohmann::json::parse(write_output).at("Place Sprite");
  EXPECT_EQ(write_json.at("storage_strategy"), "native_relocate");
  EXPECT_EQ(write_json.at("planned_snes_address"), "0x09D8C2");
  EXPECT_EQ(write_json.at("verified_reload"), true);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup_.rom_path.string()).ok());
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kTablePc, 0x9A), 0x04D8C2);
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kTablePc, 0x9B), kNeighborPc);
  auto room9a = zelda3::LoadRoomHeaderFromRom(&reopened, 0x9A);
  room9a.LoadSprites();
  ASSERT_EQ(room9a.GetSprites().size(), 3u);
  EXPECT_EQ(room9a.GetSprites()[2].id(), 0xB8);
  EXPECT_EQ(room9a.GetSprites()[2].x(), 16);
  EXPECT_EQ(room9a.GetSprites()[2].y(), 10);
  EXPECT_EQ(reopened.data()[0x04D8C2], 0x01);  // Preserved sort byte.
  auto room9b = zelda3::LoadRoomHeaderFromRom(&reopened, 0x9B);
  room9b.LoadSprites();
  EXPECT_TRUE(room9b.GetSprites().empty());
}

nlohmann::json RunNativeMove(Rom* rom, int x, int y, bool write,
                             absl::Status* status) {
  handlers::DungeonMoveSpriteCommandHandler handler;
  std::vector<std::string> args = {
      "--room=0xB8", "--index=0", absl::StrFormat("--x=%d", x),
      absl::StrFormat("--y=%d", y), "--format=json"};
  if (write) {
    args.push_back("--write");
  }
  std::string output;
  *status = handler.Run(args, rom, &output);
  return nlohmann::json::parse(output).at("Move Sprite");
}

TEST(DungeonNativeSpriteRouteTest, MoveWritesOnlyRoomStreamAndReverses) {
  Rom rom;
  ASSERT_TRUE(
      rom.LoadFromData(NativeSpriteRouteImage(kPlacementSpriteDataPc)).ok());
  ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto before = rom.vector();

  // Normal editor Save uses this same exact native room plan. Abandoning its
  // enclosing transaction must restore the caller before the CLI control.
  {
    ScopedRomTransaction transaction(rom);
    auto generic = zelda3::LoadRoomHeaderFromRom(&rom, kPlacementRoomId);
    generic.LoadSprites();
    generic.GetSprites()[0].set_x(12);
    generic.MarkSpritesDirty();
    ASSERT_TRUE(generic.SaveSprites().ok());
    EXPECT_NE(rom.vector(), before);
    EXPECT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  }
  EXPECT_EQ(rom.vector(), before);

  absl::Status status;
  auto preview = RunNativeMove(&rom, 12, 9, false, &status);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(preview.at("layout"), "native");
  EXPECT_EQ(preview.at("storage_strategy"), "native_in_place");
  EXPECT_EQ(preview.at("from_x"), 11);
  EXPECT_EQ(preview.at("from_y"), 10);
  EXPECT_EQ(rom.vector(), before);

  auto moved = RunNativeMove(&rom, 12, 9, true, &status);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(moved.at("verified_reload"), true);
  ASSERT_NE(rom.vector(), before);
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (rom.vector()[pc] != before[pc]) {
      EXPECT_GT(pc, static_cast<size_t>(kPlacementSpriteDataPc));
      EXPECT_LT(pc, static_cast<size_t>(kPlacementSpriteDataPc + 8));
    }
  }
  EXPECT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  EXPECT_EQ(ReadFile(cleanup.rom_path), rom.vector());

  RunNativeMove(&rom, 11, 10, true, &status);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), before);
}

TEST(DungeonNativeSpriteRouteTest, RejectsOverlordWithKeyBeforeSave) {
  auto image = NativeSpriteRouteImage(kPlacementSpriteDataPc);
  image[kPlacementSpriteDataPc + 3] = 0x0A;
  image[kPlacementSpriteDataPc + 4] = 0xFD;
  image[kPlacementSpriteDataPc + 5] = 0;
  image[kPlacementSpriteDataPc + 6] = 0xE4;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(image).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto before = rom.vector();
  handlers::DungeonMoveSpriteCommandHandler handler;
  for (bool write : {false, true}) {
    std::vector<std::string> args = {"--room=0xB8", "--index=0",
                                     "--x=11",      "--y=10",
                                     "--subtype=7", "--format=json"};
    if (write)
      args.push_back("--write");
    std::string output;
    const auto status = handler.Run(args, &rom, &output);
    EXPECT_TRUE(absl::IsInvalidArgument(status));
    EXPECT_THAT(std::string(status.message()), HasSubstr("cannot carry a key"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_EQ(ReadFile(cleanup.rom_path), before);
  }
}

TEST(DungeonNativeSpriteRouteTest, ChangesSubtypeWithoutReorderingPlacements) {
  Rom rom;
  ASSERT_TRUE(
      rom.LoadFromData(NativeSpriteRouteImage(kPlacementSpriteDataPc)).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto before = rom.vector();
  handlers::DungeonMoveSpriteCommandHandler handler;
  std::string output;
  auto apply = [&](int subtype, bool write) {
    std::vector<std::string> args = {"--room=0xB8",
                                     "--index=0",
                                     "--x=11",
                                     "--y=10",
                                     absl::StrFormat("--subtype=%d", subtype),
                                     "--format=json"};
    if (write)
      args.push_back("--write");
    output.clear();
    return handler.Run(args, &rom, &output);
  };
  EXPECT_FALSE(apply(32, true).ok());
  EXPECT_FALSE(apply(-1, true).ok());
  ASSERT_TRUE(apply(4, false).ok()) << output;
  auto preview = nlohmann::json::parse(output).at("Move Sprite");
  EXPECT_EQ(preview.at("from_subtype"), 0);
  EXPECT_EQ(preview.at("to_subtype"), 4);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), before);
  ASSERT_TRUE(apply(4, true).ok()) << output;
  auto expected = before;
  expected[kPlacementSpriteDataPc + 2] |= 0x80;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
  absl::Status status;
  auto moved = RunNativeMove(&rom, 12, 9, false, &status);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(moved.at("to_subtype"), 4);
  ASSERT_TRUE(apply(0, true).ok()) << output;
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), before);
}

TEST(DungeonNativeSpriteRouteTest, RefusesNativeOverworldStorage) {
  constexpr int kInsideOriginalSprites = 0x4C890;
  Rom rom;
  ASSERT_TRUE(
      rom.LoadFromData(NativeSpriteRouteImage(kInsideOriginalSprites)).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  absl::Status status;
  auto preview = RunNativeMove(&rom, 12, 9, true, &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_EQ(preview.at("preflight_status"), "failed");
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  const auto image = rom.vector();
  auto unplanned = image;
  unplanned[kPlacementSpriteEmptyPc + 4] ^= 1;
  const std::array<std::pair<uint32_t, uint32_t>, 1> elsewhere = {
      {{kPlacementSpriteEndPc, kPlacementSpriteEndPc + 1}}};
  EXPECT_EQ(rom.CommitNativeDungeonImage(image, unplanned, elsewhere).code(),
            absl::StatusCode::kPermissionDenied);
  auto owned = image;
  owned[kInsideOriginalSprites] ^= 1;
  const std::array<std::pair<uint32_t, uint32_t>, 1> owned_range = {
      {{kInsideOriginalSprites, kInsideOriginalSprites + 1}}};
  EXPECT_EQ(rom.CommitNativeDungeonImage(image, owned, owned_range).code(),
            absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(rom.vector(), baseline.bytes);
}

// The native fixture keeps overworld tables at 0x060000, so the native
// object tests use their own stream region.
constexpr int kNativeObjectDataPc = 0x0D0000;
constexpr int kNativeObjectAllocationPc = 0x0D0100;
constexpr int kNativeObjectDataEndPc = 0x0D0200;
constexpr int kNativeSourceStreamPc = kNativeObjectDataPc + 0x40;
constexpr int kNativeDescriptorPc = 0x147000;

void PutLong(std::vector<uint8_t>& bytes, int pc, uint32_t value) {
  bytes[pc] = value & 0xFF;
  bytes[pc + 1] = (value >> 8) & 0xFF;
  bytes[pc + 2] = (value >> 16) & 0xFF;
}

void WriteNativeObjectManifest(const std::filesystem::path& path,
                               int allocation_pc, int allocation_end_pc) {
  std::string extra_region;
  if (allocation_pc >= kNativeObjectDataEndPc ||
      allocation_end_pc <= kNativeObjectDataPc) {
    extra_region =
        absl::StrFormat(R"json(, {"start": "0x%06X", "end": "0x%06X"})json",
                        PcToSnes(allocation_pc), PcToSnes(allocation_end_pc));
  }
  std::ofstream output(path, std::ios::trunc);
  ASSERT_TRUE(output.is_open());
  output << absl::StrFormat(
      R"json({"manifest_version": 3, "dungeon_stream_regions": {"objects": {
  "pointer_table": "0x%06X", "pointer_count": %d,
  "pointer_encoding": "long24", "strategy": "copy_on_write",
  "data_regions": [{"start": "0x%06X", "end": "0x%06X"}%s],
  "allocation_regions": [{"start": "0x%06X", "end": "0x%06X"}]}}})json",
      PcToSnes(kObjectPointerTablePc), zelda3::kNumberOfRooms,
      PcToSnes(kNativeObjectDataPc), PcToSnes(kNativeObjectDataEndPc),
      extra_region, PcToSnes(allocation_pc), PcToSnes(allocation_end_pc));
  ASSERT_TRUE(output.good());
}

// A native special-overworld image with a synthetic object table. Room 0's
// doorless stream has no door marker and 16 bytes of capacity before the
// empty stream every other room shares; its pointers use the $80-$FF mirror.
std::vector<uint8_t> NativeObjectRouteImage(uint16_t capacity = 192) {
  test::native_overworld::NativeDirectoryFixture fixture(capacity);
  auto& bytes = fixture.bytes;
  PutLong(bytes, zelda3::kRoomObjectPointer, PcToSnes(kObjectPointerTablePc));
  PutLong(bytes, kObjectPointerTablePc,
          PcToSnes(kNativeObjectDataPc) | 0x800000);
  PutLong(bytes, zelda3::kDoorPointers,
          PcToSnes(kNativeObjectDataPc + 6) | 0x800000);
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    PutLong(bytes, kObjectPointerTablePc + room_id * 3,
            PcToSnes(kNativeObjectDataPc + 0x10));
    PutLong(bytes, zelda3::kDoorPointers + room_id * 3,
            PcToSnes(kNativeObjectDataPc + 0x18));
  }
  const std::vector<uint8_t> room0 = {kObjectHeaderByte0,
                                      kObjectHeaderByte1,
                                      0xFF,
                                      0xFF,
                                      0xFF,
                                      0xFF,
                                      0xFF,
                                      0xFF};
  const std::vector<uint8_t> empty = {0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                      0xFF, 0xF0, 0xFF, 0xFF, 0xFF};
  std::copy(room0.begin(), room0.end(), bytes.begin() + kNativeObjectDataPc);
  std::copy(empty.begin(), empty.end(),
            bytes.begin() + kNativeObjectDataPc + 0x10);

  const uint16_t pot_pointer = PcToSnes(kSyntheticPotTerminatorPc) & 0xFFFF;
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    bytes[zelda3::kRoomItemsPointers + room_id * 2] = pot_pointer & 0xFF;
    bytes[zelda3::kRoomItemsPointers + room_id * 2 + 1] = pot_pointer >> 8;
  }
  bytes[kSyntheticPotTerminatorPc] = 0xFF;
  bytes[kSyntheticPotTerminatorPc + 1] = 0xFF;
  bytes[zelda3::kChestsLengthPointer] = 0;
  bytes[zelda3::kChestsLengthPointer + 1] = 0;

  const uint32_t header_snes = PcToSnes(kRoomHeaderDataPc);
  PutLong(bytes, zelda3::kRoomHeaderPointer,
          PcToSnes(kRoomHeaderPointerTablePc));
  bytes[zelda3::kRoomHeaderPointerBank] = (header_snes >> 16) & 0xFF;
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    bytes[kRoomHeaderPointerTablePc + room_id * 2] = header_snes & 0xFF;
    bytes[kRoomHeaderPointerTablePc + room_id * 2 + 1] =
        (header_snes >> 8) & 0xFF;
  }
  std::copy(kRoomHeaderSentinel.begin(), kRoomHeaderSentinel.end(),
            bytes.begin() + kRoomHeaderDataPc);
  test::native_overworld::Reseal(&bytes, fixture.rows);
  return bytes;
}

// The source copy of room 0: one object per list and one door, 21 bytes.
std::vector<uint8_t> NativeObjectSourceImage() {
  auto bytes = NativeObjectRouteImage();
  std::vector<uint8_t> stream = {kObjectHeaderByte0, kObjectHeaderByte1};
  const auto append = [&stream](const zelda3::RoomObject& object) {
    const auto encoded = object.EncodeObjectToBytes();
    stream.insert(stream.end(), {encoded.b1, encoded.b2, encoded.b3});
  };
  append(zelda3::RoomObject(0x031, 1, 2, 6, 0));
  stream.insert(stream.end(), {0xFF, 0xFF});
  append(zelda3::RoomObject(0x112, 17, 34, 0, 1));
  stream.insert(stream.end(), {0xFF, 0xFF});
  append(zelda3::RoomObject(0xF92, 3, 4, 8, 2));
  stream.insert(stream.end(), {0xF0, 0xFF, 0x21, 0x04, 0xFF, 0xFF});
  std::copy(stream.begin(), stream.end(),
            bytes.begin() + kNativeSourceStreamPc);
  PutLong(bytes, kObjectPointerTablePc, PcToSnes(kNativeSourceStreamPc));
  return bytes;
}

absl::Status RunNativeImport(Rom* rom, std::vector<std::string> args,
                             nlohmann::json* result) {
  handlers::DungeonImportRoomObjectsCommandHandler handler;
  args.insert(args.begin(), {"--room=0x00", "--format=json"});
  std::string output;
  const absl::Status status = handler.Run(args, rom, &output);
  const auto parsed = nlohmann::json::parse(output, nullptr, false);
  if (result != nullptr && !parsed.is_discarded() &&
      parsed.contains("Import Room Objects")) {
    *result = parsed.at("Import Room Objects");
  }
  return status;
}

uint32_t ReadImageLong(const std::vector<uint8_t>& bytes, int pc) {
  return bytes[pc] | (bytes[pc + 1] << 8) | (bytes[pc + 2] << 16);
}

// A moved door stream with an explicit auxiliary pointer; no old-PC assumption.
std::vector<uint8_t> NativeDoorTypeImage(uint16_t capacity, int stream_pc) {
  auto image = NativeObjectRouteImage(capacity);
  const std::vector<uint8_t> stream = {kObjectHeaderByte0,
                                       kObjectHeaderByte1,
                                       0xFF,
                                       0xFF,
                                       0xFF,
                                       0xFF,
                                       0xF0,
                                       0xFF,
                                       0x81,
                                       0x18,
                                       0xFF,
                                       0xFF};
  std::copy(stream.begin(), stream.end(), image.begin() + stream_pc);
  PutLong(image, kObjectPointerTablePc, PcToSnes(stream_pc) | 0x800000);
  PutLong(image, zelda3::kDoorPointers, PcToSnes(stream_pc + 8) | 0x800000);
  test::native_overworld::NativeDirectoryFixture fixture(capacity);
  test::native_overworld::Reseal(&image, fixture.rows);
  return image;
}

TEST(DungeonNativeDoorTypeTest, DryRunWriteAndColdReopenBothCapacities) {
  for (const uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    constexpr int stream_pc = kNativeObjectDataPc + 0x80;
    Rom rom;
    ASSERT_TRUE(
        rom.LoadFromData(NativeDoorTypeImage(capacity, stream_pc)).ok());
    const auto before = rom.vector();
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    ScopedFileCleanup manifest(cleanup.rom_path.string() + ".manifest.json");
    WriteNativeObjectManifest(manifest.file_path, kNativeObjectAllocationPc,
                              kNativeObjectDataEndPc);
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    handlers::DungeonSetDoorTypeCommandHandler handler;
    std::vector<std::string> args = {
        "--room=0x00",
        "--x=46",
        "--y=58",
        "--type=0x00",
        "--expect-type=0x18",
        "--manifest=" + manifest.file_path.string(),
        "--format=json"};
    std::string output;
    ASSERT_TRUE(handler.Run(args, &rom, &output).ok()) << output;
    EXPECT_EQ(rom.vector(), before);
    EXPECT_EQ(ReadFile(cleanup.rom_path), before);
    EXPECT_TRUE(FindBackupArtifacts(cleanup.rom_path).empty());
    args.push_back("--write");
    const auto status = handler.Run(args, &rom, &output);
    ASSERT_TRUE(status.ok()) << status << output;
    auto expected = before;
    expected[stream_pc + 9] = 0;
    EXPECT_EQ(rom.vector(), expected);
    EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
    EXPECT_FALSE(rom.dirty());
    EXPECT_THAT(output, HasSubstr("\"verified_reload\": true"));
    const auto backups = FindBackupArtifacts(cleanup.rom_path);
    ASSERT_EQ(backups.size(), 1u);
    EXPECT_EQ(ReadFile(backups.front()), before);
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    const auto room = zelda3::LoadRoomFromRom(&reopened, 0);
    ASSERT_EQ(room.GetDoors().size(), 1u);
    EXPECT_EQ(room.GetDoors()[0].GetTileCoords(), std::make_pair(46, 58));
    EXPECT_EQ(room.GetDoors()[0].type, zelda3::DoorType::NormalDoor);
  }
}

TEST(DungeonNativeDoorTypeTest, RefusalsPreserveCallerDiskAndBackups) {
  for (const std::string refusal : {"stale", "type", "alias", "native_span"}) {
    for (const bool write : {false, true}) {
      SCOPED_TRACE(refusal + (write ? " write" : " dry-run"));
      test::native_overworld::NativeDirectoryFixture fixture;
      const int stream_pc = refusal == "native_span"
                                ? fixture.Entry(400).pc_address
                                : kNativeObjectDataPc + 0x80;
      auto image = NativeDoorTypeImage(192, stream_pc);
      if (refusal == "alias") {
        PutLong(image, kObjectPointerTablePc + 3, PcToSnes(stream_pc));
        PutLong(image, zelda3::kDoorPointers + 3, PcToSnes(stream_pc + 8));
      }
      Rom rom;
      ASSERT_TRUE(rom.LoadFromData(image).ok());
      ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
      ScopedFileCleanup manifest(cleanup.rom_path.string() + ".manifest.json");
      WriteNativeObjectManifest(manifest.file_path, stream_pc,
                                stream_pc + 0x40);
      WriteRomFile(rom, cleanup.rom_path);
      rom.set_filename(cleanup.rom_path.string());
      rom.set_dirty(false);
      handlers::DungeonSetDoorTypeCommandHandler handler;
      std::vector<std::string> args = {
          "--room=0x00",
          "--x=46",
          "--y=58",
          refusal == "type" ? "--type=0xFF" : "--type=0x00",
          refusal == "stale" ? "--expect-type=0x00" : "--expect-type=0x18",
          "--manifest=" + manifest.file_path.string(),
          "--format=json"};
      if (write)
        args.push_back("--write");
      std::string output;
      const auto status = handler.Run(args, &rom, &output);
      EXPECT_FALSE(status.ok()) << output;
      if (refusal == "native_span")
        EXPECT_THAT(std::string(status.message()),
                    HasSubstr("native overworld storage"));
      EXPECT_EQ(rom.vector(), image);
      EXPECT_EQ(ReadFile(cleanup.rom_path), image);
      EXPECT_FALSE(rom.dirty());
      EXPECT_TRUE(FindBackupArtifacts(cleanup.rom_path).empty());
    }
  }
}

std::vector<uint8_t> PotRelocationImage(uint16_t capacity,
                                        uint16_t position = 0x1A0C,
                                        uint8_t item = 0x09) {
  std::vector<uint8_t> image;
  if (capacity == 0) {
    Rom legacy;
    InitializePotItemRom(&legacy);
    image = legacy.vector();
  } else {
    image = NativeObjectRouteImage(capacity);
  }
  for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
    const uint16_t pointer = PcToSnes(room == 0 ? kPotDataPc : kOtherPotDataPc);
    image[zelda3::kRoomItemsPointers + room * 2] = pointer & 0xFF;
    image[zelda3::kRoomItemsPointers + room * 2 + 1] = pointer >> 8;
  }
  const std::vector<uint8_t> rows = {static_cast<uint8_t>(position),
                                     static_cast<uint8_t>(position >> 8),
                                     item,
                                     0x18,
                                     0x1A,
                                     0x0D,
                                     0xFF,
                                     0xFF};
  std::copy(rows.begin(), rows.end(), image.begin() + kPotDataPc);
  image[kOtherPotDataPc] = image[kOtherPotDataPc + 1] = 0xFF;
  return image;
}

TEST(DungeonPotRelocationTest, ValuePositionAndCombinedEditsPreserveExactRows) {
  // Zero denotes legacy storage; native cases cover both materialized counts.
  for (const uint16_t capacity : {0, 160, 192}) {
    for (const auto& [position, destination, item, replacement] :
         std::vector<std::tuple<uint16_t, uint16_t, uint8_t, uint8_t>>{
             {0x1A0C, 0x1A0C, 0x09, 0x0D},     // ordinary item value edit
             {0x1A0C, 0x1414, 0x09, 0x09},     // Arrow position-only relocation
             {0x1A18, 0x1594, 0x0D, 0x0D},     // Full Magic position-only
             {0xBA0D, 0xB415, 0x09, 0x0D}}) {  // retain all control bits
      SCOPED_TRACE(
          absl::StrFormat("%d %04X -> %04X", capacity, position, destination));
      Rom rom;
      ASSERT_TRUE(
          rom.LoadFromData(PotRelocationImage(capacity, position, item)).ok());
      const auto before = rom.vector();
      ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
      ScopedFileCleanup manifest(cleanup.rom_path.string() + ".manifest.json");
      WritePotItemManifest(manifest.file_path);
      WriteRomFile(rom, cleanup.rom_path);
      rom.set_filename(cleanup.rom_path.string());
      rom.set_dirty(false);
      std::vector<std::string> args = {
          "--room=0x00",
          "--index=0",
          absl::StrFormat("--expect-position=0x%04X", position),
          absl::StrFormat("--expect-item=0x%02X", item),
          absl::StrFormat("--item=0x%02X", replacement),
          "--manifest=" + manifest.file_path.string(),
          "--format=json"};
      if (destination != position)
        args.push_back(absl::StrFormat("--new-position=0x%04X", destination));
      handlers::DungeonSetPotItemCommandHandler handler;
      std::string output;
      const auto preview = handler.Run(args, &rom, &output);
      ASSERT_TRUE(preview.ok()) << preview << output;
      EXPECT_EQ(rom.vector(), before);
      EXPECT_EQ(ReadFile(cleanup.rom_path), before);
      EXPECT_TRUE(FindBackupArtifacts(cleanup.rom_path).empty());
      if (capacity != 0) {
        const auto result = nlohmann::json::parse(output).at("Set Pot Item");
        ASSERT_EQ(result.at("write_ranges").size(), 1u);
        EXPECT_EQ(result.at("write_ranges")[0].at("begin"), "0x00E000");
        EXPECT_EQ(result.at("write_ranges")[0].at("end"), "0x00E003");
      }
      args.push_back("--write");
      const auto status = handler.Run(args, &rom, &output);
      ASSERT_TRUE(status.ok()) << status << output;
      auto expected = before;
      expected[kPotDataPc] = destination & 0xFF;
      expected[kPotDataPc + 1] = destination >> 8;
      expected[kPotItemBytePc] = replacement;
      EXPECT_EQ(rom.vector(), expected);
      EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
      const auto backups = FindBackupArtifacts(cleanup.rom_path);
      ASSERT_EQ(backups.size(), 1u);
      EXPECT_EQ(ReadFile(backups.front()), before);
      Rom reopened;
      ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
      zelda3::Room room(0, &reopened);
      room.LoadPotItems();
      ASSERT_EQ(room.GetPotItems().size(), 2u);
      EXPECT_EQ(room.GetPotItems()[0].position, destination);
      EXPECT_EQ(room.GetPotItems()[0].item, replacement);
      EXPECT_EQ(room.GetPotItems()[1].position, 0x1A18);
      EXPECT_EQ(room.GetPotItems()[1].item, 0x0D);
    }
  }
}

TEST(DungeonPotRelocationTest,
     RejectsStaleDuplicateAliasFlagsAndForeignRowBytes) {
  for (const uint16_t capacity : {0, 160, 192}) {
    for (const std::string reason :
         {"position", "item", "duplicate", "masked_duplicate", "alias",
          "protected_low", "protected_high", "flags", "terminator", "no_op",
          "missing_value"}) {
      for (const bool write : {false, true}) {
        SCOPED_TRACE(absl::StrFormat("%d %s %d", capacity, reason, write));
        auto image = PotRelocationImage(capacity);
        if (reason == "alias") {
          image[zelda3::kRoomItemsPointers + 2] =
              image[zelda3::kRoomItemsPointers];
          image[zelda3::kRoomItemsPointers + 3] =
              image[zelda3::kRoomItemsPointers + 1];
        }
        if (reason == "masked_duplicate")
          image[kPotDataPc + 4] |= 0x80;
        Rom rom;
        ASSERT_TRUE(rom.LoadFromData(image).ok());
        ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
        ScopedFileCleanup manifest(cleanup.rom_path.string() +
                                   ".manifest.json");
        WritePotItemManifest(manifest.file_path,
                             reason == "protected_low"    ? kPotDataPc
                             : reason == "protected_high" ? kPotDataPc + 1
                                                          : -1);
        WriteRomFile(rom, cleanup.rom_path);
        rom.set_filename(cleanup.rom_path.string());
        rom.set_dirty(false);
        const std::string destination =
            reason == "duplicate" || reason == "masked_duplicate" ? "0x1A18"
            : reason == "flags"                                   ? "0x3414"
            : reason == "terminator"                              ? "0xFFFF"
            : reason == "no_op"                                   ? "0x1A0C"
                                                                  : "0x1414";
        std::vector<std::string> args = {
            "--room=0x00",
            "--index=0",
            "--item=0x09",
            reason == "position" ? "--expect-position=0x1A0E"
                                 : "--expect-position=0x1A0C",
            reason == "item" ? "--expect-item=0x0D" : "--expect-item=0x09",
            reason == "missing_value" ? "--new-position"
                                      : "--new-position=" + destination,
            "--manifest=" + manifest.file_path.string(),
            "--format=json"};
        if (write)
          args.push_back("--write");
        handlers::DungeonSetPotItemCommandHandler handler;
        std::string output;
        const auto status = handler.Run(args, &rom, &output);
        EXPECT_FALSE(status.ok()) << output;
        EXPECT_EQ(rom.vector(), image);
        EXPECT_EQ(ReadFile(cleanup.rom_path), image);
        EXPECT_FALSE(rom.dirty());
        EXPECT_TRUE(FindBackupArtifacts(cleanup.rom_path).empty());
      }
    }
  }
}

TEST(DungeonPotRelocationTest, NativeOwnedSpanRefusedInDryRunAndWrite) {
  for (const uint16_t capacity : {160, 192}) {
    test::native_overworld::NativeDirectoryFixture fixture(capacity);
    fixture.bytes = PotRelocationImage(capacity);
    // A synthetic directory-owned table over the row, without changing the
    // bank01 pot pointer contract. This grants no production storage ownership.
    fixture.Entry(1).pc_address = kPotDataPc;
    fixture.Entry(1).snes_address = PcToSnes(kPotDataPc);
    fixture.Seal();
    for (const bool write : {false, true}) {
      Rom rom;
      ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
      ASSERT_TRUE(handlers::IsNativeDungeonLayout(rom));
      ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
      ScopedFileCleanup manifest(cleanup.rom_path.string() + ".manifest.json");
      WritePotItemManifest(manifest.file_path);
      WriteRomFile(rom, cleanup.rom_path);
      rom.set_filename(cleanup.rom_path.string());
      rom.set_dirty(false);
      std::vector<std::string> args = {
          "--room=0x00",
          "--index=0",
          "--expect-position=0x1A0C",
          "--expect-item=0x09",
          "--item=0x09",
          "--new-position=0x1414",
          "--manifest=" + manifest.file_path.string(),
          "--format=json"};
      if (write)
        args.push_back("--write");
      handlers::DungeonSetPotItemCommandHandler handler;
      std::string output;
      const auto status = handler.Run(args, &rom, &output);
      EXPECT_THAT(std::string(status.message()),
                  HasSubstr("native overworld storage"));
      EXPECT_FALSE(status.ok());
      EXPECT_EQ(rom.vector(), fixture.bytes);
      EXPECT_EQ(ReadFile(cleanup.rom_path), fixture.bytes);
      EXPECT_TRUE(FindBackupArtifacts(cleanup.rom_path).empty());
    }
  }
}

TEST(DungeonNativeObjectRouteTest, ImportMovesStreamIntoAllocRangeAndReopens) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  const std::filesystem::path source_path =
      cleanup.rom_path.string() + ".source.sfc";
  ScopedFileCleanup source_cleanup(source_path);
  test::native_overworld::WriteBytes(source_path, NativeObjectSourceImage());
  const std::filesystem::path manifest_path =
      cleanup.rom_path.string() + ".manifest.json";
  ScopedFileCleanup manifest_cleanup(manifest_path);
  WriteNativeObjectManifest(manifest_path, kNativeObjectAllocationPc,
                            kNativeObjectDataEndPc);

  // A doorless stream without the door marker re-encodes byte for byte.
  auto generic = zelda3::LoadRoomFromRom(&rom, 0);
  EXPECT_EQ(
      generic.EncodeObjects(),
      std::vector<uint8_t>(baseline.bytes.begin() + kNativeObjectDataPc + 2,
                           baseline.bytes.begin() + kNativeObjectDataPc + 8));
  // The shared editor plan now admits this in-place edit on native layouts.
  // Its caller can still abandon the candidate without changing the ROM.
  {
    ScopedRomTransaction transaction(rom);
    generic.AddTileObject(zelda3::RoomObject(0x031, 1, 2, 6, 0));
    ASSERT_TRUE(generic.SaveObjects().ok());
    EXPECT_NE(rom.vector(), baseline.bytes);
    EXPECT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  }
  EXPECT_EQ(rom.vector(), baseline.bytes);

  const std::string source_arg = "--source-rom=" + source_path.string();
  const std::string manifest_arg = "--manifest=" + manifest_path.string();
  const int stream_pc = kNativeObjectAllocationPc + 0x80;
  const std::string alloc_arg =
      absl::StrFormat("--alloc-range=0x%06X-0x%06X", PcToSnes(stream_pc),
                      PcToSnes(kNativeObjectDataEndPc));

  // Without a manifest only an in-place rewrite is possible, and it does not
  // fit in the 16-byte slot.
  nlohmann::json out;
  EXPECT_FALSE(RunNativeImport(&rom, {source_arg, "--write"}, &out).ok());
  EXPECT_EQ(out.value("preflight_status", ""), "failed");
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  EXPECT_EQ(RunNativeImport(&rom,
                            {source_arg, manifest_arg,
                             absl::StrFormat("--alloc-range=0x%06X-0x%06X",
                                             PcToSnes(kNativeObjectDataPc),
                                             PcToSnes(kNativeObjectDataEndPc))},
                            nullptr)
                .code(),
            absl::StatusCode::kInvalidArgument);

  const absl::Status dry_run =
      RunNativeImport(&rom, {source_arg, manifest_arg, alloc_arg}, &out);
  ASSERT_TRUE(dry_run.ok()) << dry_run << out.dump();
  EXPECT_EQ(out.at("layout"), "native");
  EXPECT_EQ(out.at("storage_strategy"), "native_copy_on_write");
  EXPECT_EQ(out.at("planned_data_pc"), absl::StrFormat("0x%06X", stream_pc));
  EXPECT_EQ(out.at("stream_matches_source"), true);
  EXPECT_EQ(rom.vector(), baseline.bytes);

  const absl::Status written = RunNativeImport(
      &rom, {source_arg, manifest_arg, alloc_arg, "--write"}, &out);
  ASSERT_TRUE(written.ok()) << written << out.dump();
  EXPECT_EQ(out.at("verified_reload"), true);
  const auto& after = rom.vector();
  for (size_t pc = 0; pc < after.size(); ++pc) {
    if (after[pc] == baseline.bytes[pc])
      continue;
    const bool in_stream = pc >= static_cast<size_t>(stream_pc) &&
                           pc < static_cast<size_t>(stream_pc + 21);
    const bool in_slots =
        (pc >= kObjectPointerTablePc && pc < kObjectPointerTablePc + 3) ||
        (pc >= static_cast<size_t>(zelda3::kDoorPointers) &&
         pc < static_cast<size_t>(zelda3::kDoorPointers + 3));
    EXPECT_TRUE(in_stream || in_slots) << absl::StrFormat("0x%06X", pc);
  }
  const auto source = NativeObjectSourceImage();
  EXPECT_TRUE(std::equal(after.begin() + stream_pc,
                         after.begin() + stream_pc + 21,
                         source.begin() + kNativeSourceStreamPc));
  EXPECT_EQ(ReadImageLong(after, kObjectPointerTablePc),
            PcToSnes(stream_pc) | 0x800000);
  EXPECT_EQ(ReadImageLong(after, zelda3::kDoorPointers),
            PcToSnes(stream_pc + 17) | 0x800000);
  EXPECT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  EXPECT_EQ(ReadFile(cleanup.rom_path), rom.vector());
}

// Room 0 rewritten as a doorless stream with objects in its first list, and
// both runtime pointers aimed at it.
std::vector<uint8_t> NativeRoomWithObjectsImage(
    const std::vector<zelda3::RoomObject>& objects) {
  auto bytes = NativeObjectRouteImage();
  std::vector<uint8_t> stream = {kObjectHeaderByte0, kObjectHeaderByte1};
  for (const auto& object : objects) {
    const auto encoded = object.EncodeObjectToBytes();
    stream.insert(stream.end(), {encoded.b1, encoded.b2, encoded.b3});
  }
  stream.insert(stream.end(), {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
  std::copy(stream.begin(), stream.end(),
            bytes.begin() + kNativeSourceStreamPc);
  PutLong(bytes, kObjectPointerTablePc,
          PcToSnes(kNativeSourceStreamPc) | 0x800000);
  PutLong(bytes, zelda3::kDoorPointers,
          PcToSnes(kNativeSourceStreamPc + stream.size() - 2) | 0x800000);
  return bytes;
}

TEST(DungeonNativeObjectRouteTest, ImportRefusesChestOrderOrKindChange) {
  const zelda3::RoomObject small_a(0xF99, 4, 4, 0, 0);
  const zelda3::RoomObject small_b(0xF99, 10, 4, 0, 0);
  const zelda3::RoomObject big_b(0xFB1, 10, 4, 0, 0);
  const zelda3::RoomObject wall(0x031, 1, 2, 6, 0);
  Rom rom;
  ASSERT_TRUE(
      rom.LoadFromData(NativeRoomWithObjectsImage({small_a, small_b})).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  const std::filesystem::path source_path =
      cleanup.rom_path.string() + ".source.sfc";
  ScopedFileCleanup source_cleanup(source_path);
  const std::filesystem::path manifest_path =
      cleanup.rom_path.string() + ".manifest.json";
  ScopedFileCleanup manifest_cleanup(manifest_path);
  WriteNativeObjectManifest(manifest_path, kNativeObjectAllocationPc,
                            kNativeObjectDataEndPc);
  const std::vector<std::string> args = {
      "--source-rom=" + source_path.string(),
      "--manifest=" + manifest_path.string(),
      absl::StrFormat("--alloc-range=0x%06X-0x%06X",
                      PcToSnes(kNativeObjectAllocationPc + 0x80),
                      PcToSnes(kNativeObjectDataEndPc))};
  const auto dry_run = [&](const std::vector<zelda3::RoomObject>& source,
                           nlohmann::json* out) {
    test::native_overworld::WriteBytes(source_path,
                                       NativeRoomWithObjectsImage(source));
    return RunNativeImport(&rom, args, out);
  };

  // Control: a new non-chest object, chests unchanged and in order.
  nlohmann::json out;
  const absl::Status control = dry_run({wall, small_a, small_b}, &out);
  ASSERT_TRUE(control.ok()) << control << out.dump();
  EXPECT_EQ(out.at("preflight_status"), "passed");

  // Same chest count in both: reordered, then small to big.
  for (const auto& source :
       {std::vector{small_b, small_a}, std::vector{small_a, big_b}}) {
    out = nlohmann::json();
    const absl::Status status = dry_run(source, &out);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition)
        << status << out.dump();
    EXPECT_THAT(out.value("preflight_error", ""), HasSubstr("chest"));
    ASSERT_TRUE(out.contains("source_event_slot_objects")) << out.dump();
    ASSERT_TRUE(out.contains("target_event_slot_objects")) << out.dump();
    EXPECT_EQ(out.at("target_event_slot_objects").size(), 2u);
    EXPECT_EQ(out.at("source_event_slot_objects").size(), 2u);
    EXPECT_EQ(out.at("target_event_slot_objects").at(0).at("id"), "0xF99");
    EXPECT_EQ(out.at("target_event_slot_objects").at(0).at("tile8_x"), 4);
    EXPECT_EQ(out.at("target_event_slot_objects").at(0).at("tile8_y"), 4);
    EXPECT_EQ(out.at("target_event_slot_objects").at(0).at("list"), 0);
    EXPECT_EQ(out.at("target_event_slot_objects").at(0).at("order"), 0);
    EXPECT_THAT(out.value("event_slot_guidance", ""), HasSubstr("ordinary"));
  }
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

// NativeRoomWithObjectsImage plus a global chest table at kChestTableDataPc
// holding rows of (room word, receipt) in order.
std::vector<uint8_t> NativeRoomWithChestsImage(
    const std::vector<zelda3::RoomObject>& objects,
    const std::vector<std::pair<uint16_t, uint8_t>>& rows) {
  auto bytes = NativeRoomWithObjectsImage(objects);
  PutLong(bytes, zelda3::kChestsDataPointer1, PcToSnes(kChestTableDataPc));
  const int length =
      static_cast<int>(rows.size()) * zelda3::kChestTableRecordSize;
  bytes[zelda3::kChestsLengthPointer] = length & 0xFF;
  bytes[zelda3::kChestsLengthPointer + 1] = (length >> 8) & 0xFF;
  for (size_t i = 0; i < rows.size(); ++i) {
    const int record = kChestTableDataPc + static_cast<int>(i) * 3;
    bytes[record] = rows[i].first & 0xFF;
    bytes[record + 1] = rows[i].first >> 8;
    bytes[record + 2] = rows[i].second;
  }
  return bytes;
}

// Loads image as a native ROM backed by a temp file.
struct NativeChestRom {
  explicit NativeChestRom(const std::vector<uint8_t>& image)
      : cleanup(MakeUniqueTempRomPath()) {
    EXPECT_TRUE(rom.LoadFromData(image).ok());
    EXPECT_TRUE(handlers::IsNativeDungeonLayout(rom));
    rom.set_filename(cleanup.rom_path.string());
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_dirty(false);
  }
  Rom rom;
  ScopedRomArtifactsCleanup cleanup;
};

std::vector<int> ChangedPcs(const std::vector<uint8_t>& before,
                            const std::vector<uint8_t>& after) {
  std::vector<int> changed;
  for (size_t pc = 0; pc < before.size() && pc < after.size(); ++pc) {
    if (before[pc] != after[pc])
      changed.push_back(static_cast<int>(pc));
  }
  return changed;
}

TEST(DungeonDoctorTest, RefusesUnrecognizedLayoutBeforeReportingCoverage) {
  auto bytes = NativeRoomWithChestsImage({}, {});
  const auto pc = zelda3::kExpandedRoomMetadataPc;
  std::copy(zelda3::kExpandedRoomMetadataMagic.begin(),
            zelda3::kExpandedRoomMetadataMagic.end(), bytes.begin() + pc);
  bytes[pc + 4] = 0xFF;
  bytes[pc + 5] = 0xFF;
  NativeChestRom fixture(bytes);
  DungeonDoctorCommandHandler doctor;
  std::string output;
  const auto status =
      doctor.Run({"--all", "--format=json"}, &fixture.rom, &output);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_THAT(std::string(status.message()), HasSubstr("descriptor version"));
  EXPECT_THAT(output, Not(HasSubstr("total_rooms")));
}

// A closed 16x16 rim: 4x4 corners plus 8-tile faces enclose 8x8 Tile8 cells.
// Wall faces 0x001/0x002/0x061/0x062 draw `size` 2-tile repeats (size 4 = 8).
std::vector<zelda3::RoomObject> ClosedWallRimBox() {
  return {
      zelda3::RoomObject(0x100, 8, 8, 0, 0),
      zelda3::RoomObject(0x001, 12, 8, 4, 0),
      zelda3::RoomObject(0x102, 20, 8, 0, 0),
      zelda3::RoomObject(0x062, 20, 12, 4, 0),
      zelda3::RoomObject(0x103, 20, 20, 0, 0),
      zelda3::RoomObject(0x002, 12, 20, 4, 0),
      zelda3::RoomObject(0x101, 8, 20, 0, 0),
      zelda3::RoomObject(0x061, 8, 12, 4, 0),
  };
}

std::vector<nlohmann::json> ParseDoctorFindingObjects(
    const nlohmann::json& report) {
  std::vector<nlohmann::json> out;
  for (const auto& entry : report.at("findings")) {
    out.push_back(entry.is_string()
                      ? nlohmann::json::parse(entry.get<std::string>())
                      : entry);
  }
  return out;
}

std::vector<uint8_t> CensusRomWithRoom25(
    const std::vector<zelda3::RoomObject>& objects, bool drawable = true) {
  auto bytes = zelda3::test::BuildRoomCensusTestRom();
  std::vector<std::vector<uint8_t>> stream;
  for (const auto& object : objects) {
    const auto encoded = object.EncodeObjectToBytes();
    stream.push_back({encoded.b1, encoded.b2, encoded.b3});
  }
  zelda3::test::SetTestRoom(bytes, 0x25,
                            zelda3::test::kTestObjectDataPc + 0x400,
                            zelda3::test::TestRoomStream(stream), 0x9100, {});
  if (drawable) {
    // The fixture's header table overwrites the object tile pointers.
    for (int id : {0x001, 0x060})
      bytes[zelda3::kRoomObjectSubtype1 + id * 2 + 1] = 0;
  }
  return bytes;
}

TEST(DungeonDoctorTest, SaysWhenAnEarlierVersionWasNotCompared) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(CensusRomWithRoom25(
                                   {zelda3::RoomObject(0x001, 42, 24, 4),
                                    zelda3::RoomObject(0x060, 44, 18, 4)}))
                  .ok());
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(doctor.Run({"--room=0x25", "--format=json"}, &rom, &output).ok());
  const auto json = nlohmann::json::parse(output);
  EXPECT_EQ(json.value("previous_version_check", ""), "not_run");
  EXPECT_EQ(json.value("previous_version_note", ""),
            zelda3::kPreviousVersionNotComparedNote);
  for (const auto& finding : ParseDoctorFindingObjects(json))
    EXPECT_NE(finding.value("id", ""), "new_ceiling_over_wall");

  output.clear();
  ASSERT_TRUE(doctor.Run({"--room=0x25", "--format=text"}, &rom, &output).ok());
  EXPECT_THAT(output, HasSubstr(zelda3::kPreviousVersionNotComparedNote));
}

TEST(DungeonDoctorTest, BaselineReportsOnlyNewCoversAndUncomparedRooms) {
  const zelda3::RoomObject wall(0x001, 42, 24, 4);
  const zelda3::RoomObject cover(0x060, 44, 18, 4);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  Rom before;
  ASSERT_TRUE(before.LoadFromData(CensusRomWithRoom25({wall})).ok());
  WriteRomFile(before, cleanup.rom_path);
  const std::string baseline = "--baseline=" + cleanup.rom_path.string();

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(CensusRomWithRoom25({wall, cover})).ok());
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(
      doctor.Run({"--room=0x25", baseline, "--format=json"}, &rom, &output)
          .ok());
  auto json = nlohmann::json::parse(output);
  EXPECT_EQ(json.value("previous_version_check", ""), "run");
  EXPECT_EQ(json.value("previous_version_rooms_compared", -1), 1);
  int covers = 0;
  for (const auto& finding : ParseDoctorFindingObjects(json))
    covers += finding.value("id", "") == "new_ceiling_over_wall";
  EXPECT_EQ(covers, 1);

  // Room $25 is empty in this earlier ROM, so there is nothing to compare.
  Rom empty;
  ASSERT_TRUE(empty.LoadFromData(CensusRomWithRoom25({})).ok());
  WriteRomFile(empty, cleanup.rom_path);
  output.clear();
  ASSERT_TRUE(
      doctor.Run({"--room=0x25", baseline, "--format=json"}, &rom, &output)
          .ok());
  json = nlohmann::json::parse(output);
  EXPECT_EQ(json.value("previous_version_rooms_compared", -1), 0);
  EXPECT_EQ(json.value("previous_version_rooms_not_compared",
                       nlohmann::json::array()),
            nlohmann::json::array({"0x25"}));
  EXPECT_EQ(json.value("previous_version_note", ""),
            zelda3::kPreviousVersionNotComparedNote);
}

TEST(DungeonDoctorTest, AnUnloadableRoomIsListedAndAnEmptyRoomNeedsNoNote) {
  const auto before_bytes =
      CensusRomWithRoom25({zelda3::RoomObject(0x001, 42, 24, 4)});
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  Rom before;
  ASSERT_TRUE(before.LoadFromData(before_bytes).ok());
  WriteRomFile(before, cleanup.rom_path);
  const auto run = [&](const std::vector<uint8_t>& bytes) {
    Rom rom;
    EXPECT_TRUE(rom.LoadFromData(bytes).ok());
    DungeonDoctorCommandHandler doctor;
    std::string output;
    EXPECT_TRUE(
        doctor
            .Run({"--room=0x25", "--baseline=" + cleanup.rom_path.string(),
                  "--format=json"},
                 &rom, &output)
            .ok());
    return nlohmann::json::parse(output);
  };

  auto unloadable = before_bytes;
  std::fill_n(
      unloadable.begin() + zelda3::test::kTestObjectPointerTablePc + 0x25 * 3,
      3, 0xFF);
  auto json = run(unloadable);
  EXPECT_EQ(json.value("previous_version_rooms_not_compared",
                       nlohmann::json::array()),
            nlohmann::json::array({"0x25"}));
  EXPECT_EQ(json.value("previous_version_note", ""),
            zelda3::kPreviousVersionNotComparedNote);

  // Nothing in an empty room can cover a wall.
  json = run(CensusRomWithRoom25({}));
  EXPECT_EQ(json.value("previous_version_rooms_compared", -1), 1);
  EXPECT_FALSE(json.contains("previous_version_note"));
}

TEST(DungeonDoctorTest, AnUntraceableRoomIsNotComparedRatherThanClean) {
  const zelda3::RoomObject wall(0x001, 42, 24, 4);
  const zelda3::RoomObject cover(0x060, 44, 18, 4);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  Rom before;
  ASSERT_TRUE(before.LoadFromData(CensusRomWithRoom25({wall}, false)).ok());
  WriteRomFile(before, cleanup.rom_path);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(CensusRomWithRoom25({wall, cover})).ok());
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(
      doctor
          .Run({"--room=0x25", "--baseline=" + cleanup.rom_path.string(),
                "--format=json"},
               &rom, &output)
          .ok());
  const auto json = nlohmann::json::parse(output);
  EXPECT_EQ(json.value("previous_version_rooms_compared", -1), 0);
  EXPECT_EQ(json.value("previous_version_note", ""),
            zelda3::kPreviousVersionNotComparedNote);
  ASSERT_EQ(json["previous_version_errors"].size(), 1);
  EXPECT_THAT(json["previous_version_errors"][0].get<std::string>(),
              HasSubstr("0x25: earlier room: no usable draw trace for #0"));
}

TEST(DungeonDoctorTest, RefusesABaselineThatCannotShowAChange) {
  const auto bytes =
      CensusRomWithRoom25({zelda3::RoomObject(0x001, 42, 24, 4)});
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  DungeonDoctorCommandHandler doctor;
  std::string output;
  EXPECT_FALSE(doctor
                   .Run({"--room=0x25", "--baseline=/no/such/earlier.sfc",
                         "--format=json"},
                        &rom, &output)
                   .ok());
  // The same bytes would always look clean.
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  output.clear();
  const auto same =
      doctor.Run({"--room=0x25", "--baseline=" + cleanup.rom_path.string(),
                  "--format=json"},
                 &rom, &output);
  EXPECT_EQ(same.code(), absl::StatusCode::kInvalidArgument) << same;
}

bool HasFindingId(const std::vector<nlohmann::json>& findings,
                  const std::string& id) {
  for (const auto& f : findings) {
    if (f.value("id", "") == id) {
      return true;
    }
  }
  return false;
}

TEST(DungeonDoctorTest, FlagsStackedWallFaceRows) {
  const zelda3::RoomObject wall_top(0x001, 10, 8, 3, 0);
  const zelda3::RoomObject wall_stacked(0x001, 10, 12, 3, 0);
  NativeChestRom stacked_horiz(
      NativeRoomWithChestsImage({wall_top, wall_stacked}, {}));
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &stacked_horiz.rom, &output)
          .ok())
      << output;
  const auto json = nlohmann::json::parse(output);
  const auto findings = ParseDoctorFindingObjects(json);
  EXPECT_TRUE(HasFindingId(findings, "stacked_wall_face")) << output;
  EXPECT_FALSE(HasFindingId(findings, "closed_wall_rim_no_ceiling_fill"));
  const auto room_entry =
      nlohmann::json::parse(json.at("rooms").at(0).get<std::string>());
  EXPECT_TRUE(room_entry.at("objects_valid").get<bool>());

  // Vertical stacked wall faces (0x061 side-by-side) also trigger.
  const zelda3::RoomObject v_left(0x061, 8, 10, 3, 0);
  const zelda3::RoomObject v_right(0x061, 12, 10, 3, 0);
  NativeChestRom stacked_vert(NativeRoomWithChestsImage({v_left, v_right}, {}));
  output.clear();
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &stacked_vert.rom, &output)
          .ok())
      << output;
  EXPECT_TRUE(
      HasFindingId(ParseDoctorFindingObjects(nlohmann::json::parse(output)),
                   "stacked_wall_face"))
      << output;

  // Separated opposite walls and collinear continuations stay clean.
  const zelda3::RoomObject wall_ext(0x001, 18, 8, 3, 0);
  const zelda3::RoomObject wall_south(0x002, 10, 20, 3, 0);
  NativeChestRom valid(
      NativeRoomWithChestsImage({wall_top, wall_ext, wall_south}, {}));
  output.clear();
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &valid.rom, &output).ok())
      << output;
  EXPECT_FALSE(
      HasFindingId(ParseDoctorFindingObjects(nlohmann::json::parse(output)),
                   "stacked_wall_face"))
      << output;
}

TEST(DungeonDoctorTest, FlagsClosedWallRimWithoutCeilingOrFloor) {
  NativeChestRom no_fill(NativeRoomWithChestsImage(ClosedWallRimBox(), {}));
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &no_fill.rom, &output).ok())
      << output;
  EXPECT_TRUE(
      HasFindingId(ParseDoctorFindingObjects(nlohmann::json::parse(output)),
                   "closed_wall_rim_no_ceiling_fill"))
      << output;

  // A partial 4x4 ceiling (0x0C0 size=0) leaves 48 of 64 interior cells open.
  auto partial_objects = ClosedWallRimBox();
  partial_objects.emplace_back(0x0C0, 12, 12, 0, 0);
  NativeChestRom partial_fill(NativeRoomWithChestsImage(partial_objects, {}));
  output.clear();
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &partial_fill.rom, &output)
          .ok())
      << output;
  EXPECT_TRUE(
      HasFindingId(ParseDoctorFindingObjects(nlohmann::json::parse(output)),
                   "closed_wall_rim_incomplete_ceiling_fill"))
      << output;
}

TEST(DungeonDoctorTest, AllowsClosedWallRimWithCeilingFillOrFloor) {
  // Full 8x8 ceiling fill (0x0C0 size=0x05 -> 2x2 super-squares = 8x8 tiles).
  auto ceiling_objects = ClosedWallRimBox();
  ceiling_objects.emplace_back(0x0C0, 12, 12, 0x05, 0);
  NativeChestRom filled_ceiling(NativeRoomWithChestsImage(ceiling_objects, {}));
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &filled_ceiling.rom, &output)
          .ok())
      << output;
  const auto ceiling_findings =
      ParseDoctorFindingObjects(nlohmann::json::parse(output));
  EXPECT_FALSE(
      HasFindingId(ceiling_findings, "closed_wall_rim_no_ceiling_fill"))
      << output;
  EXPECT_FALSE(
      HasFindingId(ceiling_findings, "closed_wall_rim_incomplete_ceiling_fill"))
      << output;
  EXPECT_FALSE(HasFindingId(ceiling_findings, "stacked_wall_face")) << output;

  // Explicit 8x8 floor tile object (0x0C4 Floor 1) inside the rim is valid.
  auto floor_objects = ClosedWallRimBox();
  floor_objects.emplace_back(0x0C4, 12, 12, 0x05, 0);
  NativeChestRom filled_floor(NativeRoomWithChestsImage(floor_objects, {}));
  output.clear();
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &filled_floor.rom, &output)
          .ok())
      << output;
  const auto floor_findings =
      ParseDoctorFindingObjects(nlohmann::json::parse(output));
  EXPECT_FALSE(HasFindingId(floor_findings, "closed_wall_rim_no_ceiling_fill"))
      << output;
  EXPECT_FALSE(
      HasFindingId(floor_findings, "closed_wall_rim_incomplete_ceiling_fill"))
      << output;
}

TEST(DungeonDoctorTest, AllowsOpenSplitDividerAndPlayableChamberWithSprites) {
  // Room-spanning horizontal divider wall stays open to exterior room bounds.
  const zelda3::RoomObject split_left(0x002, 0, 16, 15, 0);
  const zelda3::RoomObject split_right(0x002, 32, 16, 15, 0);
  NativeChestRom split_rom(
      NativeRoomWithChestsImage({split_left, split_right}, {}));
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &split_rom.rom, &output).ok())
      << output;
  const auto split_findings =
      ParseDoctorFindingObjects(nlohmann::json::parse(output));
  EXPECT_FALSE(HasFindingId(split_findings, "closed_wall_rim_no_ceiling_fill"))
      << output;
  EXPECT_FALSE(HasFindingId(split_findings, "stacked_wall_face")) << output;

  // Closed rim with a sprite inside marks a playable enclosed sub-chamber.
  // The fixture image is inspection-only once loaded, so the sprite pointer
  // table and streams go into the image bytes before the ROM opens.
  auto bytes = NativeRoomWithChestsImage(ClosedWallRimBox(), {});
  bytes[zelda3::kRoomsSpritePointer] = 0x00;
  bytes[zelda3::kRoomsSpritePointer + 1] = 0x80;
  const int table_pc = SnesToPc(0x098000);
  const auto set_sprite_pointer = [&](int room_id, int pc_addr) {
    const uint32_t snes = PcToSnes(pc_addr);
    bytes[table_pc + room_id * 2] = snes & 0xFF;
    bytes[table_pc + room_id * 2 + 1] = (snes >> 8) & 0xFF;
  };
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    set_sprite_pointer(room_id, zelda3::kSpritesData + 0x20);
  }
  set_sprite_pointer(0, zelda3::kSpritesData);
  // Sort byte, then one sprite at 16px (7,7) = Tile8 (14,14), inside the rim.
  const std::vector<uint8_t> room0_sprites = {0x00, 7, 7, 0x10, 0xFF};
  std::copy(room0_sprites.begin(), room0_sprites.end(),
            bytes.begin() + zelda3::kSpritesData);
  bytes[zelda3::kSpritesData + 0x20] = 0x00;
  bytes[zelda3::kSpritesData + 0x21] = 0xFF;
  NativeChestRom sprite_rom(bytes);
  output.clear();
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &sprite_rom.rom, &output).ok())
      << output;
  const auto sprite_json = nlohmann::json::parse(output);
  EXPECT_EQ(sprite_json.at("total_sprites").get<int>(), 1) << output;
  EXPECT_FALSE(HasFindingId(ParseDoctorFindingObjects(sprite_json),
                            "closed_wall_rim_no_ceiling_fill"))
      << output;
}

std::vector<nlohmann::json> RunDoctorFindings(
    const std::vector<zelda3::RoomObject>& objects) {
  NativeChestRom fixture(NativeRoomWithChestsImage(objects, {}));
  DungeonDoctorCommandHandler doctor;
  std::string output;
  EXPECT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &fixture.rom, &output).ok())
      << output;
  return ParseDoctorFindingObjects(nlohmann::json::parse(output));
}

// A wall return hanging from a north wall between two doors (Oracle D4 room
// 0x46, accepted revision): concave joins at the outer wall, side faces,
// convex corners, a bottom run, and a 0x0C0 ceiling filling the interior.
std::vector<zelda3::RoomObject> CeilingFilledWallReturn() {
  return {
      zelda3::RoomObject(0x001, 6, 36, 0, 0),   // outer wall, 52 tiles
      zelda3::RoomObject(0x102, 22, 36, 0, 0),  // concave NW join
      zelda3::RoomObject(0x100, 34, 36, 0, 0),  // concave NE join
      zelda3::RoomObject(0x0C0, 26, 36, 5, 0),  // 8x8 ceiling fill
      zelda3::RoomObject(0x062, 22, 40, 2, 0),  // west face
      zelda3::RoomObject(0x061, 34, 40, 2, 0),  // east face
      zelda3::RoomObject(0x106, 22, 44, 0, 0),  // convex SW
      zelda3::RoomObject(0x104, 34, 44, 0, 0),  // convex SE
      zelda3::RoomObject(0x001, 26, 44, 4, 0),  // bottom run
  };
}

TEST(DungeonDoctorTest, ListsWallLintRulesInJson) {
  NativeChestRom fixture(NativeRoomWithChestsImage({}, {}));
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &fixture.rom, &output).ok())
      << output;
  const auto json = nlohmann::json::parse(output);
  ASSERT_TRUE(json.contains("wall_lint_rules")) << output;
  std::vector<std::string> rules;
  for (const auto& rule : json.at("wall_lint_rules")) {
    rules.push_back(rule.get<std::string>());
  }
  EXPECT_THAT(rules, ::testing::Contains("stacked_wall_face"));
  EXPECT_THAT(rules, ::testing::Contains("wall_corner_missing_arm"));
  EXPECT_THAT(rules, ::testing::Contains("prop_overlaps_wall"));
  EXPECT_THAT(rules, ::testing::Contains("floor_overlaps_wall_or_stair"));
  EXPECT_THAT(rules, ::testing::Contains("wall_overwrites_stair"));
  EXPECT_THAT(rules, ::testing::Contains("swim_stair_water_polarity"));
  EXPECT_THAT(rules, ::testing::Contains("water_bleeds_outside_basin"));
  EXPECT_THAT(rules, ::testing::Contains("diagonal_wall_unmasked_back"));
  EXPECT_THAT(rules, ::testing::Contains("diagonal_wall_missing_join_wall"));
}

TEST(DungeonDoctorTest, AcceptsCeilingFilledWallReturn) {
  const auto findings = RunDoctorFindings(CeilingFilledWallReturn());
  EXPECT_FALSE(HasFindingId(findings, "stacked_wall_face"));
  EXPECT_FALSE(HasFindingId(findings, "wall_corner_missing_arm"));
  EXPECT_FALSE(HasFindingId(findings, "closed_wall_rim_no_ceiling_fill"));
  EXPECT_FALSE(
      HasFindingId(findings, "closed_wall_rim_incomplete_ceiling_fill"));
}

TEST(DungeonDoctorTest, FlagsWallReturnFilledWithStackedFaces) {
  // The rejected revision filled the same return with two extra 0x001 rows
  // instead of a ceiling ("it needs ceiling tiles not repeated walls").
  auto objects = CeilingFilledWallReturn();
  objects.erase(objects.begin() + 3);  // drop the 0x0C0 fill
  objects.emplace_back(0x001, 26, 38, 4, 0);
  objects.emplace_back(0x001, 26, 41, 4, 0);
  const auto findings = RunDoctorFindings(objects);
  EXPECT_TRUE(HasFindingId(findings, "stacked_wall_face"));
  EXPECT_FALSE(HasFindingId(findings, "wall_corner_missing_arm"));
}

TEST(DungeonDoctorTest, FlagsWallCornerWithoutJoiningRuns) {
  // A convex SW corner alone on the floor joins nothing on its N or E side.
  const auto lone =
      RunDoctorFindings({zelda3::RoomObject(0x106, 30, 30, 0, 0)});
  ASSERT_TRUE(HasFindingId(lone, "wall_corner_missing_arm"));
  for (const auto& f : lone) {
    if (f.value("id", "") == "wall_corner_missing_arm") {
      EXPECT_THAT(f.value("message", ""), HasSubstr("0x106 at (30,30)"));
      EXPECT_THAT(f.value("message", ""), HasSubstr("its NE side"));
    }
  }

  // With only the west face above it, the east arm is still missing.
  const auto half = RunDoctorFindings({
      zelda3::RoomObject(0x062, 30, 26, 2, 0),
      zelda3::RoomObject(0x106, 30, 30, 0, 0),
  });
  ASSERT_TRUE(HasFindingId(half, "wall_corner_missing_arm"));
  for (const auto& f : half) {
    if (f.value("id", "") == "wall_corner_missing_arm") {
      EXPECT_THAT(f.value("message", ""), HasSubstr("its E side"));
    }
  }

  // A stair closes an arm just as a wall run does.
  const auto stair_join = RunDoctorFindings({
      zelda3::RoomObject(0x062, 30, 26, 2, 0),
      zelda3::RoomObject(0x106, 30, 30, 0, 0),
      zelda3::RoomObject(0x131, 34, 30, 0, 0),
  });
  EXPECT_FALSE(HasFindingId(stair_join, "wall_corner_missing_arm"));

  // An arm that runs off the room edge needs no join: convex SE 0x104 at the
  // top edge, with its west arm joined by a north-side run.
  const auto edge = RunDoctorFindings({
      zelda3::RoomObject(0x001, 52, 0, 4, 0),
      zelda3::RoomObject(0x104, 60, 0, 0, 0),
  });
  EXPECT_FALSE(HasFindingId(edge, "wall_corner_missing_arm"));
}

TEST(DungeonDoctorTest, WallCornerJoinUsesSharedStairPredicate) {
  // Previously missed lower straight stair (0xFA6) closes the corner's E arm.
  const auto lower_stair_join = RunDoctorFindings({
      zelda3::RoomObject(0x062, 30, 26, 2, 0),
      zelda3::RoomObject(0x106, 30, 30, 0, 0),
      zelda3::RoomObject(0xFA6, 34, 30, 0, 0),
  });
  EXPECT_FALSE(HasFindingId(lower_stair_join, "wall_corner_missing_arm"));

  // Non-stairs (0x134 Block previously swept into 0x12D..0x13F, and 0x05D
  // Thick rail) do not close a wall corner arm.
  const auto block_not_stair = RunDoctorFindings({
      zelda3::RoomObject(0x062, 30, 26, 2, 0),
      zelda3::RoomObject(0x106, 30, 30, 0, 0),
      zelda3::RoomObject(0x134, 34, 30, 0, 0),
  });
  EXPECT_TRUE(HasFindingId(block_not_stair, "wall_corner_missing_arm"));

  const auto rail_not_stair = RunDoctorFindings({
      zelda3::RoomObject(0x062, 30, 26, 2, 0),
      zelda3::RoomObject(0x106, 30, 30, 0, 0),
      zelda3::RoomObject(0x05D, 34, 30, 0, 0),
  });
  EXPECT_TRUE(HasFindingId(rail_not_stair, "wall_corner_missing_arm"));
}

TEST(DungeonDoctorTest, FlagsPropOverlappingWallAndAcceptsClearProp) {
  // Orange pegs clipping into a horizontal wall face OR its bottom brick trim
  // row (y=7 on a y=4..7 north wall).
  const auto clipped = RunDoctorFindings({
      zelda3::RoomObject(0x001, 8, 4, 8, 0),
      zelda3::RoomObject(0x093, 12, 6, 1, 0),
  });
  EXPECT_TRUE(HasFindingId(clipped, "prop_overlaps_wall"));

  const auto trim_bleed = RunDoctorFindings({
      zelda3::RoomObject(0x001, 8, 4, 8, 0),
      zelda3::RoomObject(0x093, 12, 7, 2, 0),
  });
  EXPECT_TRUE(HasFindingId(trim_bleed, "prop_overlaps_wall"));

  // Orange pegs placed cleanly inside the playable floor below the wall (y=8).
  const auto clear = RunDoctorFindings({
      zelda3::RoomObject(0x001, 8, 4, 8, 0),
      zelda3::RoomObject(0x093, 12, 8, 2, 0),
  });
  EXPECT_FALSE(HasFindingId(clear, "prop_overlaps_wall"));
}

TEST(DungeonDoctorTest, FlagsFloorOverwritingWallOrStair) {
  // Floor 4 stamp drawn after a lower wall overwrites the wall's tiles.
  const auto clobber = RunDoctorFindings({
      zelda3::RoomObject(0x003, 24, 40, 7, 0),
      zelda3::RoomObject(0x0C7, 24, 38, 4, 0),
  });
  EXPECT_TRUE(HasFindingId(clobber, "floor_overlaps_wall_or_stair"));

  // Same floor stamp drawn BEFORE the wall, or kept clear above y=40, is clean.
  const auto before_wall = RunDoctorFindings({
      zelda3::RoomObject(0x0C7, 24, 38, 4, 0),
      zelda3::RoomObject(0x003, 24, 40, 7, 0),
  });
  EXPECT_FALSE(HasFindingId(before_wall, "floor_overlaps_wall_or_stair"));

  const auto clear_of_wall = RunDoctorFindings({
      zelda3::RoomObject(0x003, 24, 40, 7, 0),
      zelda3::RoomObject(0x0C7, 24, 34, 0, 0),
  });
  EXPECT_FALSE(HasFindingId(clear_of_wall, "floor_overlaps_wall_or_stair"));
}

TEST(DungeonDoctorTest, FlagsWallDrawnAfterStairOverwritingIt) {
  const auto overwritten = RunDoctorFindings({
      zelda3::RoomObject(0xFB3, 16, 47, 12, 0),
      zelda3::RoomObject(0x004, 16, 47, 8, 0),
  });
  EXPECT_TRUE(HasFindingId(overwritten, "wall_overwrites_stair"));

  const auto stair_on_top = RunDoctorFindings({
      zelda3::RoomObject(0x004, 16, 47, 8, 0),
      zelda3::RoomObject(0xFB3, 16, 47, 12, 0),
  });
  EXPECT_FALSE(HasFindingId(stair_on_top, "wall_overwrites_stair"));
}

TEST(DungeonDoctorTest, FlagsInvertedSwimStairWaterPolarity) {
  // Backwards south swim stair (0xFB3) placed on an island's south edge where
  // dry land is NORTH (y=39) and Layer 1 water is SOUTH (y=44).
  const auto inverted_fb3 = RunDoctorFindings({
      zelda3::RoomObject(0xFB3, 30, 40, 12, 0),
      zelda3::RoomObject(0x0C9, 24, 44, 5, 1),
      zelda3::RoomObject(0x0D9, 24, 44, 5, 1),
  });
  EXPECT_TRUE(HasFindingId(inverted_fb3, "swim_stair_water_polarity"));

  // Valid north-bank stair (0x133: dry N, water S) and south-bank stair
  // (0xFB3: water N, dry S).
  const auto valid_basin = RunDoctorFindings({
      zelda3::RoomObject(0x133, 30, 12, 0, 0),
      zelda3::RoomObject(0xFB3, 30, 28, 12, 0),
      zelda3::RoomObject(0x0C9, 24, 16, 15, 1),
      zelda3::RoomObject(0x0D9, 24, 16, 15, 1),
  });
  EXPECT_FALSE(HasFindingId(valid_basin, "swim_stair_water_polarity"));
}

TEST(DungeonDoctorTest, FlagsFloodWaterBleedingOverLowerWallCoping) {
  // Flood water covering 0x003 north coping at y=40.
  const auto bleeding = RunDoctorFindings({
      zelda3::RoomObject(0x003, 24, 40, 7, 0),
      zelda3::RoomObject(0x0C9, 20, 40, 10, 1),
  });
  EXPECT_TRUE(HasFindingId(bleeding, "water_bleeds_outside_basin"));

  // Flood water overhanging 0x004 south wall top face (y=50).
  const auto south_bleed = RunDoctorFindings({
      zelda3::RoomObject(0x004, 20, 50, 7, 0),
      zelda3::RoomObject(0x0C9, 20, 43, 13, 1),  // y=43..50
  });
  EXPECT_TRUE(HasFindingId(south_bleed, "water_bleeds_outside_basin"));

  // Flood water stopping cleanly at y=49 above 0x004 at y=50, and starting at
  // y=41 below 0x003 at y=40.
  const auto trimmed = RunDoctorFindings({
      zelda3::RoomObject(0x003, 24, 40, 7, 0),
      zelda3::RoomObject(0x004, 24, 50, 7, 0),
      zelda3::RoomObject(0x0C9, 20, 41, 13, 1),  // y=41..48
  });
  EXPECT_FALSE(HasFindingId(trimmed, "water_bleeds_outside_basin"));
}

TEST(DungeonDoctorTest, FlagsDiagonalWallWithoutAlignedCeilingMask) {
  // Unmasked NW diagonal wall (0x00D) and misaligned SE diagonal (0x010).
  const auto unmasked_nw = RunDoctorFindings({
      zelda3::RoomObject(0x00D, 10, 18, 2, 0),
  });
  EXPECT_TRUE(HasFindingId(unmasked_nw, "diagonal_wall_unmasked_back"));

  const auto misaligned_se = RunDoctorFindings({
      zelda3::RoomObject(0x010, 23, 25, 1, 0),
      zelda3::RoomObject(0x0A3, 26, 30, 0, 0),
  });
  EXPECT_TRUE(HasFindingId(misaligned_se, "diagonal_wall_unmasked_back"));

  // Canonical vanilla ALTTP pairings (room 0x046 NW & SE corners) pass cleanly
  // when paired with their post-diagonal vertical join wall (0x061 / 0x062).
  const auto missing_join = RunDoctorFindings({
      zelda3::RoomObject(0x00D, 2, 10, 1, 0),
      zelda3::RoomObject(0x0A0, 2, 4, 2, 0),
  });
  EXPECT_FALSE(HasFindingId(missing_join, "diagonal_wall_unmasked_back"));
  EXPECT_TRUE(HasFindingId(missing_join, "diagonal_wall_missing_join_wall"));

  const auto canonical = RunDoctorFindings({
      zelda3::RoomObject(0x00D, 2, 10, 1, 0),
      zelda3::RoomObject(0x0A0, 2, 4, 2, 0),
      zelda3::RoomObject(0x061, 2, 11, 6, 0),
      zelda3::RoomObject(0x010, 23, 25, 1, 0),
      zelda3::RoomObject(0x0A3, 24, 29, 2, 0),
  });
  EXPECT_FALSE(HasFindingId(canonical, "diagonal_wall_unmasked_back"));
  EXPECT_FALSE(HasFindingId(canonical, "diagonal_wall_missing_join_wall"));
}

TEST(DungeonNativeChestTest, SetChestItemWritesOnlyTheReceiptByte) {
  const zelda3::RoomObject chest(0xF99, 4, 4, 0, 0);
  NativeChestRom fixture(NativeRoomWithChestsImage({chest}, {{0x0000, 0x24}}));
  const auto image = fixture.rom.vector();

  handlers::DungeonSetChestItemCommandHandler handler;
  std::string output;
  // A stale guard refuses without touching the ROM.
  EXPECT_EQ(handler
                .Run({"--room=0x00", "--index=0", "--item=0x12",
                      "--expect-item=0x33", "--write", "--format=json"},
                     &fixture.rom, &output)
                .code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(fixture.rom.vector(), image);

  output.clear();
  const absl::Status dry =
      handler.Run({"--room=0x00", "--index=0", "--item=0x12",
                   "--expect-item=0x24", "--format=json"},
                  &fixture.rom, &output);
  ASSERT_TRUE(dry.ok()) << dry << output;
  EXPECT_EQ(fixture.rom.vector(), image);

  output.clear();
  const absl::Status written =
      handler.Run({"--room=0x00", "--index=0", "--item=0x12",
                   "--expect-item=0x24", "--write", "--format=json"},
                  &fixture.rom, &output);
  ASSERT_TRUE(written.ok()) << written << output;
  EXPECT_EQ(ChangedPcs(image, fixture.rom.vector()),
            std::vector<int>{kChestTableDataPc + 2});
  EXPECT_EQ(fixture.rom.vector()[kChestTableDataPc + 2], 0x12);
  EXPECT_EQ(ReadFile(fixture.cleanup.rom_path), fixture.rom.vector());
  const auto reopened = zelda3::LoadRoomFromRom(&fixture.rom, 0);
  ASSERT_EQ(reopened.GetChests().size(), 1u);
  EXPECT_EQ(reopened.GetChests()[0].id, 0x12);

  EXPECT_EQ(
      handler
          .Run({"--room=0x00", "--index=1", "--item=0x12", "--format=json"},
               &fixture.rom, &output)
          .code(),
      absl::StatusCode::kOutOfRange);
}

TEST(DungeonNativeChestTest, PruneDropsRecordsNoChestCanOpen) {
  const zelda3::RoomObject chest(0xF99, 4, 4, 0, 0);
  // Room 0 has one chest object but two records; room 1 has no chest object.
  NativeChestRom fixture(NativeRoomWithChestsImage(
      {chest}, {{0x0000, 0x24}, {0x0001, 0x30}, {0x0000, 0x25}}));
  const auto image = fixture.rom.vector();

  handlers::DungeonPruneChestRowsCommandHandler handler;
  std::string output;
  EXPECT_EQ(handler.Run({"--format=json"}, &fixture.rom, &output).code(),
            absl::StatusCode::kInvalidArgument);

  output.clear();
  const absl::Status dry =
      handler.Run({"--all", "--format=json"}, &fixture.rom, &output);
  ASSERT_TRUE(dry.ok()) << dry << output;
  auto json = nlohmann::json::parse(output).at("Prune Chest Rows");
  EXPECT_EQ(json.at("rooms_changed"), 2);
  EXPECT_EQ(json.at("records_pruned"), 2);
  EXPECT_EQ(fixture.rom.vector(), image);

  // The doctor reports both rooms before the prune.
  {
    yaze::cli::DungeonDoctorCommandHandler doctor;
    std::string report;
    ASSERT_TRUE(
        doctor.Run({"--room=0", "--format=json"}, &fixture.rom, &report).ok())
        << report;
    EXPECT_THAT(report, HasSubstr("chest_orphan_rows"));
  }

  output.clear();
  const absl::Status written =
      handler.Run({"--all", "--write", "--format=json"}, &fixture.rom, &output);
  ASSERT_TRUE(written.ok()) << written << output;
  const auto& after = fixture.rom.vector();
  EXPECT_EQ(after[zelda3::kChestsLengthPointer], 3);
  EXPECT_EQ(after[zelda3::kChestsLengthPointer + 1], 0);
  EXPECT_EQ(after[kChestTableDataPc], 0x00);
  EXPECT_EQ(after[kChestTableDataPc + 2], 0x24);
  for (const int pc : ChangedPcs(image, after)) {
    const bool in_table =
        pc >= kChestTableDataPc &&
        pc < kChestTableDataPc + zelda3::kChestTableCapacityBytes;
    const bool in_length = pc >= zelda3::kChestsLengthPointer &&
                           pc < zelda3::kChestsLengthPointer + 2;
    EXPECT_TRUE(in_table || in_length) << absl::StrFormat("0x%06X", pc);
  }
  EXPECT_EQ(ReadFile(fixture.cleanup.rom_path), after);
  EXPECT_EQ(zelda3::LoadRoomFromRom(&fixture.rom, 1).GetChests().size(), 0u);

  yaze::cli::DungeonDoctorCommandHandler doctor;
  std::string report;
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &fixture.rom, &report).ok());
  EXPECT_THAT(report, Not(HasSubstr("chest_orphan_rows")));
}

TEST(DungeonNativeChestTest, PruneSucceedsWhenTailRowBelongsToTwoChestRoom) {
  // Room 0 has no chest objects (orphan row at index 0). Room 2 has two chest
  // records, with its second (big) chest occupying the final active row of the
  // chest table. Pruning room 0 must succeed while preserving room 2's ordinal
  // reward order and leaving room 1 untouched.
  auto rom_bytes = NativeRoomWithChestsImage(
      {}, {{0x0000, 0x11}, {0x0001, 0x22}, {0x0002, 0x41}, {0x8002, 0x42}});
  NativeChestRom fixture(std::move(rom_bytes));
  const auto image = fixture.rom.vector();

  handlers::DungeonPruneChestRowsCommandHandler handler;
  std::string output;
  const absl::Status dry =
      handler.Run({"--room=0x00", "--format=json"}, &fixture.rom, &output);
  ASSERT_TRUE(dry.ok()) << dry << output;
  auto dry_json = nlohmann::json::parse(output).at("Prune Chest Rows");
  EXPECT_EQ(dry_json.at("rooms_changed"), 1);
  EXPECT_EQ(dry_json.at("records_pruned"), 1);
  EXPECT_EQ(fixture.rom.vector(), image);

  output.clear();
  const absl::Status written = handler.Run(
      {"--room=0x00", "--write", "--format=json"}, &fixture.rom, &output);
  ASSERT_TRUE(written.ok()) << written << output;

  const auto& after = fixture.rom.vector();
  EXPECT_EQ(after[zelda3::kChestsLengthPointer], 9);
  EXPECT_EQ(after[zelda3::kChestsLengthPointer + 1], 0);
  // Room 1 stayed in slot 1 (bytes +3..+5) untouched.
  EXPECT_EQ(after[kChestTableDataPc + 3], 0x01);
  EXPECT_EQ(after[kChestTableDataPc + 4], 0x00);
  EXPECT_EQ(after[kChestTableDataPc + 5], 0x22);
  EXPECT_EQ(ReadFile(fixture.cleanup.rom_path), after);

  EXPECT_EQ(zelda3::LoadRoomFromRom(&fixture.rom, 0).GetChests().size(), 0u);
  const auto room1 = zelda3::LoadRoomFromRom(&fixture.rom, 1);
  ASSERT_EQ(room1.GetChests().size(), 1u);
  EXPECT_EQ(room1.GetChests()[0].id, 0x22);
  const auto room2 = zelda3::LoadRoomFromRom(&fixture.rom, 2);
  ASSERT_EQ(room2.GetChests().size(), 2u);
  EXPECT_EQ(room2.GetChests()[0].id, 0x41);
  EXPECT_FALSE(room2.GetChests()[0].size);
  EXPECT_EQ(room2.GetChests()[1].id, 0x42);
  EXPECT_TRUE(room2.GetChests()[1].size);
}

TEST(DungeonLegacyChestTest, PruneDryRunAndWritePreservesMultiChestOrder) {
  // Mirror the tail-fill two-chest prune regression on a legacy (non-native)
  // ROM so scratch preflight and legacy in-place SaveChestTableEdits both run.
  std::vector<uint8_t> bytes(0x200000, 0x00);
  PutLong(bytes, zelda3::kRoomObjectPointer, PcToSnes(kObjectPointerTablePc));
  const std::vector<uint8_t> room0 = {kObjectHeaderByte0,
                                      kObjectHeaderByte1,
                                      0xFF,
                                      0xFF,
                                      0xFF,
                                      0xFF,
                                      0xFF,
                                      0xFF};
  const std::vector<uint8_t> empty = {0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                      0xFF, 0xF0, 0xFF, 0xFF, 0xFF};
  std::copy(room0.begin(), room0.end(), bytes.begin() + kNativeSourceStreamPc);
  std::copy(empty.begin(), empty.end(),
            bytes.begin() + kNativeObjectDataPc + 0x10);
  PutLong(bytes, kObjectPointerTablePc,
          PcToSnes(kNativeSourceStreamPc) | 0x800000);
  PutLong(bytes, zelda3::kDoorPointers,
          PcToSnes(kNativeSourceStreamPc + room0.size() - 2) | 0x800000);
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    PutLong(bytes, kObjectPointerTablePc + room_id * 3,
            PcToSnes(kNativeObjectDataPc + 0x10));
    PutLong(bytes, zelda3::kDoorPointers + room_id * 3,
            PcToSnes(kNativeObjectDataPc + 0x18));
  }
  const uint16_t pot_pointer = PcToSnes(kSyntheticPotTerminatorPc) & 0xFFFF;
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    bytes[zelda3::kRoomItemsPointers + room_id * 2] = pot_pointer & 0xFF;
    bytes[zelda3::kRoomItemsPointers + room_id * 2 + 1] = pot_pointer >> 8;
  }
  bytes[kSyntheticPotTerminatorPc] = 0xFF;
  bytes[kSyntheticPotTerminatorPc + 1] = 0xFF;

  const std::vector<std::pair<uint16_t, uint8_t>> rows = {
      {0x0000, 0x11}, {0x0001, 0x22}, {0x0002, 0x41}, {0x8002, 0x42}};
  PutLong(bytes, zelda3::kChestsDataPointer1, PcToSnes(kChestTableDataPc));
  const int length =
      static_cast<int>(rows.size()) * zelda3::kChestTableRecordSize;
  bytes[zelda3::kChestsLengthPointer] = length & 0xFF;
  bytes[zelda3::kChestsLengthPointer + 1] = (length >> 8) & 0xFF;
  for (size_t i = 0; i < rows.size(); ++i) {
    const int record = kChestTableDataPc + static_cast<int>(i) * 3;
    bytes[record] = rows[i].first & 0xFF;
    bytes[record + 1] = rows[i].first >> 8;
    bytes[record + 2] = rows[i].second;
  }

  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  ASSERT_FALSE(handlers::IsNativeDungeonLayout(rom));
  rom.set_filename(cleanup.rom_path.string());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_dirty(false);
  const auto baseline = rom.vector();

  handlers::DungeonPruneChestRowsCommandHandler handler;
  std::string output;
  const absl::Status dry =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);
  ASSERT_TRUE(dry.ok()) << dry << output;
  auto dry_json = nlohmann::json::parse(output).at("Prune Chest Rows");
  EXPECT_EQ(dry_json.at("layout"), "legacy");
  EXPECT_EQ(dry_json.at("preflight_status"), "passed");
  EXPECT_EQ(dry_json.at("records_pruned"), 1);
  EXPECT_EQ(rom.vector(), baseline);

  output.clear();
  const absl::Status written =
      handler.Run({"--room=0x00", "--write", "--format=json"}, &rom, &output);
  ASSERT_TRUE(written.ok()) << written << output;
  auto write_json = nlohmann::json::parse(output).at("Prune Chest Rows");
  EXPECT_EQ(write_json.at("layout"), "legacy");
  EXPECT_EQ(write_json.at("preflight_status"), "passed");

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  const auto& after = reopened.vector();
  EXPECT_EQ(after[zelda3::kChestsLengthPointer], 9);
  EXPECT_EQ(after[zelda3::kChestsLengthPointer + 1], 0);
  EXPECT_EQ(after[kChestTableDataPc + 3], 0x01);
  EXPECT_EQ(after[kChestTableDataPc + 4], 0x00);
  EXPECT_EQ(after[kChestTableDataPc + 5], 0x22);
  EXPECT_EQ(zelda3::LoadRoomFromRom(&reopened, 0).GetChests().size(), 0u);
  const auto room1 = zelda3::LoadRoomFromRom(&reopened, 1);
  ASSERT_EQ(room1.GetChests().size(), 1u);
  EXPECT_EQ(room1.GetChests()[0].id, 0x22);
  const auto room2 = zelda3::LoadRoomFromRom(&reopened, 2);
  ASSERT_EQ(room2.GetChests().size(), 2u);
  EXPECT_EQ(room2.GetChests()[0].id, 0x41);
  EXPECT_FALSE(room2.GetChests()[0].size);
  EXPECT_EQ(room2.GetChests()[1].id, 0x42);
  EXPECT_TRUE(room2.GetChests()[1].size);
}

TEST(DungeonNativeChestTest, RemoveChestObjectDropsOnlyItsRecord) {
  const zelda3::RoomObject chest_a(0xF99, 4, 4, 0, 0);
  const zelda3::RoomObject chest_b(0xF99, 10, 4, 0, 0);
  NativeChestRom fixture(NativeRoomWithChestsImage(
      {chest_a, chest_b}, {{0x0000, 0x24}, {0x0000, 0x25}}));

  const auto room = zelda3::LoadRoomFromRom(&fixture.rom, 0);
  ASSERT_EQ(room.GetTileObjects().size(), 2u);
  const auto& target = room.GetTileObjects()[0];
  // The fixture stream has no measured capacity, so the rewrite relocates
  // into manifest-owned space.
  const std::filesystem::path manifest_path =
      fixture.cleanup.rom_path.string() + ".manifest.json";
  ScopedFileCleanup manifest_cleanup(manifest_path);
  WriteNativeObjectManifest(manifest_path, kNativeObjectAllocationPc,
                            kNativeObjectDataEndPc);
  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const absl::Status written = handler.Run(
      {"--room=0x00", "--index=0", "--manifest=" + manifest_path.string(),
       absl::StrFormat("--alloc-range=0x%06X-0x%06X",
                       PcToSnes(kNativeObjectAllocationPc + 0x80),
                       PcToSnes(kNativeObjectDataEndPc)),
       absl::StrFormat("--expect-id=0x%03X", target.id_),
       absl::StrFormat("--expect-x=%d", target.x()),
       absl::StrFormat("--expect-y=%d", target.y()),
       absl::StrFormat("--expect-size=%d", target.size_),
       absl::StrFormat("--expect-layer=%d", target.GetLayerValue()), "--write",
       "--format=json"},
      &fixture.rom, &output);
  ASSERT_TRUE(written.ok()) << written << output;
  const auto reopened = zelda3::LoadRoomFromRom(&fixture.rom, 0);
  ASSERT_EQ(reopened.GetTileObjects().size(), 1u);
  EXPECT_EQ(reopened.GetTileObjects()[0].x(), 10);
  ASSERT_EQ(reopened.GetChests().size(), 1u);
  EXPECT_EQ(reopened.GetChests()[0].id, 0x25);
  EXPECT_EQ(ReadFile(fixture.cleanup.rom_path), fixture.rom.vector());
}

TEST(DungeonNativeObjectRouteTest, ImportRefusesBigKeyLockEventSlotChange) {
  const zelda3::RoomObject small_a(0xF99, 4, 4, 0, 0);
  const zelda3::RoomObject small_b(0xF99, 10, 4, 0, 0);
  const zelda3::RoomObject lock(0xF98, 16, 4, 0, 0);
  Rom rom;
  ASSERT_TRUE(
      rom.LoadFromData(NativeRoomWithObjectsImage({small_a, small_b})).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  const std::filesystem::path source_path =
      cleanup.rom_path.string() + ".source.sfc";
  ScopedFileCleanup source_cleanup(source_path);
  const std::filesystem::path manifest_path =
      cleanup.rom_path.string() + ".manifest.json";
  ScopedFileCleanup manifest_cleanup(manifest_path);
  WriteNativeObjectManifest(manifest_path, kNativeObjectAllocationPc,
                            kNativeObjectDataEndPc);
  const std::vector<std::string> args = {
      "--source-rom=" + source_path.string(),
      "--manifest=" + manifest_path.string(),
      absl::StrFormat("--alloc-range=0x%06X-0x%06X",
                      PcToSnes(kNativeObjectAllocationPc + 0x80),
                      PcToSnes(kNativeObjectDataEndPc))};

  // The chests keep their order, but a lock before them takes event slot 0,
  // so each chest-table row would pair with the next slot.
  test::native_overworld::WriteBytes(
      source_path, NativeRoomWithObjectsImage({lock, small_a, small_b}));
  nlohmann::json out;
  const absl::Status status = RunNativeImport(&rom, args, &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition)
      << status << out.dump();
  EXPECT_THAT(out.value("preflight_error", ""), HasSubstr("big-key lock"));
  ASSERT_TRUE(out.contains("source_event_slot_objects")) << out.dump();
  ASSERT_TRUE(out.contains("target_event_slot_objects")) << out.dump();
  EXPECT_EQ(out.at("source_event_slot_objects").size(), 3u);
  EXPECT_EQ(out.at("target_event_slot_objects").size(), 2u);
  EXPECT_EQ(out.at("source_event_slot_objects").at(0).at("id"), "0xF98");
  EXPECT_EQ(out.at("source_event_slot_objects").at(0).at("kind"),
            "big_key_lock");
  EXPECT_EQ(out.at("source_event_slot_objects").at(0).at("tile8_x"), 16);
  EXPECT_EQ(out.at("source_event_slot_objects").at(0).at("order"), 0);
  EXPECT_EQ(out.at("target_event_slot_objects").at(0).at("kind"), "chest");
  EXPECT_THAT(out.value("event_slot_guidance", ""),
              HasSubstr("dungeon-place-object"));
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonNativeObjectRouteTest, ReopenCheckRefusesWrongDoorPointer) {
  // Room 0's door list starts 17 bytes into the source stream.
  auto image = NativeObjectSourceImage();
  const int door_list_pc = kNativeSourceStreamPc + 17;
  PutLong(image, zelda3::kDoorPointers, PcToSnes(door_list_pc) | 0x800000);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(image).ok());
  const zelda3::Room expected = zelda3::LoadRoomFromRom(&rom, 0);
  ASSERT_EQ(expected.GetDoors().size(), 1u);
  const absl::Status good =
      handlers::CheckReopenedRoomObjects(image, 0, expected);
  EXPECT_TRUE(good.ok()) << good;

  // Off by one door entry, and still at the previous stream.
  for (const int wrong_pc : {door_list_pc - 2, kNativeObjectDataPc + 6}) {
    auto wrong = image;
    PutLong(wrong, zelda3::kDoorPointers, PcToSnes(wrong_pc) | 0x800000);
    const absl::Status status =
        handlers::CheckReopenedRoomObjects(wrong, 0, expected);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition)
        << absl::StrFormat("0x%06X: ", wrong_pc) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr("Door pointer"));
  }
}

TEST(DungeonNativeObjectRouteTest, ImportKeepsDoorSlotMirrorBit) {
  // Object slot in the $80 mirror, door slot not: a move keeps each as found.
  auto image = NativeObjectRouteImage();
  PutLong(image, zelda3::kDoorPointers, PcToSnes(kNativeObjectDataPc + 6));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(image).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);

  const std::filesystem::path source_path =
      cleanup.rom_path.string() + ".source.sfc";
  ScopedFileCleanup source_cleanup(source_path);
  test::native_overworld::WriteBytes(source_path, NativeObjectSourceImage());
  const std::filesystem::path manifest_path =
      cleanup.rom_path.string() + ".manifest.json";
  ScopedFileCleanup manifest_cleanup(manifest_path);
  WriteNativeObjectManifest(manifest_path, kNativeObjectAllocationPc,
                            kNativeObjectDataEndPc);
  const int stream_pc = kNativeObjectAllocationPc + 0x80;

  nlohmann::json out;
  const absl::Status written = RunNativeImport(
      &rom,
      {"--source-rom=" + source_path.string(),
       "--manifest=" + manifest_path.string(),
       absl::StrFormat("--alloc-range=0x%06X-0x%06X", PcToSnes(stream_pc),
                       PcToSnes(kNativeObjectDataEndPc)),
       "--write"},
      &out);
  ASSERT_TRUE(written.ok()) << written << out.dump();
  EXPECT_EQ(ReadImageLong(rom.vector(), kObjectPointerTablePc),
            PcToSnes(stream_pc) | 0x800000);
  EXPECT_EQ(ReadImageLong(rom.vector(), zelda3::kDoorPointers),
            PcToSnes(stream_pc + 17));
}

TEST(DungeonNativeObjectRouteTest, DryRunRefusesUnplannedChangedByte) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  const auto baseline = rom.vector();
  auto candidate = baseline;
  const uint32_t planned = kNativeObjectAllocationPc + 0x80;
  candidate[planned] ^= 0xFF;
  candidate[planned + 0x10] ^= 0xFF;
  resources::OutputFormatter formatter(
      resources::OutputFormatter::Format::kJson);
  bool checked = false;
  const absl::Status status = handlers::CommitNativeDungeonCandidate(
      &rom, baseline, candidate, {{planned, planned + 8}}, nullptr,
      /*do_write=*/false, formatter, [&checked](const std::vector<uint8_t>&) {
        checked = true;
        return absl::OkStatus();
      });
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("unplanned byte"));
  EXPECT_FALSE(checked);
  EXPECT_EQ(rom.vector(), baseline);
}

TEST(DungeonNativeObjectRouteTest, RefusesAllocationOverNativeStorage) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  const std::filesystem::path source_path =
      cleanup.rom_path.string() + ".source.sfc";
  ScopedFileCleanup source_cleanup(source_path);
  test::native_overworld::WriteBytes(source_path, NativeObjectSourceImage());
  // A wrong manifest that lets the allocator use the native descriptor.
  const std::filesystem::path manifest_path =
      cleanup.rom_path.string() + ".manifest.json";
  ScopedFileCleanup manifest_cleanup(manifest_path);
  WriteNativeObjectManifest(manifest_path, kNativeDescriptorPc,
                            kNativeDescriptorPc + 0x400);

  nlohmann::json out;
  const absl::Status status =
      RunNativeImport(&rom,
                      {"--source-rom=" + source_path.string(),
                       "--manifest=" + manifest_path.string(), "--write"},
                      &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_EQ(out.at("planned_data_pc"),
            absl::StrFormat("0x%06X", kNativeDescriptorPc));
  EXPECT_EQ(out.at("preflight_status"), "failed");
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest, SetRoomPropertyExplicitDryRunPreservesRom) {
  for (const bool native : {false, true}) {
    SCOPED_TRACE(native ? "native layout" : "legacy layout");
    Rom rom;
    if (native) {
      ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
    } else {
      InitializeRoomHeaderRom(&rom);
    }
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    rom.set_filename(cleanup.rom_path.string());
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_dirty(true);
    const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
    const std::array<std::pair<const char*, const char*>, 2> cases = {
        {{"tag1", "--dry-run"}, {"floor1", "--dry-run=true"}}};
    for (const auto& [property, preview_flag] : cases) {
      SCOPED_TRACE(property);
      handlers::DungeonSetRoomPropertyCommandHandler handler;
      std::string output;
      const auto status =
          handler.Run({"--room=0x00", std::string("--property=") + property,
                       "--value=2", preview_flag, "--format=json"},
                      &rom, &output);
      ASSERT_TRUE(status.ok()) << status << output;
      const auto report = ExpectRomFailedClosed(output, rom, baseline);
      const auto& result = report.at("Dungeon Room Property Set");
      EXPECT_EQ(result.at("mode"), "dry-run");
      EXPECT_EQ(result.at("preflight_status"), "passed");
      EXPECT_EQ(result.at("save_status"), "dry-run-skipped");
    }
  }
}

TEST(DungeonNativeObjectRouteTest, SpritesetPlansOnlySelectorWithOwnedMessage) {
  auto image = NativeObjectRouteImage();
  image[zelda3::kMessagesIdDungeon] = kRoomMessageSentinel & 0xFF;
  image[zelda3::kMessagesIdDungeon + 1] = kRoomMessageSentinel >> 8;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(image).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  ScopedFileCleanup manifest(cleanup.rom_path.string() + ".manifest.json");
  WriteOwnershipOnlyManifest(manifest.file_path, zelda3::kMessagesIdDungeon, 2);

  // Other room properties still use the complete header save footprint.
  {
    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const auto status = handler.Run(
        {"--room=0x00", "--property=tag1", "--value=0x32",
         "--manifest=" + manifest.file_path.string(), "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsPermissionDenied(status)) << status << output;
    ExpectRomFailedClosed(output, rom, baseline);
  }

  for (const bool preview : {true, false}) {
    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    std::vector<std::string> args = {
        "--room=0x00", "--property=spriteset", "--value=0x39",
        "--manifest=" + manifest.file_path.string(), "--format=json"};
    if (preview)
      args.push_back("--dry-run");
    const auto status = handler.Run(args, &rom, &output);
    ASSERT_TRUE(status.ok()) << status << output;
    const auto report =
        nlohmann::json::parse(output).at("Dungeon Room Property Set");
    EXPECT_EQ(report.at("changed_bytes"), 1);
    const auto& ranges = report.at("write_ranges");
    ASSERT_EQ(ranges.size(), 1u);
    EXPECT_EQ(ranges.at(0).at("begin"), "0x021003");
    EXPECT_EQ(ranges.at(0).at("end"), "0x021004");
    if (preview) {
      ExpectRomFailedClosed(output, rom, baseline);
    } else {
      EXPECT_EQ(report.at("verified_reload"), true);
      auto expected = baseline.bytes;
      expected[kRoomHeaderDataPc + 3] = 0x39;
      EXPECT_EQ(rom.vector(), expected);
      EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
    }
  }
}

TEST(DungeonNativeObjectRouteTest, SpritesetRefusesOwnedSelectorEvenOnNoOp) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  ScopedFileCleanup manifest(cleanup.rom_path.string() + ".manifest.json");
  WriteOwnershipOnlyManifest(manifest.file_path, kRoomHeaderDataPc + 3);
  for (const bool preview : {true, false}) {
    for (const std::string value : {"0x39", "0x33"}) {
      handlers::DungeonSetRoomPropertyCommandHandler handler;
      std::string output;
      std::vector<std::string> args = {
          "--room=0x00", "--property=spriteset", "--value=" + value,
          "--manifest=" + manifest.file_path.string(), "--format=json"};
      if (preview)
        args.push_back("--dry-run");
      const auto status = handler.Run(args, &rom, &output);
      EXPECT_TRUE(absl::IsPermissionDenied(status)) << status << output;
      ExpectRomFailedClosed(output, rom, baseline);
    }
  }
}

TEST(DungeonNativeObjectRouteTest, SpritesetRejectsMalformedHeaderAndOverflow) {
  for (const bool malformed : {true, false}) {
    auto image = NativeObjectRouteImage();
    if (malformed) {
      image[kRoomHeaderPointerTablePc] = 0;
      image[kRoomHeaderPointerTablePc + 1] = 0;
    }
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(image).ok());
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    WriteRomFile(rom, cleanup.rom_path);
    const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const auto status = handler.Run(
        {"--room=0x00", "--property=spriteset",
         malformed ? "--value=0x39" : "--value=0x139", "--format=json"},
        &rom, &output);
    EXPECT_EQ(status.code(), malformed ? absl::StatusCode::kFailedPrecondition
                                       : absl::StatusCode::kInvalidArgument)
        << status << output;
    ExpectRomFailedClosed(output, rom, baseline);
  }
}

TEST(DungeonNativeObjectRouteTest, RoomPropertyChangesOneHeaderByte) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto before = rom.vector();

  const auto set_tag1 = [&rom](const std::string& value) {
    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--property=tag1", "--value=" + value, "--format=json"},
        &rom, &output);
    EXPECT_TRUE(status.ok()) << status << output;
    return nlohmann::json::parse(output).at("Dungeon Room Property Set");
  };
  const auto out = set_tag1("0x32");
  EXPECT_EQ(out.at("layout"), "native");
  EXPECT_EQ(out.at("verified_reload"), true);
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (pc == static_cast<size_t>(kRoomHeaderDataPc + 5)) {
      EXPECT_EQ(rom.vector()[pc], 0x32);
    } else {
      EXPECT_EQ(rom.vector()[pc], before[pc]) << absl::StrFormat("0x%06X", pc);
    }
  }
  EXPECT_EQ(ReadFile(cleanup.rom_path), rom.vector());
  set_tag1(absl::StrFormat("0x%02X", kRoomHeaderSentinel[5]));
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonNativeObjectRouteTest, RoomStairPropertiesChangeOneHeaderByte) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto before = rom.vector();

  const auto set_prop = [&rom](const std::string& property,
                               const std::string& value) {
    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x00", "--property=" + property,
                     "--value=" + value, "--format=json"},
                    &rom, &output);
    return std::make_pair(status, output);
  };

  // Header bytes 10-13 are the stair1..stair4 destination rooms; accept the
  // short names, dungeon-room-header names (stairN_room), and
  // dungeon-room-diff names (staircaseN / staircaseN_room).
  for (int slot = 0; slot < 4; ++slot) {
    for (const char* prefix : {"stair", "staircase"}) {
      for (const char* suffix : {"", "_room"}) {
        const std::string property =
            absl::StrFormat("%s%d%s", prefix, slot + 1, suffix);
        SCOPED_TRACE(property);
        const size_t field_pc =
            static_cast<size_t>(kRoomHeaderDataPc + 10 + slot);
        const uint8_t original = kRoomHeaderSentinel[10 + slot];
        const uint8_t edited = static_cast<uint8_t>(original ^ 0x5A);
        auto [status, output] =
            set_prop(property, absl::StrFormat("0x%02X", edited));
        ASSERT_TRUE(status.ok()) << status << output;
        const auto out =
            nlohmann::json::parse(output).at("Dungeon Room Property Set");
        EXPECT_EQ(out.at("layout"), "native");
        EXPECT_EQ(out.at("verified_reload"), true);
        EXPECT_EQ(out.at("changed_bytes"), 1);
        for (size_t pc = 0; pc < before.size(); ++pc) {
          if (pc == field_pc) {
            EXPECT_EQ(rom.vector()[pc], edited);
          } else {
            EXPECT_EQ(rom.vector()[pc], before[pc])
                << absl::StrFormat("0x%06X", pc);
          }
        }
        EXPECT_EQ(ReadFile(cleanup.rom_path), rom.vector());
        EXPECT_EQ(zelda3::LoadRoomFromRom(&rom, 0).staircase_room(slot),
                  edited);

        auto [restore_status, restore_output] =
            set_prop(property, absl::StrFormat("0x%02X", original));
        ASSERT_TRUE(restore_status.ok()) << restore_status << restore_output;
        EXPECT_EQ(rom.vector(), before);
      }
    }
  }

  auto [bad_status, bad_output] = set_prop("stair2", "0x100");
  EXPECT_EQ(bad_status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(rom.vector(), before);

  auto [bad_long_status, bad_long_output] =
      set_prop("staircase1_room", "0x100");
  EXPECT_EQ(bad_long_status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(rom.vector(), before);

  auto [unknown_status, unknown_output] = set_prop("staircase5_room", "0x5E");
  EXPECT_EQ(unknown_status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_THAT(std::string(unknown_status.message()),
              HasSubstr("staircase1_room..staircase4_room"));
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonNativeObjectRouteTest, RoomDarkPropertyFlipsOnlyHeaderBit0) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto before = rom.vector();
  ASSERT_EQ(kRoomHeaderSentinel[0] & 0x01, 0x01);  // sentinel room is dark

  const auto set_dark = [&rom](const std::string& value) {
    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--property=dark", "--value=" + value, "--format=json"},
        &rom, &output);
    return std::make_pair(status, output);
  };

  auto [lit_status, lit_output] = set_dark("0");
  ASSERT_TRUE(lit_status.ok()) << lit_status << lit_output;
  EXPECT_EQ(nlohmann::json::parse(lit_output)
                .at("Dungeon Room Property Set")
                .at("verified_reload"),
            true);
  const size_t byte0_pc = static_cast<size_t>(kRoomHeaderDataPc);
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (pc == byte0_pc) {
      EXPECT_EQ(rom.vector()[pc], kRoomHeaderSentinel[0] & 0xFE);
    } else {
      EXPECT_EQ(rom.vector()[pc], before[pc]) << absl::StrFormat("0x%06X", pc);
    }
  }
  EXPECT_EQ(ReadFile(cleanup.rom_path), rom.vector());

  auto [dark_status, dark_output] = set_dark("1");
  ASSERT_TRUE(dark_status.ok()) << dark_status << dark_output;
  EXPECT_EQ(rom.vector(), before);

  const auto lit_again = rom.vector();
  auto [bad_status, bad_output] = set_dark("2");
  EXPECT_EQ(bad_status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(rom.vector(), lit_again);
}

TEST(DungeonNativeObjectRouteTest, RoomFloorEditChecksDoorPointer) {
  const auto set_floor1 = [](Rom* rom, nlohmann::json* out) {
    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--property=floor1", "--value=0x3", "--format=json"},
        rom, &output);
    *out = nlohmann::json::parse(output, nullptr, false)
               .value("Dungeon Room Property Set", nlohmann::json());
    return status;
  };

  // Control: the floor nibble shares the object stream header and reopens.
  {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    WriteRomFile(rom, cleanup.rom_path);
    nlohmann::json out;
    const absl::Status status = set_floor1(&rom, &out);
    ASSERT_TRUE(status.ok()) << status << out.dump();
    EXPECT_EQ(out.at("changed_bytes"), 1);
    EXPECT_EQ(out.at("verified_reload"), true);
  }

  // Room 0's door slot points two bytes short of its door list.
  auto image = NativeObjectRouteImage();
  PutLong(image, zelda3::kDoorPointers,
          PcToSnes(kNativeObjectDataPc + 4) | 0x800000);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(image).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  nlohmann::json out;
  const absl::Status status = set_floor1(&rom, &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition)
      << status << out.dump();
  EXPECT_THAT(std::string(status.message()), HasSubstr("Door pointer"));
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

// A legacy image with room 0's doorless stream at stream_pc.
std::vector<uint8_t> LegacyRoomZeroImage(const std::vector<uint8_t>& stream,
                                         int stream_pc) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  std::vector<uint8_t> bytes = rom.vector();
  std::copy(stream.begin(), stream.end(), bytes.begin() + stream_pc);
  PutLong(bytes, kObjectPointerTablePc, PcToSnes(stream_pc));
  PutLong(bytes, zelda3::kDoorPointers,
          PcToSnes(stream_pc + stream.size() - 2));
  return bytes;
}

TEST(DungeonLegacyObjectImportTest, ReopenCheckRunsBeforeTheWrite) {
  const std::vector<uint8_t> doorless = {kObjectHeaderByte0,
                                         kObjectHeaderByte1,
                                         0xFF,
                                         0xFF,
                                         0xFF,
                                         0xFF,
                                         0xFF,
                                         0xFF};
  // Room 0's stream ends where the door pointer table begins, and room 1's
  // stream follows the table. The legacy writer sizes in-place capacity by
  // the next room stream, so a longer stream fits and runs over the table.
  auto image = LegacyRoomZeroImage(doorless, zelda3::kDoorPointers - 8);
  const int room1_pc = zelda3::kDoorPointers + 0x400;
  const std::vector<uint8_t> empty = {0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                      0xFF, 0xF0, 0xFF, 0xFF, 0xFF};
  std::copy(empty.begin(), empty.end(), image.begin() + room1_pc);
  PutLong(image, kObjectPointerTablePc + 3, PcToSnes(room1_pc));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(image).ok());
  ASSERT_FALSE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  const std::filesystem::path source_path =
      cleanup.rom_path.string() + ".source.sfc";
  ScopedFileCleanup source_cleanup(source_path);
  std::vector<uint8_t> longer = {kObjectHeaderByte0, kObjectHeaderByte1};
  const auto wall = zelda3::RoomObject(0x031, 1, 2, 6, 0).EncodeObjectToBytes();
  longer.insert(longer.end(), {wall.b1, wall.b2, wall.b3});
  longer.insert(longer.end(), {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
  test::native_overworld::WriteBytes(
      source_path, LegacyRoomZeroImage(longer, kObjectDataPc));

  nlohmann::json out;
  const absl::Status status = RunNativeImport(
      &rom, {"--source-rom=" + source_path.string(), "--write"}, &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition)
      << status << out.dump();
  EXPECT_THAT(std::string(status.message()), HasSubstr("save/reopen"));
  EXPECT_EQ(out.value("preflight_status", ""), "passed");
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST_F(DungeonPlaceSpriteStorageTest, SharedAliasDetachesOnlySelectedRoom) {
  SetRoomSpritePointer(&rom_, kPlacementSpriteTablePc, kPlacementNeighborRoomId,
                       kPlacementSpriteDataPc);
  PersistFixture();
  const auto before = rom_.vector();
  auto args = Args();
  args.push_back("--write");
  std::string output;
  ASSERT_TRUE(handler_.Run(args, &rom_, &output).ok()) << output;
  ExpectRelocationPlan(nlohmann::json::parse(output).at("Place Sprite"));
  EXPECT_EQ(rom_.vector(), ExpectedRelocation(before));
  EXPECT_EQ(ReadFile(cleanup_.rom_path), ExpectedRelocation(before));

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup_.rom_path.string()).ok());
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kPlacementSpriteTablePc,
                                    kPlacementNeighborRoomId),
            kPlacementSpriteDataPc);
  auto neighbor =
      zelda3::LoadRoomHeaderFromRom(&reopened, kPlacementNeighborRoomId);
  neighbor.LoadSprites();
  ASSERT_EQ(neighbor.GetSprites().size(), 2u);
  EXPECT_EQ(neighbor.GetSprites()[0].id(), 0x10);
  EXPECT_EQ(neighbor.GetSprites()[1].id(), 0x11);
  EXPECT_EQ(reopened.data()[kPlacementSpriteDataPc], 1);
}

TEST_F(DungeonPlaceSpriteStorageTest,
       InPlacePreservesSortModeAndValidOverlord) {
  WriteSpriteStream(&rom_, kPlacementSpriteDataPc, 1, {0xFF});
  PersistFixture();
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  // The upper valid overlord ID is meaningful even though subtype 7 would
  // corrupt an ordinary A3 cart into an overlord record.
  auto args = Args(0x1A, 7, 20, 7);
  std::string output;
  ASSERT_TRUE(handler_.Run(args, &rom_, &output).ok()) << output;
  const auto preview = nlohmann::json::parse(output).at("Place Sprite");
  EXPECT_EQ(preview.at("preflight_status"), "passed");
  EXPECT_EQ(preview.at("storage_strategy"), "in_place");
  EXPECT_EQ(preview.at("source_data_pc"), "0x048400");
  EXPECT_EQ(preview.at("planned_data_pc"), "0x048400");
  const nlohmann::json ranges = {{{"begin", "0x048401"}, {"end", "0x048405"}}};
  EXPECT_EQ(preview.at("write_ranges"), ranges);
  ExpectUnchanged(baseline);

  args.push_back("--write");
  ASSERT_TRUE(handler_.Run(args, &rom_, &output).ok()) << output;
  auto expected = baseline.bytes;
  expected[kPlacementSpriteDataPc + 1] = 0x14;
  expected[kPlacementSpriteDataPc + 2] = 0xE7;
  expected[kPlacementSpriteDataPc + 3] = 0x1A;
  expected[kPlacementSpriteDataPc + 4] = 0xFF;
  EXPECT_EQ(rom_.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup_.rom_path), expected);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup_.rom_path.string()).ok());
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kPlacementSpriteTablePc,
                                    kPlacementRoomId),
            kPlacementSpriteDataPc);
  EXPECT_EQ(reopened.data()[kPlacementSpriteDataPc], 1);
  auto room = zelda3::LoadRoomHeaderFromRom(&reopened, kPlacementRoomId);
  room.LoadSprites();
  ASSERT_EQ(room.GetSprites().size(), 1u);
  EXPECT_EQ(room.GetSprites().front().id(), 0x1A);
  EXPECT_EQ(room.GetSprites().front().subtype(), 7);
  EXPECT_TRUE(room.GetSprites().front().IsOverlord());
}

TEST_F(DungeonPlaceSpriteStorageTest,
       ExhaustedOrProtectedStorageRejectsBothModesWithoutMutation) {
  struct StorageCase {
    const char* name;
    int allocation_size;
    int protected_pc;
    absl::StatusCode code;
  };
  const std::array<StorageCase, 3> cases = {{
      {"exhausted", 10, -1, absl::StatusCode::kResourceExhausted},
      {"protected payload", 0x40, kPlacementSpriteAllocationPc,
       absl::StatusCode::kPermissionDenied},
      {"protected pointer", 0x40,
       kPlacementSpriteTablePc + kPlacementRoomId * 2,
       absl::StatusCode::kPermissionDenied},
  }};
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.name);
    WriteManifest(test_case.allocation_size, test_case.protected_pc);
    absl::Status preview_status;
    for (const bool write : {false, true}) {
      auto args = Args();
      if (write)
        args.push_back("--write");
      std::string output;
      const auto status = handler_.Run(args, &rom_, &output);
      EXPECT_EQ(status.code(), test_case.code) << status;
      const auto result = ExpectRomFailedClosed(output, rom_, baseline);
      ASSERT_TRUE(result.contains("Place Sprite")) << output;
      const auto& placement = result.at("Place Sprite");
      EXPECT_EQ(placement.at("preflight_status"), "failed");
      EXPECT_FALSE(placement.contains("write_status"));
      if (write) {
        EXPECT_EQ(status.code(), preview_status.code());
        EXPECT_EQ(status.message(), preview_status.message());
      } else {
        preview_status = status;
      }
    }
  }
}

TEST_F(DungeonPlaceSpriteStorageTest,
       MissingMalformedOrNoSpriteManifestRejectsBothModes) {
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  for (const std::string manifest_case :
       {"missing", "malformed", "no sprites"}) {
    SCOPED_TRACE(manifest_case);
    if (manifest_case == "missing") {
      std::error_code error;
      ASSERT_TRUE(std::filesystem::remove(manifest_cleanup_.file_path, error));
      ASSERT_FALSE(error);
    } else {
      std::ofstream manifest(manifest_cleanup_.file_path, std::ios::trunc);
      ASSERT_TRUE(manifest.is_open());
      manifest << (manifest_case == "malformed" ? "{"
                                                : "{\"manifest_version\":3}");
      ASSERT_TRUE(manifest.good());
    }
    absl::Status preview_status;
    for (const bool write : {false, true}) {
      auto args = Args();
      if (write)
        args.push_back("--write");
      std::string output;
      const auto status = handler_.Run(args, &rom_, &output);
      EXPECT_FALSE(status.ok());
      // These validations precede BeginObject, so no JSON shape is promised.
      ExpectUnchanged(baseline);
      if (write) {
        EXPECT_EQ(status.code(), preview_status.code());
        EXPECT_EQ(status.message(), preview_status.message());
      } else {
        preview_status = status;
      }
      if (manifest_case == "no sprites") {
        EXPECT_THAT(std::string(status.message()),
                    HasSubstr("dungeon_stream_regions.sprites"));
      }
    }
  }
}

TEST_F(DungeonPlaceSpriteStorageTest, UnsafeEncodingsRejectBothModes) {
  struct EncodingCase {
    int id;
    int x;
    int y;
    int subtype;
    int layer;
    const char* error;
  };
  const std::array<EncodingCase, 12> cases = {{
      {0xA3, 7, 20, 7, 0, "overlord"},
      {0xA3, 7, 20, 15, 0, "overlord"},
      {0xA3, 7, 20, 23, 0, "overlord"},
      {0xA3, 7, 20, 31, 0, "overlord"},
      {0x00, 7, 20, 7, 0, "overlord"},
      {0x1B, 7, 20, 7, 0, "overlord"},
      {0xA3, 7, 31, 24, 1, "0xFF"},
      {0xE4, 0, 29, 24, 1, "hidden key marker"},
      {0xE4, 0, 30, 24, 1, "hidden key marker"},
      {0xE4, 1, 30, 24, 1, "hidden key marker"},
      {0xE4, 0, 29, 25, 1, "hidden key marker"},
      {0xE4, 31, 30, 30, 1, "hidden key marker"},
  }};
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  for (const auto& test_case : cases) {
    SCOPED_TRACE(absl::StrFormat("id=%02X subtype=%d y=%d", test_case.id,
                                 test_case.subtype, test_case.y));
    for (const bool write : {false, true}) {
      auto args = Args(test_case.id, test_case.x, test_case.y,
                       test_case.subtype, test_case.layer);
      if (write)
        args.push_back("--write");
      std::string output;
      const auto status = handler_.Run(args, &rom_, &output);
      ExpectInvalidArgument(status, test_case.error);
      ExpectUnchanged(baseline);
    }
  }
}

TEST_F(DungeonPlaceSpriteStorageTest,
       DiskStagingFailureRollsBackRelocationAndCallerRom) {
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  yaze::test::ScopedRomStagingFailure staging_failure;
  auto args = Args();
  args.push_back("--write");
  std::string output;
  const auto status = handler_.Run(args, &rom_, &output);
  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Could not create temp ROM file"));
  const auto result = nlohmann::json::parse(output, nullptr, false);
  ASSERT_FALSE(result.is_discarded()) << output;
  const auto& placement = result.at("Place Sprite");
  ExpectRelocationPlan(placement);
  EXPECT_EQ(placement.at("write_status"), "success");
  EXPECT_TRUE(placement.contains("save_error"));
  ExpectUnchanged(baseline, 1);
  const auto backups = FindBackupArtifacts(cleanup_.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);
}

TEST(DungeonEditCommandsTest, MoveTorchDryRunWriteAndNotFound) {
  std::vector<uint8_t> bytes(0x200000, 0x00);
  // Write a valid 6-byte torch table for room 0x00CC:
  //   [room_id=0x00CC] [torch=(51,46,layer=0,lit=false) -> xy = 46*64+51 = 0x0BB3, raw = 0x1766] [0xFFFF]
  constexpr int kRoomId = 0xCC;
  constexpr uint16_t kTorchWordBefore = (46 * 64 + 51) << 1;  // 0x1766
  constexpr uint16_t kTorchWordAfter = (50 * 64 + 52) << 1;   // 0x1968
  bytes[zelda3::kTorchesLengthPointer] = 6;
  bytes[zelda3::kTorchesLengthPointer + 1] = 0;
  bytes[zelda3::kTorchData + 0] = kRoomId & 0xFF;
  bytes[zelda3::kTorchData + 1] = (kRoomId >> 8) & 0xFF;
  bytes[zelda3::kTorchData + 2] = kTorchWordBefore & 0xFF;
  bytes[zelda3::kTorchData + 3] = (kTorchWordBefore >> 8) & 0xFF;
  bytes[zelda3::kTorchData + 4] = 0xFF;
  bytes[zelda3::kTorchData + 5] = 0xFF;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  handlers::DungeonMoveTorchCommandHandler handler;
  const std::vector<std::string> base_args = {"--room=0xCC", "--from-x=51",
                                              "--from-y=46", "--to-x=52",
                                              "--to-y=50",   "--format=json"};

  // 1. Dry-run leaves ROM untouched on disk and in memory.
  {
    std::string output;
    ASSERT_TRUE(handler.Run(base_args, &rom, &output).ok()) << output;
    const auto json = nlohmann::json::parse(output).at("Move Torch");
    EXPECT_EQ(json.at("mode"), "dry-run");
    EXPECT_EQ(json.at("from_x"), 51);
    EXPECT_EQ(json.at("from_y"), 46);
    EXPECT_EQ(json.at("to_x"), 52);
    EXPECT_EQ(json.at("to_y"), 50);
    EXPECT_EQ(rom.vector(), baseline.bytes);
    EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  }

  // 2. Write updates only the 2 torch bytes, creates backup, and verifies reload.
  {
    auto write_args = base_args;
    write_args.push_back("--write");
    std::string output;
    ASSERT_TRUE(handler.Run(write_args, &rom, &output).ok()) << output;
    const auto json = nlohmann::json::parse(output).at("Move Torch");
    EXPECT_EQ(json.at("mode"), "write");
    EXPECT_EQ(json.at("write_status"), "success");
    EXPECT_EQ(json.at("verified_reload"), true);
    EXPECT_EQ(rom.data()[zelda3::kTorchData + 2], kTorchWordAfter & 0xFF);
    EXPECT_EQ(rom.data()[zelda3::kTorchData + 3],
              (kTorchWordAfter >> 8) & 0xFF);
    EXPECT_EQ(ReadFile(cleanup.rom_path), rom.vector());
    EXPECT_EQ(FindBackupArtifacts(cleanup.rom_path).size(), 1u);
  }

  // 3. Repeating to the occupied destination refuses (AlreadyExists), and
  //    moving from the vacated source to an empty tile refuses (NotFound).
  {
    auto dup_args = base_args;
    dup_args.push_back("--write");
    std::string output;
    const auto status = handler.Run(dup_args, &rom, &output);
    EXPECT_EQ(status.code(), absl::StatusCode::kAlreadyExists) << status;
  }
  {
    std::string output;
    const auto status =
        handler.Run({"--room=0xCC", "--from-x=51", "--from-y=46", "--to-x=53",
                     "--to-y=51", "--write", "--format=json"},
                    &rom, &output);
    EXPECT_EQ(status.code(), absl::StatusCode::kNotFound) << status;
  }
}

class DungeonPlaceTorchTest : public ::testing::Test {
 protected:
  // The table holds one torch in room 0x24, then nothing for room 0xCB.
  void Load(std::vector<uint8_t> table = {0x24, 0x00, 0x66, 0x17, 0xFF, 0xFF}) {
    std::vector<uint8_t> bytes(0x200000, 0x00);
    bytes[zelda3::kTorchesLengthPointer] = table.size() & 0xFF;
    bytes[zelda3::kTorchesLengthPointer + 1] = table.size() >> 8;
    std::copy(table.begin(), table.end(), bytes.begin() + zelda3::kTorchData);
    ASSERT_TRUE(rom_.LoadFromData(bytes).ok());
    rom_.set_filename(cleanup_.rom_path.string());
    rom_.set_dirty(false);
    WriteRomFile(rom_, cleanup_.rom_path);
  }

  absl::Status Place(int x, int y, std::vector<std::string> extra = {}) {
    std::vector<std::string> args = {
        "--room=0xCB", absl::StrFormat("--x=%d", x),
        absl::StrFormat("--y=%d", y), "--format=json"};
    args.insert(args.end(), extra.begin(), extra.end());
    output_.clear();
    return handler_.Run(args, &rom_, &output_);
  }

  std::vector<uint8_t> Table() const {
    const int length = rom_.data()[zelda3::kTorchesLengthPointer] |
                       rom_.data()[zelda3::kTorchesLengthPointer + 1] << 8;
    const auto begin = rom_.vector().begin() + zelda3::kTorchData;
    return {begin, begin + length};
  }

  Rom rom_;
  ScopedRomArtifactsCleanup cleanup_{MakeUniqueTempRomPath()};
  handlers::DungeonPlaceTorchCommandHandler handler_;
  std::string output_;
};

TEST_F(DungeonPlaceTorchTest, DryRunLeavesMemoryAndDiskUntouched) {
  Load();
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  ASSERT_TRUE(Place(44, 8).ok()) << output_;
  const auto json = nlohmann::json::parse(output_).at("Place Torch");
  EXPECT_EQ(json.at("mode"), "dry-run");
  EXPECT_EQ(json.at("room_torch_count"), 1);
  EXPECT_FALSE(json.at("write_ranges").empty());
  EXPECT_EQ(rom_.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup_.rom_path), baseline.disk_bytes);
}

TEST_F(DungeonPlaceTorchTest, WritesNewRoomSegmentAndKeepsOtherRooms) {
  Load();
  auto expected = rom_.vector();
  for (const auto& [x, y] :
       std::vector<std::pair<int, int>>{{44, 8}, {50, 8}, {38, 22}, {56, 22}}) {
    ASSERT_TRUE(Place(x, y, {"--write"}).ok()) << output_;
    const auto json = nlohmann::json::parse(output_).at("Place Torch");
    EXPECT_EQ(json.at("write_status"), "success");
    EXPECT_EQ(json.at("verified_reload"), true);
  }
  const std::vector<uint8_t> table = {0x24, 0x00, 0x66, 0x17, 0xFF, 0xFF,
                                      0xCB, 0x00, 0x58, 0x04, 0x64, 0x04,
                                      0x4C, 0x0B, 0x70, 0x0B, 0xFF, 0xFF};
  EXPECT_EQ(Table(), table);
  std::copy(table.begin(), table.end(), expected.begin() + zelda3::kTorchData);
  expected[zelda3::kTorchesLengthPointer] = table.size();
  EXPECT_EQ(rom_.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup_.rom_path), expected);
}

TEST_F(DungeonPlaceTorchTest, LitLowerLayerTorchSetsItsBits) {
  Load({});
  ASSERT_TRUE(Place(44, 8, {"--layer=1", "--lit", "--write"}).ok()) << output_;
  EXPECT_EQ(Table(),
            (std::vector<uint8_t>{0xCB, 0x00, 0x58, 0xA4, 0xFF, 0xFF}));
}

TEST_F(DungeonPlaceTorchTest, RefusesDuplicateBadArgsAndFullTables) {
  Load({0xCB, 0x00, 0x58, 0x04, 0xFF, 0xFF});
  auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  EXPECT_TRUE(absl::IsAlreadyExists(Place(44, 8, {"--write"})));
  EXPECT_TRUE(absl::IsInvalidArgument(Place(63, 8, {"--write"})));
  EXPECT_TRUE(absl::IsInvalidArgument(Place(44, -1, {"--write"})));
  EXPECT_TRUE(absl::IsInvalidArgument(Place(4, 8, {"--layer=2", "--write"})));
  EXPECT_EQ(rom_.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup_.rom_path), baseline.disk_bytes);

  // 0x120 bytes used by other rooms: no space for another segment.
  std::vector<uint8_t> full;
  for (int room = 0; room < 0x30; ++room) {
    full.insert(full.end(),
                {static_cast<uint8_t>(room), 0x00, 0x58, 0x04, 0xFF, 0xFF});
  }
  ASSERT_EQ(full.size(), 0x120u);
  Load(full);
  baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  const auto status = Place(44, 8, {"--write"});
  EXPECT_TRUE(absl::IsResourceExhausted(status)) << status;
  EXPECT_EQ(rom_.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup_.rom_path), baseline.disk_bytes);
}

TEST_F(DungeonPlaceTorchTest, RefusesTorchPastTheSixteenObjectSlots) {
  std::vector<uint8_t> table = {0xCB, 0x00};
  for (int i = 0; i < 15; ++i) {
    const uint16_t word = (4 * 64 + 2 + 2 * i) << 1;
    table.push_back(word & 0xFF);
    table.push_back(word >> 8);
  }
  table.insert(table.end(), {0xFF, 0xFF});
  Load(table);
  ASSERT_TRUE(Place(44, 8, {"--write"}).ok()) << output_;
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  const auto status = Place(50, 8, {"--write"});
  EXPECT_TRUE(absl::IsResourceExhausted(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("17 of 16"));
  EXPECT_EQ(rom_.vector(), baseline.bytes);
}

}  // namespace
}  // namespace yaze::cli
