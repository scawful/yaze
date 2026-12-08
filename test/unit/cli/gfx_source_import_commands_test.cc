#include "cli/handlers/graphics/gfx_source_import_commands.h"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "cli/handlers/game/overworld_structure_audits.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "unique_temp_path.h"
#include "util/indexed_png.h"

namespace yaze::cli::handlers {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::ordered_json;
using core::GfxSheetSource;

std::string ReadText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::vector<uint8_t> Sheet(const fs::path& path) {
  auto pixels = GfxSheetSource::DecodeText(ReadText(path));
  EXPECT_TRUE(pixels.ok()) << pixels.status();
  return pixels.ok() ? *pixels : std::vector<uint8_t>{};
}

uint8_t CharPixel(const std::vector<uint8_t>& sheet, int c) {
  return sheet[(c / 16) * 8 * 128 + (c % 16) * 8];
}

class GfxSourceImportTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = test::UniqueTempPath("gfx_source_import");
    repo_ = root_ / "repo";
    fs::create_directories(repo_ / "Data/graphics/castle");
    std::ofstream(repo_ / "Data/graphics/yaze_editable_manifest.json")
        << R"({"schema_version": 1, "assets": []})";
    const std::vector<uint8_t> blank(4096, 0);
    for (const char* name :
         {"castle/gE1.txt", "castle/gF0.txt", "castle/gE2.txt"})
      std::ofstream(repo_ / "Data/graphics" / name, std::ios::binary)
          << GfxSheetSource::EncodeText(blank);
    const std::string digest = GfxSheetSource::DecodedSha256(blank);
    Json spec = {{"schema_version", 2}, {"sheets", Json::array()}};
    spec["sheets"].push_back({{"global_sheet", "0xE1"},
                              {"worlds", {0}},
                              {"source", "castle/gE1.txt"},
                              {"decoded_sha256", digest},
                              {"why", "test row"}});
    spec["sheets"].push_back(
        {{"global_sheet", "0xF0"},
         {"worlds", {0}},
         {"source", "castle/gF0.txt"},
         {"decoded_sha256", digest},
         {"collision_attributes_hex", std::string(128, '0')},
         {"collision_attributes_sha256", std::string(64, '0')},
         {"why", "typed row"}});
    spec["sheets"].push_back({{"global_sheet", "0xE2"},
                              {"worlds", {0, 1}},
                              {"source", "castle/gE2.txt"},
                              {"decoded_sha256", digest},
                              {"why", "shared row"}});
    spec_ = spec.dump(2) + "\n";
    std::ofstream(repo_ / "Data/graphics/source_sprite_sheets.json",
                  std::ios::binary)
        << spec_;
    claims_ = FormatWindowSheetClaims("claims", {{"W0 $E3", {"30"}}});
    std::ofstream(repo_ / "Data/graphics/window_sheet_claims.json",
                  std::ios::binary)
        << claims_;
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  fs::path Png(int width, int height, uint8_t fill) {
    std::vector<uint8_t> indices(width * height, fill);
    std::vector<std::array<uint8_t, 4>> palette(16, {0, 0, 0, 255});
    auto png = util::EncodeIndexedPng(width, height, indices, palette);
    EXPECT_TRUE(png.ok());
    const auto path = root_ / "in.png";
    EXPECT_TRUE(util::WriteBinaryFile(path.string(), *png).ok());
    return path;
  }

  absl::Status Run(std::vector<std::string> args, nlohmann::json* json) {
    GfxSourceImportCommandHandler handler;
    std::string output;
    args.insert(args.begin(),
                {"--project", project_arg_.empty() ? repo_.string()
                                                   : project_arg_.string()});
    args.push_back("--format=json");
    auto status = handler.Run(args, nullptr, &output);
    *json = nlohmann::json::parse(output, nullptr, false);
    if (json->is_discarded())
      *json = nlohmann::json::object();
    if (!status.ok())
      (*json)["status"] = status.ToString();
    return status;
  }

  fs::path Source(const char* name) {
    return repo_ / "Data/graphics/castle" / name;
  }
  std::string SpecText() {
    return ReadText(repo_ / "Data/graphics/source_sprite_sheets.json");
  }

