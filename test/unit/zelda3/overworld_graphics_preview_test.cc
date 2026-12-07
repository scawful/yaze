#include "core/overworld_graphics_preview.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>

#include "app/editor/overworld/panels/live_proposals_panel.h"
#include "core/project.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "util/rom_hash.h"
#include "zelda3/common.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_sprite_io.h"
#include "zelda3/resource_labels.h"

namespace yaze::zelda3 {
namespace {

TEST(OverworldGraphicsPreviewTest, RawFourBitPlanesAndVramWordOffsets) {
  std::vector<uint8_t> bytes(0x2000, 0);
  bytes[0] = 0x80;
  bytes[1] = 0x40;
  bytes[16] = 0x20;
  bytes[17] = 0x10;
  auto boat = DecodeGraphicsPreviewTransfer(bytes, 0x2C00, 0x2000);
  ASSERT_TRUE(boat.ok());
  ASSERT_EQ(boat->size(), 256u);
  EXPECT_EQ(boat->begin()->first, 0xC0);
  EXPECT_EQ(boat->rbegin()->first, 0x1BF);
  EXPECT_EQ(boat->at(0xC0)[0], 1);
  EXPECT_EQ(boat->at(0xC0)[1], 2);
  EXPECT_EQ(boat->at(0xC0)[2], 4);
  EXPECT_EQ(boat->at(0xC0)[3], 8);
  auto boat2 = DecodeGraphicsPreviewTransfer(bytes, 0x5000, 0x2000);
  ASSERT_TRUE(boat2.ok());
  EXPECT_EQ(boat2->begin()->first, 0x300);
  EXPECT_EQ(boat2->rbegin()->first, 0x3FF);
}

TEST(OverworldGraphicsPreviewTest, RejectsUnalignedTruncatedAndOutOfRangeDma) {
  EXPECT_FALSE(DecodeGraphicsPreviewTransfer({}, 0x2C00, 0x2000).ok());
  std::vector<uint8_t> bytes(32, 0);
  EXPECT_FALSE(DecodeGraphicsPreviewTransfer(bytes, 0x2C01, 0x2000).ok());
  EXPECT_FALSE(DecodeGraphicsPreviewTransfer(bytes, 0x1000, 0x2000).ok());
  EXPECT_FALSE(DecodeGraphicsPreviewTransfer(bytes, 0x6000, 0x2000).ok());
  EXPECT_FALSE(DecodeGraphicsPreviewTransfer(bytes, INT32_MAX, INT32_MIN).ok());
  bytes.resize(31);
  EXPECT_FALSE(DecodeGraphicsPreviewTransfer(bytes, 0x2C00, 0x2000).ok());
}

TEST(OverworldGraphicsPreviewTest,
     AreaShapesShareOverridesWithoutChangingRomOrSheets) {
  for (const auto dimensions : {std::pair{1, 1}, {2, 2}, {2, 1}, {1, 2}}) {
    SCOPED_TRACE(testing::Message()
                 << dimensions.first << "x" << dimensions.second);
    Rom rom;
    std::vector<uint8_t> data(0x200000, 0);
    data[OverworldCustomASMHasBeenApplied] = 3;
    for (int id = 0; id < kNumOverworldMaps; ++id) {
      data[kOverworldMapParentIdExpanded + id] = id;
    }
    for (int y = 0; y < dimensions.second; ++y) {
      for (int x = 0; x < dimensions.first; ++x) {
        data[kOverworldMapParentIdExpanded + 0x30 + x + y * 8] = 0x30;
      }
    }
    ASSERT_TRUE(rom.LoadFromData(data).ok());
    GameData game;
    game.graphics_buffer.resize(0x100000, 0);
    Overworld overworld(&rom);
    auto& maps =
        const_cast<std::vector<OverworldMap>&>(overworld.overworld_maps());
    maps.reserve(kNumOverworldMaps);
    for (int id = 0; id < kNumOverworldMaps; ++id)
      maps.emplace_back(id, &rom, &game);
    // Ordinary graphics can contain palette offsets even when source pixels
    // are zero. Clearing a preview must restore those exact loaded graphics.
    std::map<int, std::vector<uint8_t>> ordinary_graphics;
    for (int id : {0x30, 0x31, 0x38, 0x39, 0x32}) {
      maps[id].LoadAreaGraphics();
      ASSERT_TRUE(maps[id].BuildTileset().ok());
      ordinary_graphics[id] = maps[id].current_graphics();
    }
    PreviewTile8 pixels{};
    pixels.fill(13);
    const bool dirty = rom.dirty();
    const auto before = game.graphics_buffer;
    overworld.SetGraphicsPreview({{0x30, {{0xC0, pixels}}}});
    for (int id : {0x30, 0x31, 0x38, 0x39, 0x32}) {
      auto& map = maps[id];
      ASSERT_TRUE(map.BuildTileset().ok());
      const bool belongs = map.parent() == 0x30;
      EXPECT_EQ(map.HasGraphicsPreview(), belongs);
      EXPECT_EQ(map.current_graphics()[0xC0 / 16 * 8 * 128],
                belongs ? 13 : ordinary_graphics[id][0xC0 / 16 * 8 * 128]);
    }
    EXPECT_EQ(game.graphics_buffer, before);
    EXPECT_EQ(rom.dirty(), dirty);
    overworld.SetGraphicsPreview({});
    for (int id : {0x30, 0x31, 0x38, 0x39}) {
      EXPECT_FALSE(maps[id].HasGraphicsPreview());
      ASSERT_TRUE(maps[id].BuildTileset().ok());
      EXPECT_EQ(maps[id].current_graphics(), ordinary_graphics[id]);
    }
  }
}

TEST(OverworldGraphicsPreviewTest, CharacterSourcesMatchTheBuiltTileset) {
  Rom rom;
  std::vector<uint8_t> data(0x200000, 0);
  data[OverworldCustomASMHasBeenApplied] = 3;
  for (int id = 0; id < kNumOverworldMaps; ++id) {
    data[kOverworldMapParentIdExpanded + id] = id;
  }
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  GameData game;
  game.graphics_buffer.resize(0x100000);
  for (size_t i = 0; i < game.graphics_buffer.size(); ++i) {
    game.graphics_buffer[i] = static_cast<uint8_t>((i / 0x1000 + i) % 8);
  }
  OverworldMap map(0x30, &rom, &game);
  map.LoadAreaGraphics();
  for (int slot = 0; slot < 8; ++slot) {
    *map.mutable_static_graphics(slot) = slot == 2 ? 0 : 0x30 + slot;
  }
  ASSERT_NE(map.animated_sheet(), 0);
  std::map<uint16_t, std::vector<uint8_t>> overrides;
  overrides[0x34] = std::vector<uint8_t>(0x1000, 6);
  map.SetGraphicsSheetOverrides(overrides);
  PreviewTile8 boat{};
  boat.fill(13);
  // 0x1C5 sits in slot 7's animated top: the preview still wins there.
  map.SetGraphicsPreview({{0xC0, boat}, {0xC1, boat}, {0x1C5, boat}});
  ASSERT_TRUE(map.BuildTileset().ok());

  using Kind = OverworldMap::GraphicsCharacterSource::Kind;
  std::map<Kind, int> seen;
  const auto& built = map.current_graphics();
  for (int character = 0; character < 0x400; ++character) {
    SCOPED_TRACE(character);
    const auto source = map.GraphicsSourceForCharacter(character);
    ++seen[source.kind];
    EXPECT_EQ(source.slot, character / 64);
    const int local = character % 64;
    const size_t offset = local / 16 * 0x400 + local % 16 * 8;
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) {
        const size_t pixel = offset + y * 128 + x;
        int expected = 0;
        switch (source.kind) {
          case Kind::kGraphicsPreview:
            expected = boat[y * 8 + x];
            break;
          case Kind::kSheet:
          case Kind::kAnimatedSheet:
            expected =
                source.sheet_override
                    ? overrides.at(source.sheet)[pixel]
                    : game.graphics_buffer[source.sheet * 0x1000 + pixel];
            if (source.high_palette_half)
              expected = static_cast<uint8_t>(expected + 0x88);
            break;
          case Kind::kNone:
            break;
        }
        ASSERT_EQ(built[source.slot * 0x1000 + pixel], expected)
            << "x=" << x << " y=" << y;
      }
    }
  }
  EXPECT_EQ(seen[Kind::kGraphicsPreview], 3);
  EXPECT_EQ(seen[Kind::kAnimatedSheet], 31);
  EXPECT_EQ(seen[Kind::kNone], 64);
  for (int slot : {0, 3, 4, 5}) {
    EXPECT_TRUE(
        map.GraphicsSourceForCharacter(slot * 64 + 63).high_palette_half);
  }
  for (int slot : {1, 6, 7}) {
    EXPECT_FALSE(
        map.GraphicsSourceForCharacter(slot * 64 + 63).high_palette_half);
  }
  EXPECT_TRUE(map.GraphicsSourceForCharacter(4 * 64).sheet_override);
  EXPECT_EQ(map.GraphicsSourceForCharacter(0xC0).sheet, -1);
  EXPECT_EQ(map.GraphicsSourceForCharacter(0x1C0).sheet, map.animated_sheet());
  EXPECT_EQ(map.GraphicsSourceForCharacter(0x1E0).sheet, 0x37);
}

class OverworldGraphicsPreviewFileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root = std::filesystem::temp_directory_path() /
           ("yaze-preview-test-" +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
  }
  void TearDown() override { std::filesystem::remove_all(root); }
  void Write() { std::ofstream(root / "preview.json") << document.dump(); }
  std::filesystem::path root;
  nlohmann::json document = {{"schema_version", 1},
                             {"areas",
                              {{{"parent_map", 48},
                                {"bg_character_base_word", 8192},
                                {"transfers",
                                 {{{"format", "snes4bpp"},
                                   {"path", "boat.bin"},
                                   {"vram_word_address", 11264},
                                   {"byte_count", 32}}}}}}}};
};

TEST_F(OverworldGraphicsPreviewFileTest,
       ExplicitAssetsResolveRelativeToManifest) {
  std::ofstream asset(root / "boat.bin", std::ios::binary);
  std::vector<char> bytes(32, static_cast<char>(0xFF));
  asset.write(bytes.data(), bytes.size());
  asset.close();
  Write();
  auto result =
      core::LoadOverworldGraphicsPreview((root / "preview.json").string());
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->at(48).at(0xC0)[0], 15);
  EXPECT_TRUE(core::LoadOverworldGraphicsPreview("")->empty());
  document["areas"][0]["parent_map"] = 56;
  Write();
  result = core::LoadOverworldGraphicsPreview((root / "preview.json").string());
  ASSERT_TRUE(result.ok());
  EXPECT_FALSE(result->contains(48));
  EXPECT_TRUE(result->contains(56));
}

TEST_F(OverworldGraphicsPreviewFileTest,
       MissingMalformedAndWrongSizeFailClosed) {
  const auto path = (root / "preview.json").string();
  EXPECT_FALSE(core::LoadOverworldGraphicsPreview(path).ok());
  std::ofstream(path) << "{";
  EXPECT_FALSE(core::LoadOverworldGraphicsPreview(path).ok());
  Write();
  EXPECT_FALSE(core::LoadOverworldGraphicsPreview(path).ok());
  std::ofstream(root / "boat.bin") << "short";
  EXPECT_FALSE(core::LoadOverworldGraphicsPreview(path).ok());
}

TEST_F(OverworldGraphicsPreviewFileTest,
       NativeProjectPathSurvivesSaveAndReopen) {
  const auto path = root / "ship.yaze";
  std::ofstream(path) << "[project]\nname=Ship Preview\n[files]\n"
                         "overworld_graphics_preview=preview.json\n";
  project::YazeProject project;
  ASSERT_TRUE(project.Open(path.string()).ok());
  EXPECT_EQ(project.overworld_graphics_preview,
            (root / "preview.json").string());
  ASSERT_TRUE(project.Save().ok());
  project::YazeProject reopened;
  ASSERT_TRUE(reopened.Open(path.string()).ok());
  EXPECT_EQ(reopened.overworld_graphics_preview,
            project.overworld_graphics_preview);
  std::ifstream saved(path);
  std::string text((std::istreambuf_iterator<char>(saved)), {});
  EXPECT_NE(text.find("overworld_graphics_preview=preview.json"),
            std::string::npos);
  project::YazeProject ordinary;
  EXPECT_TRUE(ordinary.overworld_graphics_preview.empty());
}

TEST_F(OverworldGraphicsPreviewFileTest, DuplicateAndOverlappingTransfersFail) {
  std::ofstream asset(root / "boat.bin", std::ios::binary);
  const std::string bytes(32, '\0');
  asset.write(bytes.data(), bytes.size());
  asset.close();
  auto& transfers = document["areas"][0]["transfers"];
  transfers.push_back(transfers[0]);
  Write();
  EXPECT_FALSE(
      core::LoadOverworldGraphicsPreview((root / "preview.json").string())
          .ok());
  transfers.erase(1);
  document["areas"].push_back(document["areas"][0]);
  Write();
  EXPECT_FALSE(
      core::LoadOverworldGraphicsPreview((root / "preview.json").string())
          .ok());
}

class OverworldGraphicsCatalogTest : public OverworldGraphicsPreviewFileTest {
 protected:
  void SetUp() override {
    OverworldGraphicsPreviewFileTest::SetUp();
    // Two distinct characters in one resource. Profiles can use the complete
    // pack or aligned slices, without maintaining separate character files.
    bytes.assign(64, '\0');
    bytes[0] = static_cast<char>(0x80);
    bytes[32 + 16] = static_cast<char>(0x80);
    std::ofstream(root / "packed.bin", std::ios::binary)
        .write(bytes.data(), bytes.size());
    document = {{"schema_version", 2}};
    document["resources"]["fort.characters"] = {
        {"path", "packed.bin"},
        {"format", "snes4bpp"},
        {"byte_count", bytes.size()},
        {"sha256", core::ComputeSourceArtifactSha256(bytes)}};
    document["profiles"]["fort"] = {{"bg_character_base_word", 0x2000},
                                    {"transfers",
                                     {{{"resource_id", "fort.characters"},
                                       {"source_offset", 32},
                                       {"byte_count", 32},
                                       {"vram_word_address", 0x2C00}},
                                      {{"resource_id", "fort.characters"},
                                       {"byte_count", 32},
                                       {"vram_word_address", 0x2C10}}}}};
    document["bindings"] = nlohmann::json::array(
        {{{"parent_maps", {0x30, 0x32}}, {"profile_id", "fort"}},
         {{"parent_maps", {0x38}}, {"profile_id", "fort"}}});
  }
  absl::StatusOr<OverworldGraphicsPreview> Load() {
    Write();
    return core::LoadOverworldGraphicsPreview((root / "preview.json").string());
  }
  std::string bytes;
};

TEST_F(OverworldGraphicsCatalogTest,
       SharedProfilesAndPackedSlicesMatchVersionOnePixels) {
  auto catalog = Load();
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  ASSERT_EQ(catalog->size(), 3u);
  EXPECT_EQ(catalog->at(0x30), catalog->at(0x32));
  EXPECT_EQ(catalog->at(0x30), catalog->at(0x38));
  EXPECT_EQ(catalog->at(0x30).at(0xC0)[0], 4);
  EXPECT_EQ(catalog->at(0x30).at(0xC1)[0], 1);
  // Version1 remains the same resolved API and can describe identical pixels.
  std::ofstream(root / "first.bin", std::ios::binary)
      .write(bytes.data() + 32, 32);
  std::ofstream(root / "second.bin", std::ios::binary).write(bytes.data(), 32);
  document = {{"schema_version", 1}, {"areas", nlohmann::json::array()}};
  for (int parent : {0x30, 0x32, 0x38}) {
    document["areas"].push_back({{"parent_map", parent},
                                 {"bg_character_base_word", 0x2000},
                                 {"transfers",
                                  {{{"path", "first.bin"},
                                    {"format", "snes4bpp"},
                                    {"byte_count", 32},
                                    {"vram_word_address", 0x2C00}},
                                   {{"path", "second.bin"},
                                    {"format", "snes4bpp"},
                                    {"byte_count", 32},
                                    {"vram_word_address", 0x2C10}}}}});
  }
  auto legacy = Load();
  ASSERT_TRUE(legacy.ok()) << legacy.status();
  EXPECT_EQ(*legacy, *catalog);
}

