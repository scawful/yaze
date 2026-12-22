#include "cli/handlers/game/dungeon_edit_commands.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "absl/status/status.h"
#include "cli/handlers/game/dungeon_commands.h"
#include "cli/service/command_registry.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "rom/rom.h"
#include "test_utils/expanded_entrance_fixture.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/dungeon/room_entrance.h"

namespace yaze::cli {
namespace {

using ::testing::HasSubstr;

std::vector<uint8_t> ReadFileBytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(in),
                              std::istreambuf_iterator<char>());
}

std::vector<int> ChangedPcs(const std::vector<uint8_t>& before,
                            const std::vector<uint8_t>& after) {
  std::vector<int> pcs;
  const size_t n = std::min(before.size(), after.size());
  for (size_t i = 0; i < n; ++i) {
    if (before[i] != after[i]) {
      pcs.push_back(static_cast<int>(i));
    }
  }
  return pcs;
}

class TempFileRomFixture {
 public:
  explicit TempFileRomFixture(std::vector<uint8_t> image) {
    static std::atomic<int> counter{0};
    dir_ = std::filesystem::temp_directory_path() /
           ("yaze_entrance_edit_test_" + std::to_string(counter.fetch_add(1)));
    std::filesystem::create_directories(dir_);
    rom_path_ = dir_ / "test.sfc";
    {
      std::ofstream out(rom_path_, std::ios::binary);
      out.write(reinterpret_cast<const char*>(image.data()),
                static_cast<std::streamsize>(image.size()));
    }
    Rom::LoadOptions opts;
    opts.strip_header = false;
    opts.load_resource_labels = false;
    const auto status = rom.LoadFromFile(rom_path_.string(), opts);
    EXPECT_TRUE(status.ok()) << status;
  }