  void WriteSpec(const Json& spec) {
    spec_ = spec.dump(2) + "\n";
    std::ofstream(repo_ / "Data/graphics/source_sprite_sheets.json",
                  std::ios::binary)
        << spec_;
  }

  fs::path root_, repo_, project_arg_;
  std::string spec_, claims_;
};

TEST(GfxSourceImportHelpersTest, DecodesSnes3bppPlanes) {
  std::vector<uint8_t> snes(0x600, 0);
  snes[0] = 0x80;        // tile 0 row 0 plane 0: pixel 0
  snes[1] = 0x40;        // plane 1: pixel 1
  snes[16] = 0xC0;       // plane 2: pixels 0 and 1
  snes[24 * 17] = 0xFF;  // tile 17 row 0 plane 0
  const auto pixels = DecodeSnes3bppSheet(snes);
  ASSERT_EQ(pixels.size(), 4096u);
  EXPECT_EQ(pixels[0], 5);
  EXPECT_EQ(pixels[1], 6);
  EXPECT_EQ(pixels[2], 0);
  EXPECT_EQ(pixels[8 * 128 + 8], 1);  // tile 17 is at (8, 8)
}

TEST(GfxSourceImportHelpersTest, ParsesExpectedTypes) {
  auto types = ParseExpectedTileTypes("10-12=walkable,3F=solid");
  ASSERT_TRUE(types.ok()) << types.status();
  EXPECT_EQ(types->size(), 4u);
  EXPECT_EQ(types->at(0x11), "walkable");
  EXPECT_EQ(types->at(0x3F), "solid");
  EXPECT_TRUE(ParseExpectedTileTypes("10=wall,11=floor").ok());
  EXPECT_FALSE(ParseExpectedTileTypes("10=lava").ok());
  EXPECT_FALSE(ParseExpectedTileTypes("40=solid").ok());
  EXPECT_FALSE(ParseExpectedTileTypes("10=solid,10=pit").ok());
}

TEST(GfxSourceImportHelpersTest, RemapsColorsToRowIndices) {
  util::PngImage png;
  png.width = 4;
  png.height = 1;
  png.rgba = {0x63, 0x42, 0x31, 255,  // near index 1
              0xd6, 0xad, 0x7b, 255,  // exactly index 3
              0x4a, 0x9c, 0x4a, 255,  // backdrop -> 0
              0x00, 0x00, 0xff, 0};   // clear -> 0
  auto colors = ParseRowColors("#634232,-,#d6ad7b,-,-,-,-");
  ASSERT_TRUE(colors.ok()) << colors.status();
  auto remap = RemapToRowColors(png, *colors, {RgbColor{0x4a, 0x9c, 0x4a}}, 4);
  ASSERT_TRUE(remap.ok()) << remap.status();
  EXPECT_EQ(remap->indices, (std::vector<uint8_t>{1, 3, 0, 0}));
  EXPECT_EQ(remap->max_error, 1);
  EXPECT_EQ(remap->pixels_over, 0);
  png.rgba[4] = 0x00;  // pixel 1 is now 0xd6 away in red from both colors
  remap = RemapToRowColors(png, *colors, {}, 4);
  ASSERT_TRUE(remap.ok());
  EXPECT_EQ(remap->pixels_over, 2);  // pixel 1 and the unmasked backdrop
  EXPECT_EQ(remap->unmatched.size(), 2u);
  remap = RemapToRowColors(
      png, *colors, {}, 4,
      {{RgbColor{0x00, 0xad, 0x7b}, 3}, {RgbColor{0x4a, 0x9c, 0x4a}, 0}});
  ASSERT_TRUE(remap.ok());
  EXPECT_EQ(remap->indices, (std::vector<uint8_t>{1, 3, 0, 0}));
  EXPECT_EQ(remap->pixels_over, 0);
  EXPECT_FALSE(ParseRowColors("#000000").ok());
  EXPECT_FALSE(ParseRowColors("#zz0000,-,-,-,-,-,-").ok());
}