TEST_F(OverworldGraphicsCatalogTest, ExpandedParentBoundsMatchAcrossSchemas) {
  document["bindings"][0]["parent_maps"] = {0xA0, 0xBF};
  auto catalog = Load();
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  EXPECT_EQ(catalog->at(0xA0), catalog->at(0xBF));

  document = {{"schema_version", 1},
              {"areas",
               {{{"parent_map", 0xA0},
                 {"bg_character_base_word", 0x2000},
                 {"transfers",
                  {{{"path", "packed.bin"},
                    {"format", "snes4bpp"},
                    {"byte_count", 64},
                    {"vram_word_address", 0x2C00}}}}}}}};
  for (int parent : {0x9F, 0xA0, 0xBF}) {
    document["areas"][0]["parent_map"] = parent;
    auto legacy = Load();
    ASSERT_TRUE(legacy.ok()) << legacy.status();
    EXPECT_EQ(legacy->at(parent).at(0xC0)[0], 1);
  }
  for (auto invalid : {nlohmann::json(0xC0), nlohmann::json(-1),
                       nlohmann::json(4294967456ULL)}) {
    document["areas"][0]["parent_map"] = invalid;
    EXPECT_FALSE(Load().ok()) << invalid;
  }
}

TEST_F(OverworldGraphicsCatalogTest, ResourceIdentityAndSizesFailClosed) {
  const auto valid = document;
  auto& resource = document["resources"]["fort.characters"];
  for (const auto& bad_hash : std::vector<std::string>{
           "short", std::string(64, 'g'), std::string(64, '0')}) {
    resource["sha256"] = bad_hash;
    EXPECT_FALSE(Load().ok()) << bad_hash;
  }
  document = valid;
  document["resources"]["fort.characters"]["byte_count"] = 32;
  EXPECT_FALSE(Load().ok());
  document = valid;
  document["resources"]["fort.characters"]["format"] = "snes3bpp";
  EXPECT_FALSE(Load().ok());
  document = valid;
  document["resources"]["fort.characters"]["path"] = "missing.bin";
  EXPECT_FALSE(Load().ok());
  document = valid;
  bytes[1] = static_cast<char>(0xFF);  // Same byte count, stale identity.
  std::ofstream(root / "packed.bin", std::ios::binary)
      .write(bytes.data(), bytes.size());
  EXPECT_FALSE(Load().ok());
}

TEST_F(OverworldGraphicsCatalogTest, RejectsInvalidSlicesAndVramTargets) {
  const auto valid = document;
  for (const auto& [field, value] :
       std::vector<std::pair<std::string, nlohmann::json>>{
           {"source_offset", -32},
           {"source_offset", 1},
           {"source_offset", 64},
           {"source_offset", 2147483648ULL},
           {"source_offset", 0.0},
           {"byte_count", 0},
           {"byte_count", 31},
           {"byte_count", 64},
           {"vram_word_address", 0x2C01},
           {"vram_word_address", 0x1000},
           {"vram_word_address", 0x6000}}) {
    document = valid;
    document["profiles"]["fort"]["transfers"][0][field] = value;
    EXPECT_FALSE(Load().ok()) << field << "=" << value;
  }
}

TEST_F(OverworldGraphicsCatalogTest,
       RejectsUnknownReferencesAndDuplicateParents) {
  const auto valid = document;
  document["profiles"]["fort"]["transfers"][0]["resource_id"] = "unknown";
  EXPECT_FALSE(Load().ok());
  document = valid;
  document["bindings"][0]["profile_id"] = "unknown";
  EXPECT_FALSE(Load().ok());
  for (auto parents :
       {nlohmann::json::array({0x30, 0x30}), nlohmann::json::array({0x38}),
        nlohmann::json::array({192}), nlohmann::json::array({-1}),
        nlohmann::json::array({48.0}), nlohmann::json::array()}) {
    document = valid;
    document["bindings"][0]["parent_maps"] = parents;
    EXPECT_FALSE(Load().ok()) << parents;
  }
}

TEST_F(OverworldGraphicsCatalogTest,
       RejectsOverlappingTransfersAndDuplicateKeys) {
  document["profiles"]["fort"]["transfers"][1]["vram_word_address"] = 0x2C00;
  EXPECT_FALSE(Load().ok());
  const auto path = (root / "preview.json").string();
  std::ofstream(path)
      << R"({"schema_version":2,"resources":{"same":{},"same":{}},
    "profiles":{},"bindings":[]})";
  auto duplicate = core::LoadOverworldGraphicsPreview(path);
  EXPECT_FALSE(duplicate.ok());
  EXPECT_NE(duplicate.status().message().find("Duplicate"), std::string::npos);
  std::ofstream(path) << R"({"schema_version":2,"resources":{},
    "profiles":{"same":{},"same":{}},"bindings":[]})";
  EXPECT_FALSE(core::LoadOverworldGraphicsPreview(path).ok());
}

TEST_F(OverworldGraphicsCatalogTest, ExistingProjectBindingSurvivesRelocation) {
  ASSERT_TRUE(Load().ok());
  const auto path = root / "unified.yaze";
  std::ofstream(path) << "[project]\nname=Unified\n[files]\n"
                         "overworld_graphics_preview=preview.json\n";
  project::YazeProject project;
  ASSERT_TRUE(project.Open(path.string()).ok());
  ASSERT_TRUE(project.Save().ok());
  const auto moved = root / "moved";
  std::filesystem::create_directory(moved);
  for (const auto& name : {"unified.yaze", "preview.json", "packed.bin"}) {
    std::filesystem::copy_file(root / name, moved / name);
  }
  project::YazeProject reopened;
  ASSERT_TRUE(reopened.Open((moved / "unified.yaze").string()).ok());
  auto result =
      core::LoadOverworldGraphicsPreview(reopened.overworld_graphics_preview);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->at(0x30).at(0xC0)[0], 4);
  EXPECT_EQ(reopened.overworld_graphics_preview,
            (moved / "preview.json").string());
}

