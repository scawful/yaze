#include "cli/handlers/graphics/kit_page_import_commands.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "cli/handlers/game/overworld_preview_pack_commands.h"
#include "unique_temp_path.h"
#include "util/indexed_png.h"

namespace yaze::cli::handlers {
namespace {

namespace fs = std::filesystem;

constexpr char kBin[] = "Data/graphics/editable/mc_kits/kit/kit_yaze_4bpp.bin";

std::vector<uint8_t> ReadBytes(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

class KitPageImportTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = test::UniqueTempPath("kit_page");
    repo_ = root_ / "repo";
    fs::create_directories(repo_ / "Data/graphics/editable/mc_kits/kit");
    std::ofstream(repo_ / "Data/graphics/yaze_editable_manifest.json")
        << R"({"schema_version": 1, "assets": [
              {"id": "kit", "yaze_4bpp_bin": ")"
        << kBin << R"("}]})";
    // 256 characters; character c is filled with value c % 8.
    page_.assign(256 * 32, 0);
    for (int c = 0; c < 256; ++c) {
      std::array<uint8_t, 64> pixels{};
      pixels.fill(static_cast<uint8_t>(c % 8));
      EncodePackTile8(pixels, page_.data() + c * 32);
    }
    std::ofstream(repo_ / kBin, std::ios::binary)
        .write(reinterpret_cast<const char*>(page_.data()), page_.size());
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  fs::path Png(int width, int height, uint8_t fill,
               const std::string& name = "in.png") {
    std::vector<uint8_t> indices(width * height, fill);
    std::vector<std::array<uint8_t, 4>> palette(16, {0, 0, 0, 255});
    auto png = util::EncodeIndexedPng(width, height, indices, palette);
    EXPECT_TRUE(png.ok());
    const auto path = root_ / name;
    EXPECT_TRUE(util::WriteBinaryFile(path.string(), *png).ok());
    return path;
  }

  absl::Status Run(std::vector<std::string> args,
                   nlohmann::json* json = nullptr) {
    KitPageImportCommandHandler handler;
    std::string output;
    args.push_back("--format=json");
    auto status = handler.Run(args, nullptr, &output);
    if (json) {
      *json = nlohmann::json::parse(output, nullptr, false);
      if (json->is_discarded())
        *json = nlohmann::json::object();
    }
    return status;
  }

  std::array<uint8_t, 64> Char(int c) {
    const auto bytes = ReadBytes(repo_ / kBin);
    return DecodePackTile8(bytes.data() + c * 32);
  }

  fs::path root_, repo_;
  std::vector<uint8_t> page_;
};

TEST(KitCharListTest, ParsesHexListsAndRanges) {
  auto chars = ParseKitCharList("9C,9e,A6-A7");
  ASSERT_TRUE(chars.ok());
  EXPECT_EQ(*chars, (std::vector<int>{0x9C, 0x9E, 0xA6, 0xA7}));
  EXPECT_FALSE(ParseKitCharList("9C,9C").ok());
  EXPECT_FALSE(ParseKitCharList("G1").ok());
}

TEST_F(KitPageImportTest, CellsPngWritesOnlyNamedChars) {
  const auto png = Png(16, 16, 5);  // 4 cells, all index 5
  nlohmann::json report;
  ASSERT_TRUE(Run({"--project", repo_.string(), "--asset", "kit", "--png",
                   png.string(), "--chars", "9C,9E,A6,A7", "--write"},
                  &report)
                  .ok())
      << report.dump(2);
  EXPECT_EQ(report["png_layout"], "cells");
  EXPECT_EQ(report["changed_chars"], "9C,9E,A6,A7");
  EXPECT_TRUE(report["readback_verified"].get<bool>());
  EXPECT_NE(report["sha256_before"], report["sha256_after"]);
  std::array<uint8_t, 64> fives{};
  fives.fill(5);
  for (int c : {0x9C, 0x9E, 0xA6, 0xA7})
    EXPECT_EQ(Char(c), fives);
  // Every other byte is untouched.
  auto bytes = ReadBytes(repo_ / kBin);
  for (int c = 0; c < 256; ++c) {
    if (c == 0x9C || c == 0x9E || c == 0xA6 || c == 0xA7)
      continue;
    EXPECT_TRUE(std::equal(bytes.begin() + c * 32, bytes.begin() + c * 32 + 32,
                           page_.begin() + c * 32))
        << c;
  }
}