  ~TempFileRomFixture() {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  const std::filesystem::path& dir() const { return dir_; }
  const std::filesystem::path& rom_path() const { return rom_path_; }

  Rom rom;

 private:
  std::filesystem::path dir_;
  std::filesystem::path rom_path_;
};

TEST(DungeonEntranceEditCommandsTest, LegacyRomDryRunWriteAndReadback) {
  std::vector<uint8_t> image(0x200000, 0x00);
  // Seed entrance 0x18 in legacy Bank $02 tables.
  constexpr int kEid = 0x18;
  image[zelda3::kEntranceRoom + kEid * 2] = 0x23;
  image[zelda3::kEntranceRoom + kEid * 2 + 1] = 0x00;
  image[zelda3::kEntranceDungeon + kEid] = 0x18;
  image[zelda3::kEntranceExit + kEid * 2] = 0x0C;
  image[zelda3::kEntranceExit + kEid * 2 + 1] = 0x1C;

  TempFileRomFixture fixture(image);
  handlers::DungeonSetEntranceCommandHandler setter;
  std::string output;

  // CAS mismatch fails without mutating ROM.
  EXPECT_EQ(setter
                .Run({"--entrance=0x18", "--dungeon-id=0x2A",
                      "--expect-dungeon-id=0xFF", "--write", "--format=json"},
                     &fixture.rom, &output)
                .code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(fixture.rom.vector(), image);

  // Dry-run succeeds, verifies readback, and leaves ROM untouched.
  output.clear();
  const auto dry = setter.Run(
      {"--entrance=0x18", "--dungeon-id=0x2A", "--exit=0x0000",
       "--expect-dungeon-id=0x18", "--expect-exit=0x1C0C", "--format=json"},
      &fixture.rom, &output);
  ASSERT_TRUE(dry.ok()) << dry << "\n" << output;
  EXPECT_EQ(fixture.rom.vector(), image);
  EXPECT_EQ(ReadFileBytes(fixture.rom_path()), image);

  const auto dry_json =
      nlohmann::json::parse(output).at("Dungeon Entrance Set");
  EXPECT_EQ(dry_json.at("entrance_id"), "0x18");
  EXPECT_EQ(dry_json.at("entrance_layout"), "legacy");
  EXPECT_FALSE(dry_json.at("legacy_synced").get<bool>());
  EXPECT_EQ(dry_json.at("mode"), "dry-run");
  EXPECT_FALSE(dry_json.at("written").get<bool>());
  EXPECT_TRUE(dry_json.at("readback_verified").get<bool>());
  EXPECT_EQ(dry_json.at("changed_bytes"), 3);
  EXPECT_EQ(dry_json.at("before").at("dungeon_id"), "0x18");
  EXPECT_EQ(dry_json.at("before").at("exit_id"), "0x1C0C");
  EXPECT_EQ(dry_json.at("after").at("dungeon_id"), "0x2A");
  EXPECT_EQ(dry_json.at("after").at("exit_id"), "0x0000");

  // --write persists exact bytes and passes disk reload readback.
  output.clear();
  const auto written =
      setter.Run({"--entrance=0x18", "--dungeon-id=0x2A", "--exit=0x0000",
                  "--expect-dungeon-id=0x18", "--expect-exit=0x1C0C", "--write",
                  "--format=json"},
                 &fixture.rom, &output);
  ASSERT_TRUE(written.ok()) << written << "\n" << output;
  const auto write_json =
      nlohmann::json::parse(output).at("Dungeon Entrance Set");
  EXPECT_EQ(write_json.at("mode"), "write");
  EXPECT_TRUE(write_json.at("written").get<bool>());
  EXPECT_TRUE(write_json.at("readback_verified").get<bool>());
  EXPECT_TRUE(write_json.at("verified_reload").get<bool>());

  const std::vector<int> expected_pcs = {
      zelda3::kEntranceDungeon + kEid,
      zelda3::kEntranceExit + kEid * 2,
      zelda3::kEntranceExit + kEid * 2 + 1,
  };
  EXPECT_EQ(ChangedPcs(image, fixture.rom.vector()), expected_pcs);
  EXPECT_EQ(ReadFileBytes(fixture.rom_path()), fixture.rom.vector());

  // Verify via dungeon-get-entrance readback.
  handlers::DungeonGetEntranceCommandHandler getter;
  std::string get_out;
  ASSERT_TRUE(
      getter.Run({"--entrance=0x18", "--format=json"}, &fixture.rom, &get_out)
          .ok());
  const auto get_json = nlohmann::json::parse(get_out);
  EXPECT_EQ(get_json.at("properties").at("dungeon_id"), "0x2A");
  EXPECT_EQ(get_json.at("exit_id"), "0x0000");

  // Out-of-range entrance ID on legacy ROM is rejected.
  output.clear();
  EXPECT_EQ(setter
                .Run({"--entrance=0x85", "--dungeon-id=0x2A", "--format=json"},
                     &fixture.rom, &output)
                .code(),
            absl::StatusCode::kOutOfRange);
}

TEST(DungeonEntranceEditCommandsTest,
     ExpandedRomSyncsBothExpandedAndLegacyTablesAndHonorsOptOut) {
  std::vector<uint8_t> image(0x200000, 0x00);
  yaze::test::InstallExpandedEntranceLoader(image);

  // Fill legacy and expanded tables with distinct non-zero values for testing.
  // eid 0x18: dungeon_id 0x18 in both tables -> target 0x2A
  image[0x78000 + 0x18 * 2] = 0x23;
  image[0x79800 + 0x18] = 0x18;
  image[zelda3::kEntranceDungeon + 0x18] = 0x18;

  // eid 0x4A: stale mismatched exit 0x1C0C (legacy) / 0x1112 (expanded) -> 0x0000
  image[0x78000 + 0x4A * 2] = 0x07;
  image[0x78000 + 0x4A * 2 + 1] = 0x01;
  image[0x79800 + 0x4A] = 0xFF;
  image[0x79D00 + 0x4A * 2] = 0x12;
  image[0x79D00 + 0x4A * 2 + 1] = 0x11;
  image[zelda3::kEntranceExit + 0x4A * 2] = 0x0C;
  image[zelda3::kEntranceExit + 0x4A * 2 + 1] = 0x1C;

  // eid 0x19: test --no-sync-legacy leaves legacy canary untouched.
  image[0x78000 + 0x19 * 2] = 0x24;
  image[0x79800 + 0x19] = 0x18;
  image[zelda3::kEntranceDungeon + 0x19] = 0x18;

  TempFileRomFixture fixture(image);
  handlers::DungeonSetEntranceCommandHandler setter;
  std::string output;

  // 1) Update eid 0x18 dungeon_id -> 0x2A in both tables.
  const auto s1 = setter.Run(
      {"--entrance=0x18", "--dungeon-id=0x2A", "--write", "--format=json"},
      &fixture.rom, &output);
  ASSERT_TRUE(s1.ok()) << s1 << "\n" << output;
  const auto j1 = nlohmann::json::parse(output).at("Dungeon Entrance Set");
  EXPECT_EQ(j1.at("entrance_layout"), "expanded");
  EXPECT_TRUE(j1.at("legacy_synced").get<bool>());
  EXPECT_EQ(j1.at("after").at("dungeon_id"), "0x2A");
  EXPECT_EQ(j1.at("after").at("legacy_dungeon_id"), "0x2A");
  EXPECT_EQ(
      ChangedPcs(image, fixture.rom.vector()),
      (std::vector<int>{zelda3::kEntranceDungeon + 0x18, 0x79800 + 0x18}));
  EXPECT_EQ(fixture.rom.vector()[0x79800 + 0x18], 0x2A);
  EXPECT_EQ(fixture.rom.vector()[zelda3::kEntranceDungeon + 0x18], 0x2A);

  // 2) Zero eid 0x4A exit in both tables.
  const auto after_s1 = fixture.rom.vector();
  output.clear();
  const auto s2 = setter.Run(
      {"--entrance=0x4A", "--exit=0x0000", "--write", "--format=json"},
      &fixture.rom, &output);
  ASSERT_TRUE(s2.ok()) << s2 << "\n" << output;
  const auto j2 = nlohmann::json::parse(output).at("Dungeon Entrance Set");
  EXPECT_EQ(j2.at("before").at("exit_id"), "0x1112");
  EXPECT_EQ(j2.at("before").at("legacy_exit_id"), "0x1C0C");
  EXPECT_EQ(j2.at("after").at("exit_id"), "0x0000");
  EXPECT_EQ(j2.at("after").at("legacy_exit_id"), "0x0000");
  EXPECT_EQ(ChangedPcs(after_s1, fixture.rom.vector()),
            (std::vector<int>{zelda3::kEntranceExit + 0x4A * 2,
                              zelda3::kEntranceExit + 0x4A * 2 + 1,
                              0x79D00 + 0x4A * 2, 0x79D00 + 0x4A * 2 + 1}));

  // 3) --no-sync-legacy on eid 0x19 touches ONLY expanded 0x79819.
  const auto after_s2 = fixture.rom.vector();
  output.clear();
  const auto s3 = setter.Run({"--entrance=0x19", "--dungeon-id=0x2A",
                              "--no-sync-legacy", "--write", "--format=json"},
                             &fixture.rom, &output);
  ASSERT_TRUE(s3.ok()) << s3 << "\n" << output;
  const auto j3 = nlohmann::json::parse(output).at("Dungeon Entrance Set");
  EXPECT_FALSE(j3.at("legacy_synced").get<bool>());
  EXPECT_EQ(ChangedPcs(after_s2, fixture.rom.vector()),
            (std::vector<int>{0x79800 + 0x19}));
  EXPECT_EQ(fixture.rom.vector()[0x79800 + 0x19], 0x2A);
  EXPECT_EQ(fixture.rom.vector()[zelda3::kEntranceDungeon + 0x19], 0x18);
  EXPECT_EQ(ReadFileBytes(fixture.rom_path()), fixture.rom.vector());
}

TEST(DungeonEntranceEditCommandsTest,
     ExpandedRomHighIdAndFacesDownNeverTouchLegacyTables) {
  std::vector<uint8_t> image(0x200000, 0x00);
  yaze::test::InstallExpandedEntranceLoader(image);
  std::fill(image.begin() + 0x14813, image.begin() + 0x158B3, 0xA5);

  constexpr int kHighId = 0xA0;
  image[0x78000 + kHighId * 2] = 0x42;
  image[0x7A000 + kHighId] = 0x6C;  // bit 0 clear, upper bits preserved

  TempFileRomFixture fixture(image);
  handlers::DungeonSetEntranceCommandHandler setter;
  std::string output;

  const auto status =
      setter.Run({"--entrance=0xA0", "--dungeon-id=0x2A", "--exit=0x0456",
                  "--faces-down=1", "--write", "--format=json"},
                 &fixture.rom, &output);
  ASSERT_TRUE(status.ok()) << status << "\n" << output;

  const auto json = nlohmann::json::parse(output).at("Dungeon Entrance Set");
  EXPECT_FALSE(json.at("legacy_synced").get<bool>());
  EXPECT_EQ(ChangedPcs(image, fixture.rom.vector()),
            (std::vector<int>{0x79800 + kHighId, 0x79D00 + kHighId * 2,
                              0x79D00 + kHighId * 2 + 1, 0x7A000 + kHighId}));
  EXPECT_EQ(fixture.rom.vector()[0x7A000 + kHighId], 0x6D);
  // Every canary byte in the legacy Bank $02 tables must remain intact.
  for (int pc = 0x14813; pc < 0x158B3; ++pc) {
    ASSERT_EQ(fixture.rom.vector()[pc], 0xA5) << "pc=0x" << std::hex << pc;
  }
}

TEST(DungeonEntranceEditCommandsTest,
     CameraBoundariesWriteInStoredOrderAndSyncLegacy) {
  std::vector<uint8_t> image(0x200000, 0x00);
  yaze::test::InstallExpandedEntranceLoader(image);
  TempFileRomFixture fixture(image);
  ASSERT_TRUE(fixture.rom.is_loaded());
  const auto layout = zelda3::ResolveEntranceLayout(fixture.rom.vector());
  ASSERT_TRUE(layout.ok()) << layout.status();

  handlers::DungeonSetEntranceCommandHandler setter;
  const std::string bounds = "--camera-boundaries=0x23,22,21,24,10,0F,11,12";
  const std::vector<uint8_t> stored = {0x23, 0x22, 0x21, 0x24,
                                       0x10, 0x0F, 0x11, 0x12};
  // 0x18 also has a legacy row; 0x8F exists only in the expanded tables.
  for (const int id : {0x18, 0x8F}) {
    const auto before = fixture.rom.vector();
    std::vector<int> expected;
    const int primary = static_cast<int>(
        layout->address(zelda3::EntranceField::kScrollEdge, id));
    const int legacy = static_cast<int>(zelda3::kLegacyEntranceLayout.address(
        zelda3::EntranceField::kScrollEdge, id));
    for (int i = 0; i < 8; ++i) {
      expected.push_back(primary + i);
      if (id == 0x18) {
        expected.push_back(legacy + i);
      }
    }
    std::sort(expected.begin(), expected.end());

    std::string output;
    const auto status =
        setter.Run({id == 0x18 ? "--entrance=0x18" : "--entrance=0x8F", bounds,
                    "--write", "--format=json"},
                   &fixture.rom, &output);
    ASSERT_TRUE(status.ok()) << status << "\n" << output;
    const auto after = fixture.rom.vector();
    EXPECT_EQ(ChangedPcs(before, after), expected);
    EXPECT_EQ(std::vector<uint8_t>(after.begin() + primary,
                                   after.begin() + primary + 8),
              stored);
    EXPECT_EQ(ReadFileBytes(fixture.rom_path()), after);
  }

  const auto saved = fixture.rom.vector();
  for (const char* bad : {"--camera-boundaries=23,22,23,23,10,10,10",
                          "--camera-boundaries=23,22,23,23,10,10,10,11,12",
                          "--camera-boundaries=23,22,23,23,10,10,10,100",
                          "--camera-boundaries=23,22,23,23,10,10,10,zz"}) {
    std::string output;
    EXPECT_EQ(setter
                  .Run({"--entrance=0x8F", bad, "--write", "--format=json"},
                       &fixture.rom, &output)
                  .code(),
              absl::StatusCode::kInvalidArgument)
        << bad;
  }
  EXPECT_EQ(fixture.rom.vector(), saved);
}

TEST(DungeonEntranceEditCommandsTest,
     ManifestBlocksProtectedFieldButAllowsUnprotectedField) {
  std::vector<uint8_t> image(0x200000, 0x00);
  yaze::test::InstallExpandedEntranceLoader(image);
  constexpr int kEid = 0x29;
  image[0x78000 + kEid * 2] = 0x90;
  image[0x79600 + kEid] = 0x02;
  image[0x79800 + kEid] = 0x04;

  TempFileRomFixture fixture(image);
  // Protect SNES $0F:9629-$0F:962A (PC 0x79629, Blockset for eid 0x29).
  const auto manifest_path = fixture.dir() / "hack_manifest.json";
  {
    std::ofstream out(manifest_path);
    out << R"({
      "manifest_version": 2,
      "protected_regions": {
        "regions": [
          {"start": "0x0F9629", "end": "0x0F962A", "size": 1, "module": "Dungeons"}
        ]
      }
    })";
  }