TEST(OverworldGraphicsPreviewTest,
     Version1SlicedTransfersAndMetadataOverridePaletteAndDisplayWords) {
  namespace fs = std::filesystem;
  const fs::path temp_root =
      fs::temp_directory_path() /
      ("yaze_preview_meta_test_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directories(temp_root));
  struct Cleanup {
    fs::path dir;
    ~Cleanup() {
      std::error_code ec;
      fs::remove_all(dir, ec);
    }
  } cleanup{temp_root};

  // Two 4bpp tiles (64 bytes): tile 0 has pixel index 5 at (0,0), tile 1 has
  // pixel index 7 at (0,0).
  std::vector<uint8_t> raw_4bpp(64, 0);
  raw_4bpp[0] = 0x80;   // plane 0 -> +1
  raw_4bpp[16] = 0x80;  // plane 2 -> +4 => 5
  raw_4bpp[32] = 0x80;  // plane 0 -> +1
  raw_4bpp[33] = 0x80;  // plane 1 -> +2
  raw_4bpp[48] = 0x80;  // plane 2 -> +4 => 7
  {
    std::ofstream bin(temp_root / "headland.4bpp", std::ios::binary);
    bin.write(reinterpret_cast<const char*>(raw_4bpp.data()), raw_4bpp.size());
  }

  nlohmann::json palette = nlohmann::json::array();
  for (int i = 0; i < 128; ++i) {
    palette.push_back(i);
  }
  palette[0x10 + 5] = 0x03E0;
  palette[0x20 + 7] = 0x7C00;

  // One animated 4bpp tile at slot 448 with pixel index 3 at (0,0).
  std::string anim_hex(64, '0');
  anim_hex[0] = '8';
  anim_hex[1] = '0';  // plane 0 = 0x80
  anim_hex[2] = '8';
  anim_hex[3] = '0';  // plane 1 = 0x80 => 3

  nlohmann::json meta = {
      {"palette", palette},
      {"display_words", {{"2", {0x0400, 0x0400, 0x0800, 0x0801}}}},
      {"animation",
       {{"slots", {448}}, {"frame_payloads", {{{"payload_hex", anim_hex}}}}}},
  };
  {
    std::ofstream meta_out(temp_root / "headland.json");
    meta_out << meta.dump();
  }

  nlohmann::json manifest = {{"schema_version", 1},
                             {"areas",
                              {{{"parent_map", 0x91},
                                {"bg_character_base_word", 0x2000},
                                {"metadata_path", "headland.json"},
                                {"transfers",
                                 {{{"path", "headland.4bpp"},
                                   {"format", "snes4bpp"},
                                   {"source_offset", 0},
                                   {"byte_count", 32},
                                   {"vram_word_address", 0x2000}},
                                  {{"path", "headland.4bpp"},
                                   {"format", "snes4bpp"},
                                   {"source_offset", 32},
                                   {"byte_count", 32},
                                   {"vram_word_address", 0x2010}}}}}}}};
  const fs::path manifest_path = temp_root / "preview.json";
  {
    std::ofstream m_out(manifest_path);
    m_out << manifest.dump();
  }

  std::vector<fs::path> files;
  OverworldGraphicsDisplayOverrides overrides;
  auto loaded = core::LoadOverworldGraphicsPreview(manifest_path.string(),
                                                   &files, &overrides);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_TRUE(loaded->contains(0x91));
  EXPECT_EQ(loaded->at(0x91).at(0)[0], 5);
  EXPECT_EQ(loaded->at(0x91).at(1)[0], 7);
  EXPECT_EQ(loaded->at(0x91).at(448)[0], 3);
  ASSERT_TRUE(overrides.contains(0x91));
  ASSERT_TRUE(overrides.at(0x91).bg_palette_words.has_value());
  EXPECT_EQ((*overrides.at(0x91).bg_palette_words)[0x10 + 5], 0x03E0);
  EXPECT_EQ(overrides.at(0x91).display_words.at(2),
            (std::array<uint16_t, 4>{0x0400, 0x0400, 0x0800, 0x0801}));

  Rom rom;
  std::vector<uint8_t> data(0x200000, 0);
  data[OverworldCustomASMHasBeenApplied] = 3;
  for (int id = 0; id < kNumOverworldMaps; ++id) {
    data[kOverworldMapParentIdExpanded + id] = id;
  }
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  GameData game;
  game.graphics_buffer.resize(0x100000, 0);
  game.palette_groups.hud.AddPalette(
      gfx::SnesPalette(std::vector<gfx::SnesColor>(32)));
  game.palette_groups.overworld_main.AddPalette(
      gfx::SnesPalette(std::vector<gfx::SnesColor>(35)));
  game.palette_groups.overworld_animated.AddPalette(
      gfx::SnesPalette(std::vector<gfx::SnesColor>(14)));
  game.palette_groups.overworld_aux.AddPalette(
      gfx::SnesPalette(std::vector<gfx::SnesColor>(21)));
  game.palette_groups.sprites_aux3.AddPalette(
      gfx::SnesPalette(std::vector<gfx::SnesColor>(7)));

  const auto rom_before = game.graphics_buffer;
  const bool dirty_before = rom.dirty();

  OverworldMap map(0x91, &rom, &game);
  map.SetGraphicsPreview(loaded->at(0x91));
  map.SetGraphicsDisplayOverride(overrides.at(0x91));
  map.LoadAreaGraphics();
  ASSERT_TRUE(map.BuildTileset().ok());
  ASSERT_TRUE(map.LoadPalette().ok());

  std::vector<gfx::Tile16> defs(4);
  ASSERT_TRUE(map.BuildTiles16Gfx(defs, 4).ok());

  // Tile16 2 top-left quadrant uses word 0x0400 -> tile 0, palette row 1.
  // Tile16 2 sits at offset 2 * 0x10 in the 128px-wide blockset.
  const size_t tile2_base = 2 * 0x10;
  EXPECT_EQ(map.current_tile16_blockset()[tile2_base + 0x00], 0x10 + 5);
  EXPECT_EQ(map.current_tile16_blockset()[tile2_base + 0x400], 0x20 + 5);
  EXPECT_EQ(map.current_tile16_blockset()[tile2_base + 0x408], 0x20 + 7);
  EXPECT_EQ(map.current_palette()[0x10 + 5].snes(), 0x03E0);
  EXPECT_EQ(map.current_palette()[0x20 + 7].snes(), 0x7C00);
  EXPECT_EQ(game.graphics_buffer, rom_before);
  EXPECT_EQ(rom.dirty(), dirty_before);
}

TEST(OverworldGraphicsPreviewTest, ListOverworldGraphicsPreviewAssetsV1AndV2) {
  namespace fs = std::filesystem;
  const fs::path temp_root =
      fs::temp_directory_path() /
      ("yaze_preview_list_test_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directories(temp_root));
  struct Cleanup {
    fs::path dir;
    ~Cleanup() {
      std::error_code ec;
      fs::remove_all(dir, ec);
    }
  } cleanup{temp_root};

  auto empty_or = core::ListOverworldGraphicsPreviewAssets("");
  ASSERT_TRUE(empty_or.ok());
  EXPECT_TRUE(empty_or->empty());

  const nlohmann::json v1 = {{"schema_version", 1},
                             {"areas",
                              {{{"parent_map", 0xB0},
                                {"bg_character_base_word", 0x2000},
                                {"metadata_path", "regional/coast.json"},
                                {"transfers",
                                 {{{"path", "regional/lava.4bpp"},
                                   {"format", "snes4bpp"},
                                   {"vram_word_address", 0x4400},
                                   {"byte_count", 32}},
                                  {{"path", "regional/shared.4bpp"},
                                   {"format", "snes4bpp"},
                                   {"vram_word_address", 0x4500},
                                   {"byte_count", 32}}}}},
                               {{"parent_map", 0x36},
                                {"bg_character_base_word", 0x2000},
                                {"transfers",
                                 {{{"path", "regional/shared.4bpp"},
                                   {"format", "snes4bpp"},
                                   {"vram_word_address", 0x3000},
                                   {"byte_count", 32}},
                                  {{"path", "regional/redrock.4bpp"},
                                   {"format", "snes4bpp"},
                                   {"vram_word_address", 0x3100},
                                   {"byte_count", 32}}}}}}}};
  const fs::path v1_path = temp_root / "preview-v1.json";
  {
    std::ofstream out(v1_path);
    out << v1.dump();
  }

  auto v1_refs = core::ListOverworldGraphicsPreviewAssets(v1_path.string());
  ASSERT_TRUE(v1_refs.ok()) << v1_refs.status();
  ASSERT_EQ(v1_refs->size(), 3u);

  const fs::path expected_coast_meta =
      (temp_root / "regional/coast.json").lexically_normal();
  EXPECT_EQ((*v1_refs)[0].path,
            (temp_root / "regional/lava.4bpp").lexically_normal());
  EXPECT_EQ((*v1_refs)[0].parent_maps, (std::vector<int>{0xB0}));
  EXPECT_EQ((*v1_refs)[0].metadata_path, expected_coast_meta);

  EXPECT_EQ((*v1_refs)[1].path,
            (temp_root / "regional/redrock.4bpp").lexically_normal());
  EXPECT_EQ((*v1_refs)[1].parent_maps, (std::vector<int>{0x36}));
  EXPECT_TRUE((*v1_refs)[1].metadata_path.empty());

  EXPECT_EQ((*v1_refs)[2].path,
            (temp_root / "regional/shared.4bpp").lexically_normal());
  EXPECT_EQ((*v1_refs)[2].parent_maps, (std::vector<int>{0x36, 0xB0}));
  EXPECT_EQ((*v1_refs)[2].metadata_path, expected_coast_meta);

  const nlohmann::json v2 = {
      {"schema_version", 2},
      {"resources",
       {{"res.a",
         {{"path", "a.4bpp"},
          {"format", "snes4bpp"},
          {"byte_count", 32},
          {"sha256", std::string(64, '0')}}},
        {"res.b",
         {{"path", "b.4bpp"},
          {"format", "snes4bpp"},
          {"byte_count", 32},
          {"sha256", std::string(64, '0')}}}}},
      {"profiles",
       {{"p1",
         {{"bg_character_base_word", 0x2000},
          {"transfers",
           {{{"resource_id", "res.a"},
             {"byte_count", 32},
             {"vram_word_address", 0x2C00}},
            {{"resource_id", "res.b"},
             {"byte_count", 32},
             {"vram_word_address", 0x2C10}}}}}},
        {"p2",
         {{"bg_character_base_word", 0x2000},
          {"transfers",
           {{{"resource_id", "res.b"},
             {"byte_count", 32},
             {"vram_word_address", 0x2C00}}}}}}}},
      {"bindings",
       {{{"parent_maps", {0x38, 0x30}}, {"profile_id", "p1"}},
        {{"parent_maps", {0x32}}, {"profile_id", "p2"}}}}};
  const fs::path v2_path = temp_root / "preview-v2.json";
  {
    std::ofstream out(v2_path);
    out << v2.dump();
  }

  auto v2_refs = core::ListOverworldGraphicsPreviewAssets(v2_path.string());
  ASSERT_TRUE(v2_refs.ok()) << v2_refs.status();
  ASSERT_EQ(v2_refs->size(), 2u);
  EXPECT_EQ((*v2_refs)[0].path, (temp_root / "a.4bpp").lexically_normal());
  EXPECT_EQ((*v2_refs)[0].parent_maps, (std::vector<int>{0x30, 0x38}));
  EXPECT_EQ((*v2_refs)[1].path, (temp_root / "b.4bpp").lexically_normal());
  EXPECT_EQ((*v2_refs)[1].parent_maps, (std::vector<int>{0x30, 0x32, 0x38}));
}

struct ScopedTempDir {
  std::filesystem::path path;
  explicit ScopedTempDir(const std::string& tag) {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path() /
           (tag + "_" + std::to_string(stamp));
    std::filesystem::create_directories(path);
  }
  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void WriteFileBytes(const std::filesystem::path& path,
                    const std::vector<uint8_t>& bytes) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open()) << path;
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  ASSERT_TRUE(out.good()) << path;
}

void WriteFileText(const std::filesystem::path& path, const std::string& text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open()) << path;
  out << text;
  ASSERT_TRUE(out.good()) << path;
}