TEST_F(GfxSourceImportTest, CellsPngWritesOnlyNamedCharsAndHash) {
  nlohmann::json report;
  ASSERT_TRUE(Run({"--sheet", "E1", "--world", "lw", "--png",
                   Png(16, 8, 3).string(), "--chars", "05,16", "--write"},
                  &report)
                  .ok())
      << report.dump(2);
  EXPECT_EQ(report["changed_chars"], "05,16");
  EXPECT_TRUE(report["readback_verified"].get<bool>());
  const auto sheet = Sheet(Source("gE1.txt"));
  for (int c = 0; c < 64; ++c)
    EXPECT_EQ(CharPixel(sheet, c), (c == 0x05 || c == 0x16) ? 3 : 0) << c;
  const auto spec = Json::parse(SpecText());
  EXPECT_EQ(spec["sheets"][0]["decoded_sha256"],
            GfxSheetSource::DecodedSha256(sheet));
  EXPECT_EQ(spec["sheets"][1], Json::parse(spec_)["sheets"][1]);
  EXPECT_EQ(report["spec_sha1_after"], GfxSheetSource::SpecSha1(SpecText()));
}

TEST_F(GfxSourceImportTest, DryRunWritesNothing) {
  nlohmann::json report;
  ASSERT_TRUE(
      Run({"--sheet", "0xE1", "--world", "0", "--png", Png(8, 8, 2).string(),
           "--chars", "00", "--claim-maps", "0B", "--dry-run"},
          &report)
          .ok())
      << report.dump(2);
  EXPECT_FALSE(report["written"].get<bool>());
  EXPECT_TRUE(report["claims_changed"].get<bool>());
  EXPECT_EQ(SpecText(), spec_);
  EXPECT_EQ(CharPixel(Sheet(Source("gE1.txt")), 0), 0);
  EXPECT_EQ(ReadText(repo_ / "Data/graphics/window_sheet_claims.json"),
            claims_);
}

TEST_F(GfxSourceImportTest, MergesClaimMapsInFileStyle) {
  nlohmann::json report;
  ASSERT_TRUE(
      Run({"--sheet", "E1", "--world", "lw", "--png", Png(8, 8, 2).string(),
           "--chars", "00", "--claim-maps", "0c,0B", "--write"},
          &report)
          .ok())
      << report.dump(2);
  EXPECT_EQ(ReadText(repo_ / "Data/graphics/window_sheet_claims.json"),
            FormatWindowSheetClaims(
                "claims", {{"W0 $E1", {"0B", "0C"}}, {"W0 $E3", {"30"}}}));
}

TEST_F(GfxSourceImportTest, RefusesProtectedSharedMissingAndHighIndex) {
  nlohmann::json report;
  EXPECT_FALSE(
      Run({"--sheet", "E1", "--world", "lw", "--png", Png(8, 8, 2).string(),
           "--chars", "07", "--protect", "07", "--write"},
          &report)
          .ok());
  EXPECT_FALSE(Run({"--sheet", "E2", "--world", "lw", "--png",
                    Png(8, 8, 2).string(), "--chars", "07", "--write"},
                   &report)
                   .ok());
  EXPECT_EQ(Run({"--sheet", "DF", "--world", "lw", "--png",
                 Png(8, 8, 2).string(), "--chars", "07", "--write"},
                &report)
                .code(),
            absl::StatusCode::kNotFound);
  EXPECT_FALSE(Run({"--sheet", "E1", "--world", "lw", "--png",
                    Png(8, 8, 9).string(), "--chars", "07", "--write"},
                   &report)
                   .ok());
  EXPECT_EQ(SpecText(), spec_);
}