  handlers::DungeonSetEntranceCommandHandler setter;
  std::string output;

  // Editing blockset on eid 0x29 conflicts with manifest.
  EXPECT_EQ(setter
                .Run({"--entrance=0x29", "--blockset=0x05",
                      "--manifest=" + manifest_path.string(), "--write",
                      "--format=json"},
                     &fixture.rom, &output)
                .code(),
            absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(fixture.rom.vector(), image);

  // Editing dungeon_id on the SAME eid 0x29 is unprotected and succeeds.
  output.clear();
  const auto ok_status = setter.Run(
      {"--entrance=0x29", "--dungeon-id=0x2A",
       "--manifest=" + manifest_path.string(), "--write", "--format=json"},
      &fixture.rom, &output);
  ASSERT_TRUE(ok_status.ok()) << ok_status << "\n" << output;
  EXPECT_EQ(fixture.rom.vector()[0x79800 + kEid], 0x2A);
  EXPECT_EQ(fixture.rom.vector()[zelda3::kEntranceDungeon + kEid], 0x2A);
}

TEST(DungeonEntranceEditCommandsTest,
     RejectsInvalidFlagsAndRegistersInRegistry) {
  std::vector<uint8_t> image(0x200000, 0x00);
  TempFileRomFixture fixture(image);
  handlers::DungeonSetEntranceCommandHandler setter;
  std::string output;

  EXPECT_EQ(setter
                .Run({"--entrance=0x01", "--spawn", "--dungeon-id=0x02"},
                     &fixture.rom, &output)
                .code(),
            absl::StatusCode::kInvalidArgument);

  EXPECT_EQ(
      setter
          .Run({"--entrance=0x01", "--dungeon-id=0x02", "--dry-run", "--write"},
               &fixture.rom, &output)
          .code(),
      absl::StatusCode::kInvalidArgument);

  EXPECT_EQ(setter.Run({"--entrance=0x01"}, &fixture.rom, &output).code(),
            absl::StatusCode::kInvalidArgument);

  EXPECT_EQ(
      setter.Run({"--entrance=0x01", "--faces-down=1"}, &fixture.rom, &output)
          .code(),
      absl::StatusCode::kFailedPrecondition);

  auto& registry = CommandRegistry::Instance();
  const std::string help = registry.GenerateHelp("dungeon-set-entrance");
  EXPECT_THAT(help, HasSubstr("--dungeon-id"));
  EXPECT_THAT(help, HasSubstr("--exit"));
}

TEST(DungeonEntranceEditCommandsTest,
     NativeLyraExpandedRomDryRunWriteAndReadback) {
  test::native_overworld::NativeDirectoryFixture native(192);
  yaze::test::InstallExpandedEntranceLoader(native.bytes);

  constexpr int kEid = 0x18;
  native.bytes[0x78000 + kEid * 2] = 0x23;
  native.bytes[0x79800 + kEid] = 0x18;
  native.bytes[zelda3::kEntranceDungeon + kEid] = 0x18;

  TempFileRomFixture fixture(native.bytes);
  ASSERT_TRUE(
      rom::IsNativeSpecialOverworldLayout(fixture.rom.InspectLyraLayout()));

  handlers::DungeonSetEntranceCommandHandler setter;
  std::string output;

  // Dry-run succeeds on a native Lyra ROM and leaves bytes untouched.
  const auto dry =
      setter.Run({"--entrance=0x18", "--dungeon-id=0x2A", "--format=json"},
                 &fixture.rom, &output);
  ASSERT_TRUE(dry.ok()) << dry << "\n" << output;
  EXPECT_EQ(fixture.rom.vector(), native.bytes);
  const auto dry_json =
      nlohmann::json::parse(output).at("Dungeon Entrance Set");
  EXPECT_EQ(dry_json.at("storage_layout"), "native");
  EXPECT_EQ(dry_json.at("entrance_layout"), "expanded");
  EXPECT_TRUE(dry_json.at("legacy_synced").get<bool>());
  EXPECT_FALSE(dry_json.at("written").get<bool>());
  EXPECT_TRUE(dry_json.at("readback_verified").get<bool>());

  // --write commits via CommitNativeDungeonImage, persists, and verifies reload.
  output.clear();
  const auto written = setter.Run(
      {"--entrance=0x18", "--dungeon-id=0x2A", "--write", "--format=json"},
      &fixture.rom, &output);
  ASSERT_TRUE(written.ok()) << written << "\n" << output;
  const auto write_json =
      nlohmann::json::parse(output).at("Dungeon Entrance Set");
  EXPECT_EQ(write_json.at("storage_layout"), "native");
  EXPECT_TRUE(write_json.at("written").get<bool>());
  EXPECT_TRUE(write_json.at("readback_verified").get<bool>());
  EXPECT_TRUE(write_json.at("verified_reload").get<bool>());
  EXPECT_EQ(
      ChangedPcs(native.bytes, fixture.rom.vector()),
      (std::vector<int>{zelda3::kEntranceDungeon + kEid, 0x79800 + kEid}));
  EXPECT_EQ(fixture.rom.vector()[0x79800 + kEid], 0x2A);
  EXPECT_EQ(fixture.rom.vector()[zelda3::kEntranceDungeon + kEid], 0x2A);
  EXPECT_EQ(ReadFileBytes(fixture.rom_path()), fixture.rom.vector());
}

}  // namespace
}  // namespace yaze::cli