std::vector<uint8_t> BuildRev5OosowWithGfxSheets() {
  const auto sheet_rom = test::BuildGfxSheetTestRom();
  test::native_overworld::NativeDirectoryFixture fixture;
  fixture.bytes.resize(0x320000, 0);

  // Copy compressed GFX sheet pointer tables + payloads without colliding
  // with NativeDirectoryFixture ranges (0x58000, 0x60000, 0x130000, 0x147000).
  std::copy_n(sheet_rom.bytes.begin() + 0x4F80, 0x300,
              fixture.bytes.begin() + 0x4F80);
  std::copy(sheet_rom.bytes.begin() + test::GfxSheetTestRom::kSheetDataStart,
            sheet_rom.bytes.begin() + test::GfxSheetTestRom::kFreeStart,
            fixture.bytes.begin() + test::GfxSheetTestRom::kSheetDataStart);
  fixture.bytes[0x7FD9] = 1;  // US ROM version

  fixture.SeedNativeSpritePrefix();
  fixture.bytes[overworldItemsAddressBank] = 0x1C;
  fixture.Word(0xE0000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  fixture.AddPageTile16();

  // Seed distinct Tile16 definitions ($0001 and $0002), palette colors, and map
  // palette sets so Before/After bitmaps produce distinct non-black RGB pixels.
  const size_t t16_pc = fixture.Entry(400).pc_address;
  for (int q = 0; q < 4; ++q) {
    fixture.Word(t16_pc + 0 * 8 + q * 2, 0x0000);
    fixture.Word(t16_pc + 1 * 8 + q * 2, static_cast<uint16_t>(0x0801 + q));
    fixture.Word(t16_pc + 2 * 8 + q * 2, static_cast<uint16_t>(0x0802 + q));
  }
  auto seed_pal_words = [&](uint32_t base_pc, size_t count, uint16_t seed) {
    for (size_t i = 0; i < count; ++i) {
      const uint16_t color =
          static_cast<uint16_t>(((seed + i * 73u) & 0x7FFF) | 0x0421u);
      fixture.Word(base_pc + i * 2, color);
    }
  };
  seed_pal_words(0xDE604, 14 * 7, 0x1100);   // kOverworldPaletteAnimated
  seed_pal_words(0xDE6C8, 6 * 35, 0x2200);   // kOverworldPaletteMain
  seed_pal_words(0xDE86C, 20 * 21, 0x3300);  // kOverworldPaletteAux
  for (int set_id = 0; set_id < 0x1F; ++set_id) {
    const uint32_t ps_pc =
        kVersionConstantsMap.at(zelda3_version::US).kOverworldMapPaletteGroup +
        static_cast<uint32_t>(set_id * 4);
    fixture.bytes[ps_pc + 0] = 0x01;
    fixture.bytes[ps_pc + 1] = 0x02;
    fixture.bytes[ps_pc + 2] = 0x01;
    fixture.bytes[ps_pc + 3] = 0x00;
  }
  for (int map = 0; map < 192; ++map) {
    fixture.bytes[fixture.Entry(31).pc_address + map] = 0x02;
    if (map < kNumOverworldMaps) {
      fixture.bytes[kOverworldPalettesScreenToSetNew + map] = 0x02;
    }
  }
  fixture.Seal();
  return fixture.bytes;
}

TEST(
    OverworldGraphicsPreviewTest,
    RegionDiffDiscoverAndResolveHandlesSiblingBundlesWithoutGlobalSideEffects) {
  ScopedTempDir tmp("yaze_rd_disc");
  const auto live_dir = tmp.path / "Projects" / "Live.yazeproj";
  const auto sibling_dir = tmp.path / "Projects" / "Goron.yazeproj";
  const auto code_dir = tmp.path / "repos" / "oracle";
  const auto scratch_bundle =
      tmp.path / "repos" / "oracle-scratch" / "coast" / "Work.yazeproj";

  std::vector<uint8_t> dummy_rom(0x200000, 0);
  WriteFileBytes(live_dir / "live.sfc", dummy_rom);
  WriteFileText(live_dir / "Live.yaze",
                "[project]\nname=LiveProj\n"
                "[files]\nrom_filename=live.sfc\n"
                "code_folder=../../repos/oracle\n");

  WriteFileBytes(sibling_dir / "handoff.sfc", dummy_rom);
  WriteFileText(sibling_dir / "Goron.yaze",
                "[project]\nname=Goron\n"
                "[files]\nrom_filename=handoff.sfc\n");

  WriteFileBytes(scratch_bundle / "work.sfc", dummy_rom);
  WriteFileText(scratch_bundle / "Work.yaze",
                "[project]\nname=WorkCoast\n"
                "[files]\nrom_filename=work.sfc\n"
                "[labels]\noverworld_map_0x36=Custom Coast Guard\n");

  std::filesystem::create_directories(code_dir);

  project::YazeProject live_proj;
  ASSERT_TRUE(live_proj.Open((live_dir / "Live.yaze").string()).ok());
  Rom live_rom;
  ASSERT_TRUE(live_rom.LoadFromFile((live_dir / "live.sfc").string()).ok());

  const std::string label_before = GetOverworldMapLabel(0x36);

  const auto candidates =
      editor::region_diff::DiscoverHandoffSources(&live_proj, &live_rom);
  bool found_sibling = false;
  bool found_scratch = false;
  for (const auto& c : candidates) {
    EXPECT_NE(std::filesystem::weakly_canonical(c.path),
              std::filesystem::weakly_canonical(live_dir / "Live.yaze"));
    if (std::filesystem::weakly_canonical(c.path) ==
        std::filesystem::weakly_canonical(sibling_dir / "Goron.yaze")) {
      found_sibling = true;
    }
    if (std::filesystem::weakly_canonical(c.path) ==
        std::filesystem::weakly_canonical(scratch_bundle / "Work.yaze")) {
      found_scratch = true;
    }
  }
  EXPECT_TRUE(found_sibling);
  EXPECT_TRUE(found_scratch);

  // Resolving a handoff bundle via folder or .yaze path must not clobber global
  // ResourceLabelProvider state.
  auto resolved =
      editor::region_diff::ResolveHandoffSource(scratch_bundle.string());
  ASSERT_TRUE(resolved.ok()) << resolved.status();
  EXPECT_TRUE(resolved->is_project);
  EXPECT_EQ(std::filesystem::weakly_canonical(resolved->rom_path),
            std::filesystem::weakly_canonical(scratch_bundle / "work.sfc"));
  EXPECT_EQ(GetOverworldMapLabel(0x36), label_before);
}

TEST(OverworldGraphicsPreviewTest,
     RegionDiffMapsPalettesPreviewsAndSelectiveCherryPickPreservesIntegrity) {
  ScopedTempDir tmp("yaze_rd_pick");
  const auto live_dir = tmp.path / "Live.yazeproj";
  const auto work_dir = tmp.path / "Work.yazeproj";

  const std::vector<uint8_t> live_bytes = BuildRev5OosowWithGfxSheets();
  const std::string live_sha1 =
      util::ComputeSha1Hex(live_bytes.data(), live_bytes.size());

  WriteFileBytes(live_dir / "oos_live.sfc", live_bytes);
  WriteFileBytes(live_dir / "assets/graphics-preview/regional/map30.4bpp",
                 std::vector<uint8_t>(32, 0x10));
  WriteFileText(live_dir / "assets/graphics-preview/preview-v1.json", R"json({
  "schema_version": 1,
  "areas": [
    {
      "parent_map": 48,
      "bg_character_base_word": "0x2000",
      "transfers": [
        {
          "path": "regional/map30.4bpp",
          "format": "raw_4bpp",
          "source_offset": 0,
          "byte_count": 32,
          "vram_word_address": "0x2C00"
        }
      ]
    }
  ]
})json");

  const std::string common_addr_ini =
      "[feature_flags]\n"
      "experimental_page_tile16=true\n"
      "[rom_addresses]\n"
      "overworld_main_palette_extension_pc=0x22F400\n"
      "overworld_main_palette_extension_count=0x10\n"
      "overworld_main_palette_extension_abi=1\n"
      "overworld_aux_palette_extension_pc=0x22F900\n"
      "overworld_aux_palette_extension_count=0x20\n"
      "overworld_aux_palette_extension_abi=1\n"
      "overworld_palette_set_extension_pc=0x22FF20\n"
      "overworld_palette_set_extension_count=0x38\n"
      "overworld_palette_set_extension_abi=1\n";

  WriteFileText(live_dir / "Live.yaze",
                "[project]\nname=LiveOracle\n"
                "[rom]\nexpected_hash=" +
                    live_sha1 +
                    "\n"
                    "[files]\nrom_filename=oos_live.sfc\n"
                    "rom_backup_folder=backups\n"
                    "overworld_graphics_preview=assets/graphics-preview/"
                    "preview-v1.json\n" +
                    common_addr_ini);

  // Build handoff ROM from live bytes, mutating maps 0x36 (5 cells), 0x3E (3),
  // rev-5 page_tile16 on map 0x90, vanilla PalSets 0x05 & 0x06, Bank $45
  // tables, and OOSOW192 record 31 palette assignments on 0x36 & 0x3E.
  Rom work_rom;
  ASSERT_TRUE(work_rom.LoadFromData(live_bytes).ok());
  work_rom.EnableExperimentalPageTile16();
  {
    Overworld work_ow(&work_rom);
    ASSERT_TRUE(work_ow.Load(&work_rom).ok());

    auto paint_cells = [&](int map_id, int count, uint16_t tid) {
      const int world = map_id / kNumMapsPerWorld;
      const int local = map_id % kNumMapsPerWorld;
      const int sx = (local % 8) * 32;
      const int sy = (local / 8) * 32;
      auto& tiles = work_ow.GetMapTiles(world);
      for (int i = 0; i < count; ++i) {
        tiles[sx + i][sy + 1] = tid;
      }
    };
    paint_cells(0x36, 5, 0x0002);
    paint_cells(0x3E, 3, 0x0002);

    const std::array<uint16_t, 1> rev5_maps = {0x0090};
    const std::array<rom::NativePageTile16Definition, 1> rev5_defs = {
        rom::NativePageTile16Definition{
            0x0090, 0x0001, {0x0211, 0x0212, 0x0213, 0x0214}}};
    ASSERT_TRUE(work_ow.ImportPageTile16(rev5_maps, rev5_defs).ok());

    auto& flags = core::FeatureFlags::get().overworld;
    const bool prev_save_maps = flags.kSaveOverworldMaps;
    const bool prev_save_props = flags.kSaveOverworldProperties;
    flags.kSaveOverworldMaps = true;
    flags.kSaveOverworldProperties = false;
    const absl::Status save_status = work_ow.SaveNativeTerrain();
    flags.kSaveOverworldMaps = prev_save_maps;
    flags.kSaveOverworldProperties = prev_save_props;
    ASSERT_TRUE(save_status.ok()) << save_status;
  }

  auto& work_bytes = work_rom.mutable_vector();
  const uint32_t ps_base =
      kVersionConstantsMap.at(zelda3_version::US).kOverworldMapPaletteGroup;
  work_bytes[ps_base + 0x05 * 4 + 0] = 0x09;
  work_bytes[ps_base + 0x06 * 4 + 0] = 0x0A;
  // Bank $45 Main ext selector 0x06 (PC 0x22F400) and PalSet ext 0x1F
  // (PC 0x22FF20).
  work_bytes[0x22F400] = 0x34;
  work_bytes[0x22F401] = 0x12;
  work_bytes[0x22FF20] = 0x07;
  work_bytes[0x22FF21] = 0x08;
  work_bytes[0x22FF22] = 0x05;

  const auto work_lyra = work_rom.InspectLyraLayout();
  const auto rec31_it =
      std::find_if(work_lyra.entries.begin(), work_lyra.entries.end(),
                   [](const auto& e) { return e.id == 31; });
  ASSERT_NE(rec31_it, work_lyra.entries.end());
  work_bytes[rec31_it->pc_address + 0x36] = 0x05;
  work_bytes[rec31_it->pc_address + 0x3E] = 0x06;
  work_bytes[kOverworldPalettesScreenToSetNew + 0x36] = 0x05;
  work_bytes[kOverworldPalettesScreenToSetNew + 0x3E] = 0x06;

  auto resealed_work = rom::RefreshLyraLayoutCrcs(work_bytes);
  ASSERT_TRUE(resealed_work.ok()) << resealed_work.status();
  WriteFileBytes(work_dir / "oos_work.sfc", *resealed_work);
  WriteFileBytes(work_dir / "assets/graphics-preview/regional/map30.4bpp",
                 std::vector<uint8_t>(32, 0xAA));
  WriteFileBytes(work_dir / "assets/graphics-preview/regional/goron36.4bpp",
                 std::vector<uint8_t>(32, 0x11));
  WriteFileText(work_dir / "assets/graphics-preview/recovered-90/metadata.json",
                "{\"note\":\"goron page\"}");
  WriteFileBytes(work_dir / "assets/graphics-preview/recovered-90/helper.bin",
                 {0x01, 0x02, 0x03});
  WriteFileText(work_dir / "assets/graphics-preview/preview-v1.json", R"json({
  "schema_version": 1,
  "areas": [
    {
      "parent_map": 48,
      "bg_character_base_word": "0x2000",
      "transfers": [
        {
          "path": "regional/map30.4bpp",
          "format": "raw_4bpp",
          "source_offset": 0,
          "byte_count": 32,
          "vram_word_address": "0x2C00"
        }
      ]
    },
    {
      "parent_map": 54,
      "bg_character_base_word": "0x2000",
      "transfers": [
        {
          "path": "regional/goron36.4bpp",
          "format": "raw_4bpp",
          "source_offset": 0,
          "byte_count": 32,
          "vram_word_address": "0x2C00"
        }
      ]
    },
    {
      "parent_map": 144,
      "bg_character_base_word": "0x2000",
      "metadata_path": "recovered-90/metadata.json",
      "transfers": []
    }
  ]
})json");
  WriteFileText(work_dir / "Work.yaze",
                "[project]\nname=WorkCoast\n"
                "[files]\nrom_filename=oos_work.sfc\n"
                "overworld_graphics_preview=assets/graphics-preview/"
                "preview-v1.json\n" +
                    common_addr_ini);

  project::YazeProject live_project;
  ASSERT_TRUE(live_project.Open((live_dir / "Live.yaze").string()).ok());
  Rom live_rom;
  ASSERT_TRUE(live_rom.LoadFromFile((live_dir / "oos_live.sfc").string()).ok());
  live_rom.EnableExperimentalPageTile16();
  auto live_gd = std::make_unique<GameData>(&live_rom);
  ASSERT_TRUE(LoadGameData(live_rom, *live_gd).ok());

  auto report_or = editor::region_diff::ComputeRegionDiff(
      live_rom, &live_project, (work_dir / "Work.yaze").string());
  ASSERT_TRUE(report_or.ok()) << report_or.status();
  auto report = std::move(*report_or);

  auto find_map = [&](int id) -> editor::region_diff::ChangedMapDiff* {
    for (auto& m : report.changed_maps) {
      if (m.map_id == id)
        return &m;
    }
    return nullptr;
  };
  ASSERT_NE(find_map(0x36), nullptr);
  ASSERT_NE(find_map(0x3E), nullptr);
  ASSERT_NE(find_map(0x90), nullptr);
  EXPECT_EQ(find_map(0x36)->changed_tile16_cells, 5);
  EXPECT_EQ(find_map(0x3E)->changed_tile16_cells, 3);
  EXPECT_TRUE(find_map(0x90)->has_page_tile16_diff);

  // Verify Before/After RGBA bitmaps + diff highlight overlay.
  const int idx_36 =
      static_cast<int>(find_map(0x36) - report.changed_maps.data());
  auto bitmaps_or = editor::region_diff::BuildMapComparisonBitmaps(
      live_rom, &live_project, report, idx_36);
  ASSERT_TRUE(bitmaps_or.ok()) << bitmaps_or.status();
  EXPECT_EQ(bitmaps_or->width, 512);
  EXPECT_EQ(bitmaps_or->height, 512);
  EXPECT_EQ(bitmaps_or->live_rgba.size(), 512u * 512u * 4u);
  EXPECT_EQ(bitmaps_or->handoff_rgba.size(), 512u * 512u * 4u);
  EXPECT_NE(bitmaps_or->live_rgba, bitmaps_or->handoff_rgba);
  EXPECT_GT(bitmaps_or->diff_overlay_rgba[(16 * 512 + 0) * 4 + 3], 0);
  EXPECT_EQ(bitmaps_or->diff_overlay_rgba[(0 * 512 + 0) * 4 + 3], 0);

  // Reject empty selection cleanly before writing anything.
  EXPECT_EQ(editor::region_diff::ApplyCherryPickImport(
                &live_rom, &live_project, live_gd.get(), nullptr, report)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_FALSE(std::filesystem::exists(live_dir / "backups"));

  // Check ONLY: maps 0x36 & 0x90 (not 0x3E), PalSet 0x05 (not 0x06),
  // Bank $45 entries, Map 0x36 palette (not 0x3E), previews 0x36 & 0x90 (not 0x30).
  find_map(0x36)->selected = true;
  find_map(0x90)->selected = true;
  bool saw_b45_main = false;
  bool saw_b45_ps = false;
  for (auto& pal : report.changed_palettes) {
    if (pal.kind == editor::region_diff::PaletteChangeKind::kVanillaPalSet &&
        pal.id == 0x05) {
      pal.selected = true;
    } else if (pal.kind ==
                   editor::region_diff::PaletteChangeKind::kBank45Main &&
               pal.id == 0x06) {
      pal.selected = true;
      saw_b45_main = true;
    } else if (pal.kind ==
                   editor::region_diff::PaletteChangeKind::kBank45PalSet &&
               pal.id == 0x1F) {
      pal.selected = true;
      saw_b45_ps = true;
    } else if (pal.kind == editor::region_diff::PaletteChangeKind::
                               kMapPaletteAssignment &&
               pal.id == 0x36) {
      pal.selected = true;
    }
  }
  EXPECT_TRUE(saw_b45_main);
  EXPECT_TRUE(saw_b45_ps);

  bool saw_pv30 = false, saw_pv36 = false, saw_pv90 = false;
  for (auto& pv : report.changed_previews) {
    if (pv.parent_map == 0x30) {
      saw_pv30 = true;
    } else if (pv.parent_map == 0x36) {
      pv.selected = true;
      saw_pv36 = true;
    } else if (pv.parent_map == 0x90) {
      pv.selected = true;
      saw_pv90 = true;
    }
  }
  EXPECT_TRUE(saw_pv30);
  EXPECT_TRUE(saw_pv36);
  EXPECT_TRUE(saw_pv90);

  auto import_or = editor::region_diff::ApplyCherryPickImport(
      &live_rom, &live_project, live_gd.get(), nullptr, report);
  ASSERT_TRUE(import_or.ok()) << import_or.status();
  EXPECT_TRUE(import_or->rom_modified);
  EXPECT_TRUE(import_or->preview_modified);
  EXPECT_TRUE(import_or->crc_resealed);
  EXPECT_TRUE(import_or->project_hash_updated);
  EXPECT_EQ(import_or->maps_imported, 2);
  EXPECT_GE(import_or->palettes_imported, 4);
  EXPECT_EQ(import_or->previews_imported, 2);
  EXPECT_EQ(import_or->copied_asset_count, 3);  // goron36, metadata, helper

  // Backup file must match pre-import Live ROM bytes byte-for-byte.
  ASSERT_FALSE(import_or->backup_path.empty());
  ASSERT_TRUE(std::filesystem::exists(import_or->backup_path));
  EXPECT_EQ(util::ComputeFileSha1Hex(import_or->backup_path), live_sha1);

  // OOSOW192 CRCs must validate cleanly.
  auto crc_report = rom::CheckLyraLayoutCrcs(live_rom.data(), live_rom.size());
  ASSERT_TRUE(crc_report.ok()) << crc_report.status();
  EXPECT_FALSE(crc_report->stale());

  // project.yaze expected_hash updated to new ROM SHA-1.
  EXPECT_EQ(import_or->new_rom_sha1,
            util::ComputeSha1Hex(live_rom.data(), live_rom.size()));
  project::YazeProject reopened_proj;
  ASSERT_TRUE(reopened_proj.Open((live_dir / "Live.yaze").string()).ok());
  EXPECT_EQ(reopened_proj.rom_metadata.expected_hash, import_or->new_rom_sha1);

  // Selective isolation: 0x36 updated, 0x3E untouched, PalSet 0x05 updated,
  // PalSet 0x06 untouched, Map 0x36 record 31 + mirror updated, 0x3E untouched.
  Overworld verified_ow(&live_rom);
  ASSERT_TRUE(verified_ow.Load(&live_rom).ok());
  for (int i = 0; i < 5; ++i) {
    EXPECT_EQ(
        verified_ow.GetMapTiles(0)[(0x36 % 8) * 32 + i][(0x36 / 8) * 32 + 1],
        0x0002);
  }
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(
        verified_ow.GetMapTiles(0)[(0x3E % 8) * 32 + i][(0x3E / 8) * 32 + 1],
        0x0000);
  }
  EXPECT_FALSE(verified_ow.page_tile16().empty());
  EXPECT_EQ(live_rom.vector()[ps_base + 0x05 * 4], 0x09);
  EXPECT_EQ(live_rom.vector()[ps_base + 0x06 * 4], 0x01);
  EXPECT_EQ(live_rom.vector()[0x22F400], 0x34);
  EXPECT_EQ(live_rom.vector()[0x22FF20], 0x07);
  EXPECT_EQ(live_rom.vector()[kOverworldPalettesScreenToSetNew + 0x36], 0x05);
  EXPECT_EQ(live_rom.vector()[kOverworldPalettesScreenToSetNew + 0x3E], 0x02);

  // Preview companion files copied selectively without touching map 0x30.
  EXPECT_TRUE(std::filesystem::exists(
      live_dir / "assets/graphics-preview/regional/goron36.4bpp"));
  EXPECT_TRUE(std::filesystem::exists(
      live_dir / "assets/graphics-preview/recovered-90/helper.bin"));
  std::ifstream live30_in(
      live_dir / "assets/graphics-preview/regional/map30.4bpp",
      std::ios::binary);
  std::vector<uint8_t> live30_bytes((std::istreambuf_iterator<char>(live30_in)),
                                    std::istreambuf_iterator<char>());
  EXPECT_EQ(live30_bytes, std::vector<uint8_t>(32, 0x10));

  // Re-diffing shows only unchecked deltas left.
  auto after_or = editor::region_diff::ComputeRegionDiff(
      live_rom, &live_project, (work_dir / "Work.yaze").string());
  ASSERT_TRUE(after_or.ok()) << after_or.status();
  ASSERT_EQ(after_or->changed_maps.size(), 1u);
  EXPECT_EQ(after_or->changed_maps[0].map_id, 0x3E);
  ASSERT_EQ(after_or->changed_previews.size(), 1u);
  EXPECT_EQ(after_or->changed_previews[0].parent_map, 0x30);
}

