#include "app/editor/graphics/sheet_browser_source_presentation.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_inventory.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

std::vector<uint8_t> MakeSheetPixels(uint8_t seed) {
  std::vector<uint8_t> pixels(128u * 32u, 0);
  for (size_t i = 0; i < pixels.size(); ++i) {
    pixels[i] = static_cast<uint8_t>((i + seed) & 0x07u);
  }
  return pixels;
}

std::vector<std::array<uint8_t, 4>> MakeTestPngPalette() {
  std::vector<std::array<uint8_t, 4>> pal(8);
  for (size_t i = 0; i < pal.size(); ++i) {
    const uint8_t v = static_cast<uint8_t>(i * 36);
    pal[i] = {v, v, v, static_cast<uint8_t>(i == 0 ? 0 : 255)};
  }
  return pal;
}

void WriteFileBytes(const fs::path& path, const std::string& bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

class TempProjectDir {
 public:
  explicit TempProjectDir(const char* prefix) {
    path_ = fs::temp_directory_path() /
            (std::string(prefix) +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::create_directories(path_, ec);
    auto canonical = fs::canonical(path_, ec);
    if (!ec) {
      path_ = canonical;
    }
  }
  ~TempProjectDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

TEST(SheetBrowserSourcePresentationTest,
     SpecMetadataIndexParsesIdentityWorldsAndMultiWorldEntries) {
  constexpr const char* kSpecJson = R"json({
    "schema_version": 2,
    "start": "0x40D000",
    "capacity": "0x3000",
    "encoding": "stored",
    "sheets": [
      {
        "sprite_sheet": "0x64",
        "source": "spr64.png",
        "base_sha256": "3623640415c99f2c920726c8ec0606b7f40b50bb75bc8e431c1544fd3225852c",
        "identity": true,
        "why": "Sprite 0x64 (global 0xD7) baseline identity PNG"
      },
      {
        "sprite_sheet": "0x40",
        "source": "spr40.txt",
        "base_sha256": "1111111111111111111111111111111111111111111111111111111111111111",
        "identity": false,
        "why": "Sprite 0x40 (global 0xB3) text-grid override"
      },
      {
        "global_sheet": "0xE6",
        "source": "docks/docks_gE6_slot5.txt",
        "decoded_sha256": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
        "worlds": [0, 2],
        "why": "W0/W2 docks text-grid sheet"
      },
      {
        "global_sheet": "0xE6",
        "source": "minish/oosg_w3_sheet_e6.png",
        "decoded_sha256": "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
        "worlds": [3],
        "why": "W3 minish dungeon PNG sheet"
      }
    ]
  })json";

  const auto index = SheetSourceSpecMetadataIndex::ParseSpecJson(kSpecJson);
  ASSERT_FALSE(index.empty());

  const auto* id_entry = index.Find(0xD7, "/repo/Data/graphics/spr64.png");
  ASSERT_NE(id_entry, nullptr);
  EXPECT_TRUE(id_entry->identity);
  EXPECT_FALSE(id_entry->is_global);
  EXPECT_EQ(id_entry->why, "Sprite 0x64 (global 0xD7) baseline identity PNG");

  const auto* txt_entry = index.Find(0xB3, "/repo/Data/graphics/spr40.txt");
  ASSERT_NE(txt_entry, nullptr);
  EXPECT_FALSE(txt_entry->identity);
  EXPECT_EQ(txt_entry->why, "Sprite 0x40 (global 0xB3) text-grid override");

  const auto* e6_w0 =
      index.Find(0xE6, "/repo/Data/graphics/docks/docks_gE6_slot5.txt", 0);
  ASSERT_NE(e6_w0, nullptr);
  EXPECT_EQ(e6_w0->why, "W0/W2 docks text-grid sheet");
  EXPECT_EQ(e6_w0->worlds, (std::vector<uint8_t>{0, 2}));

  const auto* e6_w3 =
      index.Find(0xE6, "/repo/Data/graphics/minish/oosg_w3_sheet_e6.png", 3);
  ASSERT_NE(e6_w3, nullptr);
  EXPECT_EQ(e6_w3->why, "W3 minish dungeon PNG sheet");
  EXPECT_EQ(e6_w3->worlds, (std::vector<uint8_t>{3}));
}

TEST(SheetBrowserSourcePresentationTest,
     WorldScopedOriginDistinguishesActivePlaneFromOtherWorlds) {
  TempProjectDir temp("yaze_sheet_browser_origin_");
  const fs::path gfx_dir = temp.path() / "Data" / "graphics";
  const fs::path spec_path = gfx_dir / "source_sprite_sheets.json";
  const fs::path project_path = temp.path() / "oracle.yaze";

  const auto px_e6_w02 = MakeSheetPixels(1);
  const auto px_e6_w3 = MakeSheetPixels(2);
  const auto px_df_all = MakeSheetPixels(3);
  const auto px_spr64 = MakeSheetPixels(4);
  const auto px_spr40 = MakeSheetPixels(5);

  const std::string txt_e6_w02 = core::GfxSheetSource::EncodeText(px_e6_w02);
  const auto png_e6_w3 =
      core::GfxSheetSource::EncodePng(px_e6_w3, MakeTestPngPalette());
  ASSERT_TRUE(png_e6_w3.ok()) << png_e6_w3.status();
  const std::string txt_df_all = core::GfxSheetSource::EncodeText(px_df_all);
  const auto png_spr64 =
      core::GfxSheetSource::EncodePng(px_spr64, MakeTestPngPalette());
  ASSERT_TRUE(png_spr64.ok()) << png_spr64.status();
  const std::string txt_spr40 = core::GfxSheetSource::EncodeText(px_spr40);

  WriteFileBytes(gfx_dir / "docks" / "docks_gE6_slot5.txt", txt_e6_w02);
  WriteFileBytes(gfx_dir / "minish" / "oosg_w3_sheet_e6.png", *png_e6_w3);
  WriteFileBytes(gfx_dir / "shared_df.txt", txt_df_all);
  WriteFileBytes(gfx_dir / "spr64.png", *png_spr64);
  WriteFileBytes(gfx_dir / "spr40.txt", txt_spr40);

  const std::string dummy_base_sha256(64, '0');
  Json spec = {
      {"schema_version", 2},
      {"start", "0x40D000"},
      {"capacity", "0x3000"},
      {"encoding", "stored"},
      {"sheets",
       Json::array({
           {{"sprite_sheet", "0x64"},
            {"source", "spr64.png"},
            {"base_sha256", dummy_base_sha256},
            {"identity", true},
            {"why", "Identity PNG sprite"}},
           {{"sprite_sheet", "0x40"},
            {"source", "spr40.txt"},
            {"base_sha256", dummy_base_sha256},
            {"identity", false},
            {"why", "Text sprite override"}},
           {{"global_sheet", "0xDF"},
            {"source", "shared_df.txt"},
            {"decoded_sha256", core::GfxSheetSource::DecodedSha256(px_df_all)},
            {"why", "Unscoped global sheet"}},
           {{"global_sheet", "0xE6"},
            {"source", "docks/docks_gE6_slot5.txt"},
            {"decoded_sha256", core::GfxSheetSource::DecodedSha256(px_e6_w02)},
            {"worlds", Json::array({0, 2})},
            {"why", "W0/W2 docks TXT"}},
           {{"global_sheet", "0xE6"},
            {"source", "minish/oosg_w3_sheet_e6.png"},
            {"decoded_sha256", core::GfxSheetSource::DecodedSha256(px_e6_w3)},
            {"worlds", Json::array({3})},
            {"why", "W3 minish PNG"}},
       })},
  };
  const std::string spec_text = spec.dump(2);
  WriteFileBytes(spec_path, spec_text);
  WriteFileBytes(project_path, "{}\n");

  project::YazeProject project;
  project.filepath = project_path.string();
  project.code_folder = temp.path().string();
  project.graphics_sheets.source_spec =
      "Data/graphics/source_sprite_sheets.json";
  project.graphics_sheets.source_spec_sha1 =
      core::GfxSheetSource::SpecSha1(spec_text);

  auto loaded = core::GfxSheetSource::Load(project);
  ASSERT_TRUE(loaded.ok()) << loaded.status();

  zelda3::GameData game_data;
  game_data.gfx_sheet_source = std::move(*loaded);
  const auto spec_index =
      SheetSourceSpecMetadataIndex::ParseSpecJson(spec_text);

  // World 3 sees the PNG entry for 0xE6, not W0/W2's TXT entry.
  const auto e6_w3 = ResolveSheetSourceOrigin(0xE6, &game_data,
                                              /*active_world=*/3, &spec_index);
  EXPECT_TRUE(e6_w3.is_source_backed_in_plane);
  EXPECT_FALSE(e6_w3.has_source_in_other_worlds);
  EXPECT_EQ(e6_w3.format, SheetSourceFormat::kPng);
  EXPECT_EQ(e6_w3.source_filename, "oosg_w3_sheet_e6.png");
  EXPECT_EQ(e6_w3.worlds, (std::vector<uint8_t>{3}));
  EXPECT_EQ(e6_w3.spec_why, "W3 minish PNG");

  // World 0 sees the TXT entry for 0xE6.
  const auto e6_w0 = ResolveSheetSourceOrigin(0xE6, &game_data,
                                              /*active_world=*/0, &spec_index);
  EXPECT_TRUE(e6_w0.is_source_backed_in_plane);
  EXPECT_EQ(e6_w0.format, SheetSourceFormat::kTextGrid);
  EXPECT_EQ(e6_w0.source_filename, "docks_gE6_slot5.txt");
  EXPECT_EQ(e6_w0.worlds, (std::vector<uint8_t>{0, 2}));
  EXPECT_EQ(e6_w0.spec_why, "W0/W2 docks TXT");

  // World 1 has NO source entry for 0xE6: must not claim source-backed!
  const auto e6_w1 = ResolveSheetSourceOrigin(0xE6, &game_data,
                                              /*active_world=*/1, &spec_index);
  EXPECT_FALSE(e6_w1.is_source_backed_in_plane);
  EXPECT_TRUE(e6_w1.has_source_in_other_worlds);
  EXPECT_EQ(e6_w1.format, SheetSourceFormat::kNone);
  EXPECT_EQ(e6_w1.other_source_worlds, (std::vector<uint8_t>{0, 2, 3}));

  // Unscoped 0xDF applies to World 1 too.
  const auto df_w1 = ResolveSheetSourceOrigin(0xDF, &game_data,
                                              /*active_world=*/1, &spec_index);
  EXPECT_TRUE(df_w1.is_source_backed_in_plane);
  EXPECT_EQ(df_w1.format, SheetSourceFormat::kTextGrid);

  // Legacy sprite sheets preserve identity vs override distinction.
  const auto spr64 = ResolveSheetSourceOrigin(0xD7, &game_data,
                                              /*active_world=*/3, &spec_index);
  EXPECT_TRUE(spr64.is_source_backed_in_plane);
  EXPECT_TRUE(spr64.is_identity_override);
  EXPECT_EQ(spr64.format, SheetSourceFormat::kPng);

  const auto spr40 = ResolveSheetSourceOrigin(0xB3, &game_data,
                                              /*active_world=*/3, &spec_index);
  EXPECT_TRUE(spr40.is_source_backed_in_plane);
  EXPECT_FALSE(spr40.is_identity_override);
  EXPECT_EQ(spr40.format, SheetSourceFormat::kTextGrid);
}

TEST(SheetBrowserSourcePresentationTest, RomSyncStateAndLoadedPixelFreshness) {
  const auto pixels = MakeSheetPixels(7);
  core::GfxSheetSource::Sheet row;
  row.path = "/repo/Data/graphics/spr39.png";
  row.pixels = pixels;
  row.is_global = false;
  row.is_png = true;

  zelda3::GameData game_data;
  game_data.gfx_sheet_source =
      core::GfxSheetSource::WithSheetsForTest({{0xAC, row}});

  const auto origin = ResolveSheetSourceOrigin(0xAC, &game_data);
  ASSERT_TRUE(origin.is_source_backed_in_plane);

  const std::string sha1 = ComputeSheet3bppSha1Short(pixels);
  ASSERT_EQ(sha1.size(), 12u);

  zelda3::GfxSheetInventoryEntry rom_entry;
  rom_entry.sha1 = sha1;
  EXPECT_EQ(EvaluateSheetRomSyncState(origin, sha1, &rom_entry),
            SheetRomSyncState::kMatchesRom);

  rom_entry.sha1 = "000000000000";
  EXPECT_EQ(EvaluateSheetRomSyncState(origin, sha1, &rom_entry),
            SheetRomSyncState::kDiffersFromRom);

  rom_entry.sha1.clear();
  EXPECT_EQ(EvaluateSheetRomSyncState(origin, sha1, &rom_entry),
            SheetRomSyncState::kSourceOnly);

  EXPECT_EQ(EvaluateSheetRomSyncState(origin, sha1, nullptr),
            SheetRomSyncState::kRomUnavailable);

  SheetSourceOrigin non_source;
  EXPECT_EQ(EvaluateSheetRomSyncState(non_source, sha1, &rom_entry),
            SheetRomSyncState::kNotApplicable);

  EXPECT_TRUE(LoadedPixelsMatchSource(origin, pixels));
  auto stale = pixels;
  stale[0] ^= 0x01u;
  EXPECT_FALSE(LoadedPixelsMatchSource(origin, stale));
}

TEST(SheetBrowserSourcePresentationTest,
     CardPresentationBadgesBppAndFallbackLabels) {
  SheetClassification cls;
  cls.category = SheetSemanticCategory::kSprite;
  cls.label = "Sprite";
  cls.short_badge = "SPR";
  cls.bpp_label = "3bpp Compressed";

  // 1. Source PNG matching ROM.
  SheetCardPresentationInput png_ok;
  png_ok.sheet_id = 0xAC;
  png_ok.classification = cls;
  png_ok.origin.is_source_backed_in_plane = true;
  png_ok.origin.format = SheetSourceFormat::kPng;
  png_ok.origin.source_filename = "spr39.png";
  png_ok.rom_sync = SheetRomSyncState::kMatchesRom;
  const auto card_ok = BuildSheetCardPresentation(png_ok);
  EXPECT_EQ(card_ok.id_text, "$AC");
  EXPECT_EQ(card_ok.bpp_text, "3bpp");
  EXPECT_EQ(card_ok.source_badge, "PNG");
  EXPECT_EQ(card_ok.source_tone, SheetCardBadgeTone::kAccent);
  EXPECT_TRUE(card_ok.state_badge.empty());
  EXPECT_EQ(card_ok.footer_label, "spr39.png");

  // 2. Source PNG differing from ROM.
  auto png_diff = png_ok;
  png_diff.rom_sync = SheetRomSyncState::kDiffersFromRom;
  const auto card_diff = BuildSheetCardPresentation(png_diff);
  EXPECT_EQ(card_diff.state_badge, "!=ROM");
  EXPECT_EQ(card_diff.state_tone, SheetCardBadgeTone::kWarning);

  // 3. Identity PNG differing from ROM escalates tone to error.
  auto id_diff = png_diff;
  id_diff.origin.is_identity_override = true;
  const auto card_id_diff = BuildSheetCardPresentation(id_diff);
  EXPECT_EQ(card_id_diff.source_badge, "PNG=ID");
  EXPECT_EQ(card_id_diff.source_tone, SheetCardBadgeTone::kInfo);
  EXPECT_EQ(card_id_diff.state_badge, "!=ROM");
  EXPECT_EQ(card_id_diff.state_tone, SheetCardBadgeTone::kError);

  // 4. Stale loaded pixels flagged before !=ROM.
  auto stale = png_diff;
  stale.loaded_pixels_match_source = false;
  const auto card_stale = BuildSheetCardPresentation(stale);
  EXPECT_EQ(card_stale.state_badge, "STALE");
  EXPECT_EQ(card_stale.state_tone, SheetCardBadgeTone::kWarning);

  // 5. Modified sheet shows * and MOD ahead of STALE/!=ROM.
  auto mod = stale;
  mod.is_modified = true;
  mod.sheet_label = "Custom Boss";
  const auto card_mod = BuildSheetCardPresentation(mod);
  EXPECT_EQ(card_mod.id_text, "$AC*");
  EXPECT_EQ(card_mod.state_badge, "MOD");
  EXPECT_EQ(card_mod.footer_label, "Custom Boss");

  // 6. Text-grid source-only sheet.
  auto txt_only = png_ok;
  txt_only.origin.format = SheetSourceFormat::kTextGrid;
  txt_only.origin.is_global = true;
  txt_only.origin.worlds = {0, 2};
  txt_only.active_world = 0;
  txt_only.rom_sync = SheetRomSyncState::kSourceOnly;
  const auto card_txt = BuildSheetCardPresentation(txt_only);
  EXPECT_EQ(card_txt.source_badge, "TXT");
  EXPECT_EQ(card_txt.state_badge, "NO ROM");
  EXPECT_EQ(card_txt.world_tag, "W0");

  // 7. Non-source sheet on active plane (even if source-backed in other worlds)
  // must show ROM, never SRC/PNG/TXT.
  SheetCardPresentationInput rom_plane;
  rom_plane.sheet_id = 0xE6;
  rom_plane.classification = cls;
  rom_plane.classification.bpp_label = "2bpp Uncompressed";
  rom_plane.origin.is_source_backed_in_plane = false;
  rom_plane.origin.has_source_in_other_worlds = true;
  rom_plane.origin.other_source_worlds = {0, 2, 3};
  rom_plane.active_world = 1;
  rom_plane.rom_reserved = true;
  const auto card_rom = BuildSheetCardPresentation(rom_plane);
  EXPECT_EQ(card_rom.source_badge, "ROM");
  EXPECT_EQ(card_rom.source_tone, SheetCardBadgeTone::kNeutral);
  EXPECT_EQ(card_rom.state_badge, "RES");
  EXPECT_EQ(card_rom.state_tone, SheetCardBadgeTone::kError);
  EXPECT_EQ(card_rom.bpp_text, "2bpp");
  EXPECT_EQ(card_rom.world_tag, "W1");
  EXPECT_EQ(card_rom.footer_label, "Sprite");
  EXPECT_NE(card_rom.provenance_summary.find("W0,W2,W3"), std::string::npos);

  auto base = rom_plane;
  base.rom_reserved = false;
  const auto clean = BuildSheetCardPresentation(base);
  EXPECT_EQ(clean.source_badge, "ROM");
  EXPECT_TRUE(clean.state_badge.empty());
  EXPECT_EQ(clean.world_tag, "W1");
  base.rom_flagged = true;
  const auto flagged = BuildSheetCardPresentation(base);
  EXPECT_EQ(flagged.source_badge, "ROM");
  EXPECT_EQ(flagged.state_badge, "ASK");
  base.is_modified = true;
  base.active_world.reset();
  const auto edited = BuildSheetCardPresentation(base);
  EXPECT_EQ(edited.source_badge, "ROM");
  EXPECT_EQ(edited.state_badge, "MOD");
  EXPECT_TRUE(edited.world_tag.empty());
  base.origin.has_source_in_other_worlds = false;
  base.origin.other_source_worlds.clear();
  EXPECT_TRUE(BuildSheetCardPresentation(base).source_badge.empty());

  // 8. 4bpp preview & raw 3bpp compact BPP labels.
  auto preview_4bpp = rom_plane;
  preview_4bpp.is_4bpp_preview = true;
  EXPECT_EQ(BuildSheetCardPresentation(preview_4bpp).bpp_text, "4bpp");

  auto raw_3bpp = rom_plane;
  raw_3bpp.classification.bpp_label = "3bpp Raw";
  EXPECT_EQ(BuildSheetCardPresentation(raw_3bpp).bpp_text, "3bppR");
}

}  // namespace
}  // namespace yaze::editor
