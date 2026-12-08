#include "core/gfx_sheet_source_import.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "util/indexed_png.h"

namespace yaze::core {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

void Write(const fs::path& path, const std::string& text) {
  std::ofstream output(path, std::ios::binary);
  output << text;
  ASSERT_TRUE(output.good());
}
std::string Read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), {}};
}
// Fill Tile8 char `ch` (0x00-0x3F) of a 128x32 sheet with `index`.
void FillChar(std::vector<uint8_t>& pixels, int ch, uint8_t index) {
  const int x0 = (ch % 16) * 8, y0 = (ch / 16) * 8;
  for (int y = y0; y < y0 + 8; ++y)
    for (int x = x0; x < x0 + 8; ++x)
      pixels[y * 128 + x] = index;
}
std::vector<uint8_t> PngPixels(const fs::path& path) {
  auto decoded = GfxSheetSource::DecodePng(Read(path));
  EXPECT_TRUE(decoded.ok()) << decoded.status();
  return decoded.ok() ? decoded->pixels : std::vector<uint8_t>{};
}

class GfxSheetSourceImportTest : public testing::Test {
 protected:
  void SetUp() override {
    root = fs::temp_directory_path() /
           ("yaze-source-import-" +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "Data/graphics/shrine");
    project.filepath = (root / "source.yaze").string();
    project.code_folder = root.string();
    project.name = "Source import fixture";
    project.graphics_sheets.source_spec =
        "Data/graphics/source_sprite_sheets.json";
    pixels.assign(4096, 0);
    FillChar(pixels, 0x00, 3);
    FillChar(pixels, 0x11, 5);
    Write(TextSheet(), GfxSheetSource::EncodeText(pixels));
    palette = {{{0, 0, 0, 0},
                {10, 20, 30, 255},
                {40, 50, 60, 255},
                {70, 80, 90, 255},
                {100, 110, 120, 255},
                {130, 140, 150, 255},
                {160, 170, 180, 255},
                {190, 200, 210, 255}}};
    auto png = GfxSheetSource::EncodePng(pixels, palette);
    ASSERT_TRUE(png.ok());
    Write(PngSheet(), *png);
    // Hand-ordered keys (not sorted), like the Oracle spec: a write must keep
    // them in place and change only the edited digest.
    nlohmann::ordered_json ordered = {
        {"schema_version", 2},
        {"start", "0x40D000"},
        {"capacity", "0x3000"},
        {"encoding", "lz2"},
        {"sheets", nlohmann::ordered_json::array()}};
    ordered["sheets"].push_back(
        {{"global_sheet", "0xF9"},
         {"source", "shrine/gF9.txt"},
         {"decoded_sha256", GfxSheetSource::DecodedSha256(pixels)},
         {"worlds", {0, 2}},
         {"why", "Text source fixture"}});
    ordered["sheets"].push_back(
        {{"global_sheet", "0xFA"},
         {"source", "shrine/gFA.png"},
         {"decoded_sha256", GfxSheetSource::DecodedSha256(pixels)},
         {"why", "PNG source fixture"}});
    spec_text = ordered.dump(2) + "\n";
    spec = Json::parse(spec_text);
    Write(Spec(), spec_text);
    project.graphics_sheets.source_spec_sha1 =
        GfxSheetSource::SpecSha1(Read(Spec()));
    ASSERT_TRUE(project.Save().ok());
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
  fs::path Spec() const {
    return root / "Data/graphics/source_sprite_sheets.json";
  }
  fs::path TextSheet() const { return root / "Data/graphics/shrine/gF9.txt"; }
  fs::path PngSheet() const { return root / "Data/graphics/shrine/gFA.png"; }
  struct Snapshot {
    std::string spec, text, png, descriptor;
    bool operator==(const Snapshot&) const = default;
  };
  Snapshot Files() const {
    return {Read(Spec()), Read(TextSheet()), Read(PngSheet()),
            Read(project.filepath)};
  }
  GfxSheetSourceImportRequest Request(uint16_t sheet,
                                      std::vector<uint8_t> edited) const {
    GfxSheetSourceImportRequest request;
    request.sheet = sheet;
    request.pixels = std::move(edited);
    return request;
  }

  fs::path root;
  project::YazeProject project;
  Json spec;
  std::string spec_text;
  std::vector<uint8_t> pixels;
  std::vector<std::array<uint8_t, 4>> palette;
};

TEST_F(GfxSheetSourceImportTest, DryRunListsChangedCharsAndWritesNothing) {
  auto edited = pixels;
  FillChar(edited, 0x24, 2);
  FillChar(edited, 0x2C, 6);
  const auto before = Files();
  auto result = ImportGfxSheetSource(project, Request(0xF9, edited));
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_FALSE(result->written);
  ASSERT_EQ(result->changes.size(), 2u);
  EXPECT_EQ(result->changes[0].ch, 0x24);
  EXPECT_EQ(result->changes[1].ch, 0x2C);
  EXPECT_NE(result->changes[0].old_sha256, result->changes[0].new_sha256);
  EXPECT_EQ(result->decoded_sha256_before,
            GfxSheetSource::DecodedSha256(pixels));
  EXPECT_EQ(result->decoded_sha256_after,
            GfxSheetSource::DecodedSha256(edited));
  EXPECT_NE(result->spec_sha1_after, result->spec_sha1_before);
  EXPECT_EQ(result->worlds, (std::vector<uint8_t>{0, 2}));
  EXPECT_FALSE(result->source_is_png);
  // The plan touches the text source and the spec, nothing else.
  EXPECT_EQ(result->changed_files.size(), 2u);
  EXPECT_EQ(Files(), before);
}

TEST_F(GfxSheetSourceImportTest, WriteRoundTripsTextSourceSpecAndProjectPin) {
  auto edited = pixels;
  for (int ch : {0x24, 0x28, 0x2C, 0x2D, 0x2F, 0x37})
    FillChar(edited, ch, static_cast<uint8_t>(1 + ch % 7));
  const auto png_before = Read(PngSheet());
  auto request = Request(0xF9, edited);
  request.write = true;
  request.allowed_chars = std::set<int>{0x24, 0x28, 0x2C, 0x2D, 0x2F, 0x37};
  auto result = ImportGfxSheetSource(project, request);
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_TRUE(result->written);
  EXPECT_EQ(result->changes.size(), 6u);
  EXPECT_EQ(project.graphics_sheets.source_spec_sha1, result->spec_sha1_after);
  EXPECT_EQ(GfxSheetSource::SpecSha1(Read(Spec())), result->spec_sha1_after);
  EXPECT_EQ(Read(PngSheet()), png_before);

  // The text source keeps its format: unchanged rows stay byte-identical.
  auto decoded = GfxSheetSource::DecodeText(Read(TextSheet()));
  ASSERT_TRUE(decoded.ok());
  EXPECT_EQ(*decoded, edited);
  EXPECT_EQ(Read(TextSheet()).substr(0, 129),
            GfxSheetSource::EncodeText(pixels).substr(0, 129));
  const auto saved_spec = Json::parse(Read(Spec()));
  EXPECT_EQ(saved_spec["sheets"][0]["decoded_sha256"],
            GfxSheetSource::DecodedSha256(edited));
  EXPECT_EQ(saved_spec["sheets"][1], spec["sheets"][1]);
  // Only the edited digest changes; key order and layout stay as written.
  std::string expected_spec = spec_text;
  const std::string old_digest = GfxSheetSource::DecodedSha256(pixels);
  expected_spec.replace(expected_spec.find(old_digest), old_digest.size(),
                        GfxSheetSource::DecodedSha256(edited));
  EXPECT_EQ(Read(Spec()), expected_spec);

  // A fresh open of the descriptor binds the new spec and pixels, which is
  // what render commands load through --project-context.
  project::YazeProject reopened;
  ASSERT_TRUE(reopened.Open(project.filepath).ok());
  EXPECT_EQ(reopened.graphics_sheets.source_spec_sha1, result->spec_sha1_after);
  auto fresh = GfxSheetSource::Load(reopened);
  ASSERT_TRUE(fresh.ok()) << fresh.status();
  EXPECT_EQ(fresh->FindSheet(0xF9, 2)->pixels, edited);

  // Importing the original back restores the original bytes.
  auto undo = Request(0xF9, pixels);
  undo.write = true;
  auto restored = ImportGfxSheetSource(reopened, undo);
  ASSERT_TRUE(restored.ok()) << restored.status();
  EXPECT_TRUE(restored->written);
  EXPECT_EQ(Read(TextSheet()), GfxSheetSource::EncodeText(pixels));
  EXPECT_EQ(Json::parse(Read(Spec())), spec);
}

TEST_F(GfxSheetSourceImportTest, PngSourceKeepsItsPalette) {
  auto edited = pixels;
  FillChar(edited, 0x3D, 7);
  auto request = Request(0xFA, edited);
  request.write = true;
  auto result = ImportGfxSheetSource(project, request);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_TRUE(result->written);
  EXPECT_TRUE(result->source_is_png);
  auto decoded = GfxSheetSource::DecodePng(Read(PngSheet()));
  ASSERT_TRUE(decoded.ok());
  EXPECT_EQ(decoded->pixels, edited);
  EXPECT_EQ(decoded->palette, palette);
}

TEST_F(GfxSheetSourceImportTest, AllowListRefusesOtherCharsAndWritesNothing) {
  auto edited = pixels;
  FillChar(edited, 0x24, 2);
  FillChar(edited, 0x00, 0);  // not allowed
  FillChar(edited, 0x3F, 4);  // not allowed
  const auto before = Files();
  auto request = Request(0xF9, edited);
  request.write = true;
  request.allowed_chars = std::set<int>{0x24, 0x28};
  auto result = ImportGfxSheetSource(project, request);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_FALSE(result->written);
  EXPECT_EQ(result->refused_chars, (std::vector<int>{0x00, 0x3F}));
  EXPECT_EQ(result->changes.size(), 3u);
  EXPECT_EQ(Files(), before);

  request.allowed_chars = std::set<int>{0x40};
  EXPECT_FALSE(ImportGfxSheetSource(project, request).ok());
  EXPECT_EQ(Files(), before);
}

TEST_F(GfxSheetSourceImportTest, StalePinsAndConcurrentEditsAreRefused) {
  auto edited = pixels;
  FillChar(edited, 0x28, 1);
  const auto before = Files();
  auto request = Request(0xF9, edited);
  request.write = true;

  request.expect_spec_sha1 = std::string(40, '0');
  auto stale_spec = ImportGfxSheetSource(project, request);
  EXPECT_EQ(stale_spec.status().code(), absl::StatusCode::kFailedPrecondition);
  request.expect_spec_sha1.reset();
  request.expect_decoded_sha256 = std::string(64, '0');
  EXPECT_EQ(ImportGfxSheetSource(project, request).status().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(Files(), before);

  // Another writer publishes a consistent edit of the sheet and spec but the
  // project still pins the old spec SHA1: the import refuses.
  auto other = pixels;
  FillChar(other, 0x2F, 6);
  Write(TextSheet(), GfxSheetSource::EncodeText(other));
  auto concurrent = spec;
  concurrent["sheets"][0]["decoded_sha256"] =
      GfxSheetSource::DecodedSha256(other);
  Write(Spec(), concurrent.dump(2) + "\n");
  const auto after_other = Files();
  request.expect_decoded_sha256.reset();
  EXPECT_FALSE(ImportGfxSheetSource(project, request).ok());
  EXPECT_EQ(Files(), after_other);

  // So does a descriptor edited on disk since the project was opened.
  Write(TextSheet(), before.text);
  Write(Spec(), before.spec);
  ASSERT_TRUE(GfxSheetSource::Load(project).ok());
  Write(project.filepath, before.descriptor + "# external edit\n");
  const auto external = Files();
  EXPECT_FALSE(ImportGfxSheetSource(project, request).ok());
  EXPECT_EQ(Files(), external);
}

TEST_F(GfxSheetSourceImportTest, UnknownSheetAndBadPixelsAreRefused) {
  EXPECT_EQ(
      ImportGfxSheetSource(project, Request(0xFB, pixels)).status().code(),
      absl::StatusCode::kNotFound);
  auto bad = pixels;
  bad[7] = 8;
  EXPECT_FALSE(ImportGfxSheetSource(project, Request(0xF9, bad)).ok());
  EXPECT_FALSE(ImportGfxSheetSource(project, Request(0xF9, {})).ok());
}

TEST_F(GfxSheetSourceImportTest, ReadsTextAndPngSheetFiles) {
  auto text = ReadGfxSheetSourceFile(TextSheet().string());
  ASSERT_TRUE(text.ok()) << text.status();
  EXPECT_EQ(*text, pixels);
  auto png = ReadGfxSheetSourceFile(PngSheet().string());
  ASSERT_TRUE(png.ok()) << png.status();
  EXPECT_EQ(*png, PngPixels(PngSheet()));
}

}  // namespace
}  // namespace yaze::core