std::vector<uint8_t> BuildMinimalZSv3OverworldRom() {
  std::vector<uint8_t> bytes(0x240000, 0);
  bytes[0x7FD9] = 1;
  bytes[OverworldCustomASMHasBeenApplied] = 0x03;

  auto put16 = [&](size_t pc, uint16_t val) {
    bytes[pc] = static_cast<uint8_t>(val);
    bytes[pc + 1] = static_cast<uint8_t>(val >> 8);
  };
  auto put24 = [&](size_t pc, uint32_t val) {
    put16(pc, static_cast<uint16_t>(val));
    bytes[pc + 2] = static_cast<uint8_t>(val >> 16);
  };
  const uint32_t snes_empty_lz =
      test::native_overworld::NativeDirectoryFixture::Snes(0x58000);
  bytes[0x58000] = 0xE4;
  bytes[0x58001] = 0xFF;
  bytes[0x58002] = 0x00;
  bytes[0x58003] = 0xFF;

  const auto& us = kVersionConstantsMap.at(zelda3_version::US);
  for (int m = 0; m < kNumOverworldMaps; ++m) {
    bytes[kOverworldMapParentIdExpanded + m] = static_cast<uint8_t>(m);
    bytes[kOverworldPalettesScreenToSetNew + m] = 0x01;
    put24(us.kCompressedAllMap32PointersHigh + m * 3, snes_empty_lz);
    put24(us.kCompressedAllMap32PointersLow + m * 3, snes_empty_lz);
    put16(0xDC2F9 + m * 2, 0x8000);
    put16(overworldSpritesBeginingExpanded + m * 2, 0xC881);
    put16(overworldSpritesZeldaExpanded + m * 2, 0xC881);
    put16(overworldSpritesAgahnimExpanded + m * 2, 0xC881);
  }
  put24(overworldItemsAddress, 0x1BC2F9);
  bytes[overworldItemsAddressBank] = 0x1C;
  put16(0xE0000, 0xFFFF);
  bytes[overworldSpritesDataStartExpanded] = 0xFF;
  return bytes;
}

