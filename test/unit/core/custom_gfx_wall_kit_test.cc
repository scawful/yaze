#include "core/custom_gfx_wall_kit.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "gtest/gtest.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;

void WriteBytes(const fs::path& path, const std::string& bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string PaletteBytes(uint16_t first_color) {
  std::string out(32, '\0');
  out[2] = static_cast<char>(first_color & 0xFF);
  out[3] = static_cast<char>(first_color >> 8);
  return out;
}

class CustomGfxWallKitTest : public testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::temp_directory_path() /
            ("yaze-wall-kit-" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    kit_ = root_ / "Data/graphics/editable/mc_kits/redrock";
    fs::create_directories(kit_);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  absl::StatusOr<CustomGfxManifest> Manifest(int pages) {
    std::string page_json;
    for (int i = 0; i < pages; ++i) {
      if (i > 0)
        page_json += ",";
      page_json += "{\"offset\": " + std::to_string(i * 2048) +
                   ", \"hex\": \"0x" + std::to_string(i) + "\"," +
                   (i == 1 ? "\"palette\": \"doors\", " : "") +
                   "\"label\": \"Slot " + std::to_string(i == 1 ? 5 : 0) +
                   "\"}";
    }
    const std::string doc = R"json({
      "schema_version": 1,
      "assets": [{
        "id": "mc_redrock",
        "label": "Red rock",
        "compiled_4bpp": "Data/graphics/editable/mc_kits/redrock/kit.4bpp",
        "editable_png": "Data/graphics/editable/mc_kits/redrock/editable.png",
        "yaze_4bpp_bin": "Data/graphics/editable/mc_kits/redrock/kit_yaze_4bpp.bin",
        "yaze_pal": "Data/graphics/editable/mc_kits/redrock/walls_row5.pal",
        "companion_pals": {
          "doors": "Data/graphics/editable/mc_kits/redrock/doors_row2.pal"
        },
        "tile_layout": {"sheet_width": 128, "sheet_height": 64,
                        "pages": [)json" +
                            page_json + R"json(]}
      }]
    })json";
    return CustomGfxManifest::Parse(
        doc, root_ / "Data/graphics/yaze_editable_manifest.json", root_);
  }

  fs::path root_;
  fs::path kit_;
};

TEST_F(CustomGfxWallKitTest, LoadsPagesPalettesAndWordsFile) {
  // Page 0: first tile row of pixel 0 = colour 1 (bitplane 0 bit 7 set).
  std::string bin(2 * 2048, '\0');
  bin[0] = static_cast<char>(0x80);
  WriteBytes(kit_ / "kit_yaze_4bpp.bin", bin);
  WriteBytes(kit_ / "walls_row5.pal", PaletteBytes(0x1234));
  WriteBytes(kit_ / "doors_row2.pal", PaletteBytes(0x0456));
  WriteBytes(kit_ / "walls_alt_row5.pal", PaletteBytes(0x0789));
  WriteBytes(kit_ / "redrock.words.json", "{}");

  auto manifest = Manifest(2);
  ASSERT_TRUE(manifest.ok()) << manifest.status();
  auto source = LoadWallKitPreviewSource(*manifest, manifest->assets[0]);
  ASSERT_TRUE(source.ok()) << source.status();

  ASSERT_EQ(source->pages.size(), 2u);
  const auto& walls = source->pages[0];
  EXPECT_EQ(walls.slot, 0);
  // One 2048-byte 4bpp page = 64 tiles = one 128x32 room sheet.
  EXPECT_EQ(walls.pixels.size(), 128u * 32u);
  EXPECT_EQ(walls.pixels[0], 1);
  EXPECT_TRUE(walls.primary_palette);
  EXPECT_EQ(walls.palette_row, 5);
  EXPECT_EQ(walls.palette[1], 0x1234);

  const auto& doors = source->pages[1];
  EXPECT_EQ(doors.slot, 5);
  EXPECT_FALSE(doors.primary_palette);
  EXPECT_EQ(doors.palette_row, 2);
  EXPECT_EQ(doors.palette[1], 0x0456);

  ASSERT_EQ(source->palette_files.size(), 3u);
  EXPECT_EQ(source->palette_files[0].name, "doors_row2.pal");
  EXPECT_EQ(source->palette_files[1].name, "walls_alt_row5.pal");
  EXPECT_EQ(source->palette_files[1].row, 5);
  EXPECT_EQ(source->palette_files[1].words[1], 0x0789);

  ASSERT_TRUE(source->words_file.has_value());
  EXPECT_EQ(source->words_file->filename(), "redrock.words.json");
  EXPECT_TRUE(source->warnings.empty());
}