TEST_F(KitPageImportTest, WholePagePngTakesCellsAtTheirPositions) {
  // A 128x136 page (16 rows + palette strip): fill 3 everywhere.
  const auto png = Png(128, 136, 3);
  nlohmann::json report;
  ASSERT_TRUE(Run({"--project", repo_.string(), "--asset", "kit", "--png",
                   png.string(), "--chars", "0B", "--write"},
                  &report)
                  .ok());
  EXPECT_EQ(report["png_layout"], "page");
  std::array<uint8_t, 64> threes{};
  threes.fill(3);
  EXPECT_EQ(Char(0x0B), threes);
  // Character 3 already held 3s: naming it changes nothing.
  ASSERT_TRUE(Run({"--project", repo_.string(), "--asset", "kit", "--png",
                   png.string(), "--chars", "03", "--write"},
                  &report)
                  .ok());
  EXPECT_EQ(report["changed_char_count"], 0);
}

TEST_F(KitPageImportTest, RefusesIndexAboveSeven) {
  const auto png = Png(8, 8, 8);
  const auto before = ReadBytes(repo_ / kBin);
  const auto status = Run({"--project", repo_.string(), "--asset", "kit",
                           "--png", png.string(), "--chars", "10", "--write"});
  EXPECT_FALSE(status.ok());
  EXPECT_NE(std::string(status.message()).find("index above 7"),
            std::string::npos);
  EXPECT_EQ(ReadBytes(repo_ / kBin), before);
}

TEST_F(KitPageImportTest, DryRunWritesNothing) {
  const auto png = Png(8, 8, 6);
  const auto before = ReadBytes(repo_ / kBin);
  nlohmann::json report;
  ASSERT_TRUE(Run({"--project", repo_.string(), "--asset", "kit", "--png",
                   png.string(), "--chars", "10", "--dry-run"},
                  &report)
                  .ok());
  EXPECT_FALSE(report["written"].get<bool>());
  EXPECT_EQ(report["changed_chars"], "10");
  EXPECT_EQ(ReadBytes(repo_ / kBin), before);
}

TEST_F(KitPageImportTest, RefusesBadArgs) {
  const auto png = Png(8, 8, 1);
  // Cell count must match --chars.
  EXPECT_FALSE(Run({"--project", repo_.string(), "--asset", "kit", "--png",
                    png.string(), "--chars", "10,11", "--write"})
                   .ok());
  // Unknown asset, past-the-end char, and no mode.
  EXPECT_FALSE(Run({"--project", repo_.string(), "--asset", "nope", "--png",
                    png.string(), "--chars", "10", "--write"})
                   .ok());
  EXPECT_FALSE(Run({"--project", repo_.string(), "--asset", "kit", "--png",
                    png.string(), "--chars", "100", "--write"})
                   .ok());
  EXPECT_FALSE(Run({"--project", repo_.string(), "--asset", "kit", "--png",
                    png.string(), "--chars", "10"})
                   .ok());
}

TEST_F(KitPageImportTest, BundleResolvesThroughCodeFolder) {
  const auto bundle = root_ / "Work.yazeproj";
  fs::create_directories(bundle);
  std::ofstream(bundle / "project.yaze")
      << "[project]\nname=x\n[files]\ncode_folder=../repo\n";
  auto resolved = ResolveKitCodeRoot(bundle);
  ASSERT_TRUE(resolved.ok()) << resolved.status();
  EXPECT_EQ(*resolved, fs::weakly_canonical(repo_));
  const auto png = Png(8, 8, 2);
  EXPECT_TRUE(Run({"--project", bundle.string(), "--asset", "kit", "--png",
                   png.string(), "--chars", "20", "--write"})
                  .ok());
  std::array<uint8_t, 64> twos{};
  twos.fill(2);
  EXPECT_EQ(Char(0x20), twos);
}

}  // namespace
}  // namespace yaze::cli::handlers