TEST(OverworldGraphicsPreviewTest,
     RegionDiffSupportsZSv3RawRomFallbackPalSetsAndBank45) {
  ScopedTempDir tmp("yaze_rd_zsv3");
  std::vector<uint8_t> live_bytes = BuildMinimalZSv3OverworldRom();
  const uint32_t ps_base =
      kVersionConstantsMap.at(zelda3_version::US).kOverworldMapPaletteGroup;
  live_bytes[ps_base + 1 * 4] = 0x02;

  std::vector<uint8_t> src_bytes = live_bytes;
  src_bytes[ps_base + 1 * 4] = 0x0B;
  src_bytes[kOverworldPalettesScreenToSetNew + 0x10] = 0x03;
  src_bytes[0x22F420] = 0x7F;
  src_bytes[0x22F421] = 0x3E;

  const auto live_sfc = tmp.path / "live_zsv3.sfc";
  const auto src_sfc = tmp.path / "src_zsv3.sfc";
  WriteFileBytes(live_sfc, live_bytes);
  WriteFileBytes(src_sfc, src_bytes);

  Rom live_rom;
  ASSERT_TRUE(live_rom.LoadFromFile(live_sfc.string()).ok());

  auto report_or = editor::region_diff::ComputeRegionDiff(live_rom, nullptr,
                                                          src_sfc.string());
  ASSERT_TRUE(report_or.ok()) << report_or.status();
  auto report = std::move(*report_or);

  EXPECT_EQ(report.changed_palettes.size(), 3u);
  for (auto& pal : report.changed_palettes) {
    pal.selected = true;
  }

  auto import_or = editor::region_diff::ApplyCherryPickImport(
      &live_rom, nullptr, nullptr, nullptr, report);
  ASSERT_TRUE(import_or.ok()) << import_or.status();
  EXPECT_FALSE(import_or->crc_resealed);
  EXPECT_EQ(import_or->palettes_imported, 3);
  EXPECT_TRUE(std::filesystem::exists(import_or->backup_path));
  EXPECT_EQ(live_rom.vector()[ps_base + 1 * 4], 0x0B);
  EXPECT_EQ(live_rom.vector()[kOverworldPalettesScreenToSetNew + 0x10], 0x03);
  EXPECT_EQ(live_rom.vector()[0x22F420], 0x7F);
  EXPECT_EQ(live_rom.vector()[0x22F421], 0x3E);
}