TEST_F(GfxSourceImportTest, ChecksRowCollisionAttributes) {
  const std::string zero_class =
      TileTerrainClassName(ClassifyOverworldTileType(0));
  const std::string other = zero_class == "solid" ? "walkable" : "solid";
  nlohmann::json report;
  ASSERT_TRUE(Run({"--sheet", "F0", "--world", "lw", "--png",
                   Png(8, 8, 1).string(), "--chars", "10", "--slot", "1",
                   "--expect-types", "10=" + zero_class, "--dry-run"},
                  &report)
                  .ok())
      << report.dump(2);
  EXPECT_EQ(report["type_source"], "row collision_attributes");
  // Type 0x00 does nothing: "floor" accepts it and "wall" refuses it.
  EXPECT_TRUE(Run({"--sheet", "F0", "--world", "lw", "--png",
                   Png(8, 8, 1).string(), "--chars", "10", "--slot", "1",
                   "--expect-types", "10=floor", "--dry-run"},
                  &report)
                  .ok())
      << report.dump(2);
  EXPECT_FALSE(Run({"--sheet", "F0", "--world", "lw", "--png",
                    Png(8, 8, 1).string(), "--chars", "10", "--slot", "1",
                    "--expect-types", "10=wall", "--dry-run"},
                   &report)
                   .ok());
  EXPECT_FALSE(Run({"--sheet", "F0", "--world", "lw", "--png",
                    Png(8, 8, 1).string(), "--chars", "10", "--slot", "1",
                    "--expect-types", "10=" + other, "--dry-run"},
                   &report)
                   .ok());
  // No collision payload and no ROM: --slot cannot resolve types.
  EXPECT_FALSE(
      Run({"--sheet", "E1", "--world", "lw", "--png", Png(8, 8, 1).string(),
           "--chars", "10", "--slot", "1", "--dry-run"},
          &report)
          .ok());
}

TEST_F(GfxSourceImportTest, WriteRefusesSpecOrSourceChangedSinceDryRun) {
  nlohmann::json dry;
  ASSERT_TRUE(Run({"--sheet", "E1", "--world", "lw", "--png",
                   Png(8, 8, 2).string(), "--chars", "00", "--dry-run"},
                  &dry)
                  .ok())
      << dry.dump(2);
  const std::string spec_pin = dry["spec_sha1_before"];
  const std::string source_pin = dry["source_sha256_before"];
  EXPECT_EQ(spec_pin, GfxSheetSource::SpecSha1(spec_));
  EXPECT_EQ(source_pin,
            core::ComputeSourceArtifactSha256(ReadText(Source("gE1.txt"))));
  EXPECT_EQ(dry["source_spec_sha1_pin"],
            "not_refreshed: --project names no .yaze descriptor");

  // The source changed after the preview: the write refuses, nothing moves.
  const std::string edited = ReadText(Source("gE1.txt")) + "\n";
  std::ofstream(Source("gE1.txt"), std::ios::binary) << edited;
  nlohmann::json report;
  auto status =
      Run({"--sheet", "E1", "--world", "lw", "--png", Png(8, 8, 2).string(),
           "--chars", "00", "--write", "--expect-spec-sha1=" + spec_pin,
           "--expect-sha256=" + source_pin},
          &report);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_EQ(ReadText(Source("gE1.txt")), edited);
  EXPECT_EQ(SpecText(), spec_);
  status = Run({"--sheet", "E1", "--world", "lw", "--png",
                Png(8, 8, 2).string(), "--chars", "00", "--write",
                "--expect-spec-sha1=" + std::string(40, '0')},
               &report);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_EQ(SpecText(), spec_);

  // Current pins (upper-case accepted) write all files together.
  const std::string fresh =
      core::ComputeSourceArtifactSha256(ReadText(Source("gE1.txt")));
  std::string upper = spec_pin;
  for (char& c : upper)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  ASSERT_TRUE(
      Run({"--sheet", "E1", "--world", "lw", "--png", Png(8, 8, 2).string(),
           "--chars", "00", "--claim-maps", "0B", "--write",
           "--expect-spec-sha1=" + upper, "--expect-sha256=" + fresh},
          &report)
          .ok())
      << report.dump(2);
  EXPECT_TRUE(report["written"].get<bool>());
  EXPECT_EQ(CharPixel(Sheet(Source("gE1.txt")), 0), 2);
  EXPECT_EQ(Json::parse(SpecText())["sheets"][0]["decoded_sha256"],
            GfxSheetSource::DecodedSha256(Sheet(Source("gE1.txt"))));
  EXPECT_NE(ReadText(repo_ / "Data/graphics/window_sheet_claims.json"),
            claims_);
}