TEST_F(CustomGfxWallKitTest, ShortBinAndNoWordsBecomeWarnings) {
  WriteBytes(kit_ / "kit_yaze_4bpp.bin", std::string(2048, '\0'));
  WriteBytes(kit_ / "walls_row5.pal", PaletteBytes(0x1234));

  auto manifest = Manifest(2);
  ASSERT_TRUE(manifest.ok()) << manifest.status();
  auto source = LoadWallKitPreviewSource(*manifest, manifest->assets[0]);
  ASSERT_TRUE(source.ok()) << source.status();
  ASSERT_EQ(source->pages.size(), 2u);
  EXPECT_FALSE(source->pages[0].pixels.empty());
  EXPECT_TRUE(source->pages[1].pixels.empty());
  EXPECT_FALSE(source->warnings.empty());
  EXPECT_FALSE(source->words_file.has_value());
}

TEST_F(CustomGfxWallKitTest, ResolvesRegisteredWordsOutsideTheGraphicsFolder) {
  WriteBytes(kit_ / "kit_yaze_4bpp.bin", std::string(2048, '\0'));
  const auto profiles = root_ / "Dungeons/Data/wall_profiles";
  fs::create_directories(profiles);
  WriteBytes(profiles / "marble.words.json", "{}");
  WriteBytes(profiles / "wall_profiles.json",
             R"({"profiles":[{"id":1,"name":"spire","kit":"mc_redrock",
                             "words":"marble.words.json"}],"groups":[]})");
  auto manifest = Manifest(1);
  ASSERT_TRUE(manifest.ok());
  auto source = LoadWallKitPreviewSource(*manifest, manifest->assets[0]);
  ASSERT_TRUE(source.ok()) << source.status();
  ASSERT_TRUE(source->words_file.has_value());
  EXPECT_EQ(*source->words_file, fs::canonical(profiles / "marble.words.json"));

  WriteBytes(kit_ / "mc_redrock.words.json", "{}");
  source = LoadWallKitPreviewSource(*manifest, manifest->assets[0]);
  ASSERT_TRUE(source.ok());
  ASSERT_TRUE(source->words_file.has_value());
  EXPECT_EQ(*source->words_file, fs::canonical(kit_ / "mc_redrock.words.json"));
}

TEST_F(CustomGfxWallKitTest, MissingBinIsAnError) {
  auto manifest = Manifest(1);
  ASSERT_TRUE(manifest.ok()) << manifest.status();
  auto source = LoadWallKitPreviewSource(*manifest, manifest->assets[0]);
  EXPECT_FALSE(source.ok());
}

TEST_F(CustomGfxWallKitTest, InfersMissingSlotLabelsAndPaletteRows) {
  WriteBytes(kit_ / "kit_yaze_4bpp.bin", std::string(2 * 2048, '\0'));
  WriteBytes(kit_ / "custom_walls.pal", PaletteBytes(0x1111));
  WriteBytes(kit_ / "custom_doors.pal", PaletteBytes(0x2222));

  // Manifest omits "Slot N" from page labels and omits "rowN" from .pal names.
  const std::string doc = R"json({
    "schema_version": 1,
    "assets": [{
      "id": "mc_redrock",
      "label": "Red rock",
      "compiled_4bpp": "Data/graphics/editable/mc_kits/redrock/kit.4bpp",
      "editable_png": "Data/graphics/editable/mc_kits/redrock/editable.png",
      "yaze_4bpp_bin": "Data/graphics/editable/mc_kits/redrock/kit_yaze_4bpp.bin",
      "yaze_pal": "Data/graphics/editable/mc_kits/redrock/custom_walls.pal",
      "companion_pals": {
        "doors": "Data/graphics/editable/mc_kits/redrock/custom_doors.pal"
      },
      "tile_layout": {"sheet_width": 128, "sheet_height": 64,
                      "pages": [
                        {"offset": 0, "hex": "0x0", "label": "Walls"},
                        {"offset": 2048, "hex": "0x1", "palette": "doors", "label": "Doors"}
                      ]}
    }]
  })json";
  auto manifest = CustomGfxManifest::Parse(
      doc, root_ / "Data/graphics/yaze_editable_manifest.json", root_);
  ASSERT_TRUE(manifest.ok()) << manifest.status();

  // Without matching .kit.json: fallback slot order starts at 3, 6, ...
  auto source = LoadWallKitPreviewSource(*manifest, manifest->assets[0]);
  ASSERT_TRUE(source.ok()) << source.status();
  ASSERT_EQ(source->pages.size(), 2u);
  EXPECT_EQ(source->pages[0].slot, 3);
  EXPECT_EQ(source->pages[0].palette_row, 5);
  EXPECT_EQ(source->pages[1].slot, 6);
  EXPECT_EQ(source->pages[1].palette_row, 2);

  // With matching .kit.json specifying slots 0 and 5, slots match kit.json.
  WriteBytes(root_ / "Dungeons/Data/kits/redrock.kit.json", R"({
    "kit": "redrock",
    "sheets": [
      {"slot": 0},
      {"slot": 5}
    ]
  })");
  auto hinted = LoadWallKitPreviewSource(*manifest, manifest->assets[0]);
  ASSERT_TRUE(hinted.ok()) << hinted.status();
  ASSERT_EQ(hinted->pages.size(), 2u);
  EXPECT_EQ(hinted->pages[0].slot, 0);
  EXPECT_EQ(hinted->pages[1].slot, 5);
}

}  // namespace
}  // namespace yaze::core
