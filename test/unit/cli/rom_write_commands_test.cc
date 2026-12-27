#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "absl/strings/str_format.h"
#include "cli/handlers/game/overworld_tile16_inventory_commands.h"
#include "cli/handlers/graphics/hex_commands.h"
#include "cli/handlers/rom/rom_commands.h"
#include "cli/handlers/tools/rom_compare_commands.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "unique_temp_path.h"

namespace yaze::cli {
namespace {

constexpr size_t kRomSize = 0x100000;
// Outside every region rom-compare checks by default.
constexpr uint32_t kUncheckedOffset = 0x04CA37;

std::vector<uint8_t> ReadBytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void WriteBytes(const std::filesystem::path& path,
                const std::vector<uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
}

class RomWriteCommandTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = test::UniqueTempPath("rom_write");
    std::filesystem::create_directories(dir_);
    image_.assign(kRomSize, 0x00);
    image_[0x0100] = 0x9C;
    image_[kUncheckedOffset] = 0xF0;
    work_ = dir_ / "work.sfc";
    WriteBytes(work_, image_);
    ASSERT_TRUE(rom_.LoadFromFile(work_.string()).ok());
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  nlohmann::json RunJson(resources::CommandHandler& handler,
                         std::vector<std::string> args,
                         absl::Status* status_out = nullptr) {
    std::string output;
    args.push_back("--format=json");
    const auto status = handler.Run(args, &rom_, &output);
    if (status_out != nullptr) {
      *status_out = status;
    } else {
      EXPECT_TRUE(status.ok()) << status << "\n" << output;
    }
    return nlohmann::json::parse(output, nullptr, /*allow_exceptions=*/false);
  }