TEST_F(GfxSourceImportTest, RefusesExistingRowSourceOutsideDataGraphics) {
  std::ofstream(repo_ / "outside.txt", std::ios::binary)
      << GfxSheetSource::EncodeText(std::vector<uint8_t>(4096, 0));
  Json spec = Json::parse(spec_);
  spec["sheets"][0]["source"] = "../../outside.txt";
  WriteSpec(spec);
  nlohmann::json report;
  EXPECT_EQ(Run({"--sheet", "E1", "--world", "lw", "--png",
                 Png(8, 8, 2).string(), "--chars", "00", "--dry-run"},
                &report)
                .code(),
            absl::StatusCode::kInvalidArgument)
      << report.dump(2);

  // A link inside Data/graphics that leads outside it is refused too.
  std::error_code ec;
  fs::create_symlink(repo_ / "outside.txt",
                     repo_ / "Data/graphics/castle/link.txt", ec);
  if (!ec) {
    spec["sheets"][0]["source"] = "castle/link.txt";
    WriteSpec(spec);
    EXPECT_EQ(Run({"--sheet", "E1", "--world", "lw", "--png",
                   Png(8, 8, 2).string(), "--chars", "00", "--dry-run"},
                  &report)
                  .code(),
              absl::StatusCode::kFailedPrecondition)
        << report.dump(2);
  }
}

TEST_F(GfxSourceImportTest, RefusesMalformedSpecFieldsAndLooseNumbers) {
  nlohmann::json report;
  EXPECT_EQ(
      Run({"--sheet", "F0", "--world", "lw", "--png", Png(8, 8, 1).string(),
           "--chars", "10", "--slot", "1x", "--dry-run"},
          &report)
          .code(),
      absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(Run({"--sheet", "E1", "--world", "lw", "--png",
                 Png(8, 8, 1).string(), "--chars", "10", "--colors",
                 "#000000,-,-,-,-,-,-", "--max-error", "big", "--dry-run"},
                &report)
                .code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(Run({"--sheet", "E1", "--world", "minish", "--png",
                 Png(8, 8, 1).string(), "--chars", "10", "--dry-run"},
                &report)
                .code(),
            absl::StatusCode::kNotFound)
      << report.dump(2);

  Json spec = Json::parse(spec_);
  spec["sheets"][0]["worlds"] = "0";
  WriteSpec(spec);
  EXPECT_EQ(Run({"--sheet", "E1", "--world", "lw", "--png",
                 Png(8, 8, 1).string(), "--chars", "10", "--dry-run"},
                &report)
                .code(),
            absl::StatusCode::kDataLoss);
  spec["sheets"][0]["worlds"] = Json::array({0});
  spec["sheets"][0]["source"] = 7;
  WriteSpec(spec);
  EXPECT_EQ(Run({"--sheet", "E1", "--world", "lw", "--png",
                 Png(8, 8, 1).string(), "--chars", "10", "--dry-run"},
                &report)
                .code(),
            absl::StatusCode::kDataLoss);
}

TEST_F(GfxSourceImportTest, WriteRefreshesTheProjectSpecPin) {
  project::YazeProject project;
  project.filepath = (repo_ / "oracle.yaze").string();
  project.code_folder = repo_.string();
  project.name = "Source import pin";
  project.graphics_sheets.source_spec =
      "Data/graphics/source_sprite_sheets.json";
  project.graphics_sheets.source_spec_sha1 = GfxSheetSource::SpecSha1(spec_);
  ASSERT_TRUE(project.Save().ok());
  project_arg_ = repo_ / "oracle.yaze";

  nlohmann::json report;
  ASSERT_TRUE(Run({"--sheet", "E1", "--world", "lw", "--png",
                   Png(8, 8, 4).string(), "--chars", "00", "--write"},
                  &report)
                  .ok())
      << report.dump(2);
  EXPECT_EQ(report["source_spec_sha1_pin"], "refreshed");
  project::YazeProject reopened;
  ASSERT_TRUE(reopened.Open(project_arg_.string()).ok());
  EXPECT_EQ(reopened.graphics_sheets.source_spec_sha1,
            GfxSheetSource::SpecSha1(SpecText()));
  EXPECT_NE(SpecText(), spec_);
  EXPECT_EQ(CharPixel(Sheet(Source("gE1.txt")), 0), 4);
}

}  // namespace
}  // namespace yaze::cli::handlers
