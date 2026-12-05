#include "core/overworld_graphics_preview.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>

#include "core/project.h"
#include "gtest/gtest.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"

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