  std::filesystem::path dir_;
  std::filesystem::path work_;
  std::vector<uint8_t> image_;
  Rom rom_;
};

TEST_F(RomWriteCommandTest, InitTileBankOnlyWritesANewImage) {
  test::native_overworld::NativeDirectoryFixture fixture;
  fixture.bytes.resize(0x400000);
  fixture.Seal();
  ASSERT_TRUE(rom_.LoadFromData(fixture.bytes).ok());
  handlers::OverworldInitTile16BankCommandHandler handler;
  const auto output = dir_ / "bank.sfc";
  const auto path = "--output=" + output.string();
  auto preview = RunJson(handler, {"--world=1", path});
  ASSERT_EQ(preview["written"], false);
  EXPECT_FALSE(std::filesystem::exists(output));
  auto result = RunJson(handler, {"--world=1", path, "--write"});
  ASSERT_EQ(result["verified_reload"], true);
  EXPECT_EQ(rom_.vector(), fixture.bytes);
  const auto before = ReadBytes(output);
  absl::Status status;
  RunJson(handler, {"--world=2", path, "--write"}, &status);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(before, ReadBytes(output));
}

TEST_F(RomWriteCommandTest, ReviewedPatchChecksAllPreimagesBeforeSavingOnce) {
  const auto path = dir_ / "review.json";
  const auto flag = "--patch=" + path.string();
  auto put = [&](std::string pc, std::string before) {
    nlohmann::json patch;
    patch["edits"] = nlohmann::json::array(
        {{{"pc", "0x100"},
          {"snes", "$008100"},
          {"before", "9C"},
          {"after", "AA"}},
         {{"pc", pc}, {"before", before}, {"after", "01 02"}}});
    std::ofstream(path) << patch.dump();
  };
  for (const auto& dest : {"0x200", "0x100", "0xFFFFFF"}) {
    put(dest, "11 22");
    handlers::RomWriteCommandHandler handler;
    absl::Status status;
    RunJson(handler, {flag, "--write"}, &status);
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(rom_.vector(), image_);
    EXPECT_EQ(ReadBytes(work_), image_);
  }
  put("0x200", "0000");
  handlers::RomWriteCommandHandler dry, write, replay;
  EXPECT_EQ(RunJson(dry, {flag})["pending_edits"], 2);
  EXPECT_EQ(ReadBytes(work_), image_);
  EXPECT_EQ(RunJson(write, {flag, "--write"})["verified_reload"], true);
  auto expected = image_;
  expected[0x100] = 0xAA;
  expected[0x200] = 1;
  expected[0x201] = 2;
  EXPECT_EQ(ReadBytes(work_), expected);
  EXPECT_EQ(RunJson(replay, {flag, "--write"})["write_status"],
            "already-applied");
}

TEST_F(RomWriteCommandTest, RomWriteDefaultsToDryRun) {
  handlers::RomWriteCommandHandler handler;
  auto json = RunJson(handler, {"--address=0x100", "--data=AA"});
  EXPECT_EQ(json["mode"], "dry-run");
  EXPECT_EQ(json["write_status"], "dry-run");
  EXPECT_EQ(json["before"], "9C");
  EXPECT_EQ(json["after"], "AA");
  EXPECT_EQ(rom_.vector()[0x100], 0x9C);
  EXPECT_EQ(ReadBytes(work_), image_);
}

TEST_F(RomWriteCommandTest, RomWriteSavesAndVerifiesTheFile) {
  handlers::RomWriteCommandHandler handler;
  auto json = RunJson(handler, {"--address=0x100", "--data=AA BB", "--write"});
  ASSERT_EQ(json["save_status"], "saved") << json.dump();
  EXPECT_EQ(json["verified_reload"], true);

  auto expected = image_;
  expected[0x100] = 0xAA;
  expected[0x101] = 0xBB;
  EXPECT_EQ(ReadBytes(work_), expected);
}

TEST_F(RomWriteCommandTest, HexWriteSharesTheGuardedWriter) {
  handlers::HexWriteCommandHandler handler;
  auto dry = RunJson(handler, {"--address=0x100", "--data=10"});
  EXPECT_EQ(dry["Hex Write"]["mode"], "dry-run");
  EXPECT_EQ(ReadBytes(work_), image_);

  auto json = RunJson(handler, {"--address=0x100", "--data=10", "--write"});
  ASSERT_EQ(json["Hex Write"]["save_status"], "saved") << json.dump();
  EXPECT_EQ(ReadBytes(work_)[0x100], 0x10);
}

TEST_F(RomWriteCommandTest, RomWriteRefusesOracleCheckoutRom) {
  const auto root = dir_ / "checkout";
  std::filesystem::create_directories(root / "Roms");
  std::ofstream(root / "Oracle_main.asm") << "; main\n";
  const auto project_rom = root / "Roms" / "work.sfc";
  WriteBytes(project_rom, image_);
  ASSERT_TRUE(rom_.LoadFromFile(project_rom.string()).ok());

  handlers::RomWriteCommandHandler handler;
  absl::Status status;
  RunJson(handler, {"--address=0x100", "--data=AA", "--write"}, &status);
  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_EQ(ReadBytes(project_rom), image_);
}

TEST_F(RomWriteCommandTest, RomCompareReportsBytesOutsideCheckedRegions) {
  const auto baseline = dir_ / "baseline.sfc";
  WriteBytes(baseline, image_);
  RomCompareCommandHandler handler;

  auto same = RunJson(handler, {"--baseline=" + baseline.string()});
  EXPECT_EQ(same["assessment"], "identical");
  EXPECT_EQ(same["unchecked_diff_bytes"], 0);

  ASSERT_TRUE(rom_.WriteByte(kUncheckedOffset, 0x0C).ok());
  auto edited = RunJson(handler, {"--baseline=" + baseline.string()});
  EXPECT_EQ(edited["assessment"], "differences_outside_checked_regions");
  EXPECT_EQ(edited["total_diff_bytes"], 0);
  EXPECT_EQ(edited["unchecked_diff_bytes"], 1);

  auto all = RunJson(handler, {"--baseline=" + baseline.string(), "--all"});
  EXPECT_EQ(all["total_diff_bytes"], 1);
  EXPECT_EQ(all["unchecked_diff_bytes"], 0);
}

// A native special-overworld (Lyra) ROM refuses generic WriteByte, but raw
// rom-write commits through the planned non-overworld path. Bytes that native
// overworld Save owns stay refused.
TEST_F(RomWriteCommandTest, RomWriteSavesOnNativeLyraRomOutsideOwnedStorage) {
  test::native_overworld::NativeDirectoryFixture fixture;
  const auto native = dir_ / "native.sfc";
  WriteBytes(native, fixture.bytes);
  ASSERT_TRUE(rom_.LoadFromFile(native.string()).ok());
  const auto layout = rom_.InspectLyraLayout();
  ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(layout));
  // UnderworldExitData camera trigger Y for entry 46.
  constexpr uint32_t kExitCameraPc = 0x161E9;
  auto owned = rom::NativeOverworldOwnedRanges(layout, fixture.bytes.data(),
                                               fixture.bytes.size());
  ASSERT_TRUE(owned.ok()) << owned.status();
  ASSERT_FALSE(owned->empty());
  for (const auto& [begin, end] : *owned) {
    ASSERT_FALSE(kExitCameraPc < end && begin < kExitCameraPc + 2);
  }
  EXPECT_FALSE(rom_.CheckLayoutWritable().ok());

  handlers::RomWriteCommandHandler handler;
  auto json =
      RunJson(handler, {"--address=0x161E9", "--data=A8 02", "--write"});
  ASSERT_EQ(json["save_status"], "saved") << json.dump();
  EXPECT_EQ(json["layout"], "special_overworld_native");
  EXPECT_EQ(json["verified_reload"], true);
  auto expected = fixture.bytes;
  expected[kExitCameraPc] = 0xA8;
  expected[kExitCameraPc + 1] = 0x02;
  EXPECT_EQ(ReadBytes(native), expected);

  const uint32_t owned_pc = owned->front().first;
  absl::Status status;
  RunJson(handler,
          {absl::StrFormat("--address=0x%X", owned_pc), "--data=5A", "--write"},
          &status);
  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_EQ(ReadBytes(native), expected);
}

}  // namespace
}  // namespace yaze::cli