TEST(OverworldGraphicsPreviewTest,
     DisplayWordsPreviewFallsBackToBaseTilesetForUnmappedTiles) {
  Rom rom;
  std::vector<uint8_t> data(0x200000, 0);
  data[OverworldCustomASMHasBeenApplied] = 3;
  for (int id = 0; id < kNumOverworldMaps; ++id) {
    data[kOverworldMapParentIdExpanded + id] = id;
  }
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  GameData game;
  game.graphics_buffer.resize(0x100000, 0);
  // Fill sheet 0x30 (loaded into BG slot 0, high palette half -> +8) with
  // pixel value 2 so ordinary character 0 decodes to low-nibble index 0x0A.
  std::fill_n(game.graphics_buffer.begin() + 0x30 * 0x1000, 0x1000, 2);

  OverworldMap map(0x90, &rom, &game);
  map.LoadAreaGraphics();
  *map.mutable_static_graphics(0) = 0x30;

  // Compacted 4bpp preview overwrites character 0 with pixel value 5.
  PreviewTile8 preview_chr{};
  preview_chr.fill(5);
  map.SetGraphicsPreview({{0, preview_chr}});

  // Only Tile16 #2 is remapped into the compacted preview layout.
  AreaGraphicsDisplayOverride display_override;
  display_override.display_words[2] = {0x0400, 0x0400, 0x0400, 0x0400};
  map.SetGraphicsDisplayOverride(display_override);

  ASSERT_TRUE(map.BuildTileset().ok());

  std::vector<gfx::Tile16> defs(4);
  // Unmapped Tile16 #0 points to ordinary character 0, palette row 2.
  defs[0].tiles_info[0] = gfx::TileInfo(0, 2, false, false, false);
  ASSERT_TRUE(map.BuildTiles16Gfx(defs, 4).ok());

  // Remapped Tile16 #2 reads the 4bpp preview pixel (row 1 + 5).
  EXPECT_EQ(map.current_tile16_blockset()[2 * 0x10], 0x10 + 5);
  // Unmapped Tile16 #0 falls back to the intact pre-preview 3bpp sheet
  // (row 2 + (2 + 8) = 0x2A), not the compacted preview character (0x25).
  EXPECT_EQ(map.current_tile16_blockset()[0], 0x20 + 0x0A);

  // Cached tileset path preserves the exact same fallback behavior.
  std::vector<uint8_t> cached_ordinary(0x10000, 0x8B);  // low nibble 0x0B
  map.UseCachedTileset(cached_ordinary);
  ASSERT_TRUE(map.BuildTiles16Gfx(defs, 4).ok());
  EXPECT_EQ(map.current_tile16_blockset()[2 * 0x10], 0x10 + 5);
  EXPECT_EQ(map.current_tile16_blockset()[0], 0x20 + 0x0B);

  // Without display_words (slot-preserving overlay), unmapped Tile16 #0 still
  // reads directly from the preview-overlaid current_gfx_.
  map.SetGraphicsDisplayOverride({});
  ASSERT_TRUE(map.BuildTileset().ok());
  ASSERT_TRUE(map.BuildTiles16Gfx(defs, 4).ok());
  EXPECT_EQ(map.current_tile16_blockset()[0], 0x20 + 5);
}

}  // namespace
}  // namespace yaze::zelda3
