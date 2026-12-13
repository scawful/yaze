#include "zelda3/gfx_sheet_png.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_tile.h"
#include "cli/handlers/graphics/gfx_sheet_png_commands.h"
#include "core/project.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "util/indexed_png.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::test {
namespace {

util::PngImage Decode(const std::vector<uint8_t>& png) {
  auto image = util::DecodePng(png);
  EXPECT_TRUE(image.ok()) << image.status();
  return image.ok() ? *image : util::PngImage{};
}

util::PngImage SolidBlock(uint8_t index, int blocks_wide = 1) {
  util::PngImage image;
  image.width = 16 * blocks_wide;
  image.height = 16;
  image.indexed = true;
  image.indices.assign(image.width * image.height, index);
  image.palette.assign(8, {0, 0, 0, 255});
  return image;
}

TEST(GfxSheetPngTest, ExportThenImportIsIdentity) {
  const auto fixture = BuildGfxSheetTestRom();
  for (uint16_t sheet : {0x10, 0x55, 0xC8}) {
    SCOPED_TRACE(sheet);
    const auto& data = fixture.sheets.at(sheet);
    auto png =
        zelda3::ExportSheetBlocksPng(data, zelda3::GrayscaleSheetPalette());
    ASSERT_TRUE(png.ok()) << png.status();
    const auto image = Decode(*png);
    EXPECT_EQ(image.width, 128);
    EXPECT_EQ(image.height, 32);
    auto imported = zelda3::ImportSheetBlocksPng(
        data, image, 0, zelda3::GrayscaleSheetPalette());
    ASSERT_TRUE(imported.ok()) << imported.status();
    EXPECT_EQ(imported->snes_3bpp, data);
    EXPECT_TRUE(imported->changed_blocks.empty());
    EXPECT_TRUE(imported->changed_ranges.empty());
  }
}

TEST(GfxSheetPngTest, ImportedBlockKeepsSnesTileOrder) {
  const std::vector<uint8_t> blank(zelda3::kGfxSheet3bppBytes, 0x00);
  // One 16x16 block: left half index 1, right half index 2, bottom row 3.
  util::PngImage block = SolidBlock(1);
  for (int y = 0; y < 16; ++y) {
    for (int x = 8; x < 16; ++x) {
      block.indices[y * 16 + x] = 2;
    }
  }
  for (int x = 0; x < 16; ++x) {
    block.indices[15 * 16 + x] = 3;
  }
  auto imported = zelda3::ImportSheetBlocksPng(blank, block, 5,
                                               zelda3::GrayscaleSheetPalette());
  ASSERT_TRUE(imported.ok()) << imported.status();
  EXPECT_EQ(imported->changed_blocks, (std::vector<int>{5}));
  EXPECT_EQ(imported->changed_tiles, (std::vector<int>{10, 11, 26, 27}));

  // Export just that block again: same pixels come back.
  auto png = zelda3::ExportSheetBlocksPng(
      imported->snes_3bpp, zelda3::GrayscaleSheetPalette(), 5, 1);
  ASSERT_TRUE(png.ok());
  EXPECT_EQ(Decode(*png).indices, block.indices);

  // Two blocks side by side land in 5 and 6.
  auto pair = zelda3::ImportSheetBlocksPng(blank, SolidBlock(4, 2), 5,
                                           zelda3::GrayscaleSheetPalette());
  ASSERT_TRUE(pair.ok());
  EXPECT_EQ(pair->changed_blocks, (std::vector<int>{5, 6}));
  EXPECT_FALSE(zelda3::ImportSheetBlocksPng(blank, SolidBlock(4, 2), 15,
                                            zelda3::GrayscaleSheetPalette())
                   .ok());
}

TEST(GfxSheetPngTest, RejectsNineColorsInsteadOfClamping) {
  const std::vector<uint8_t> blank(zelda3::kGfxSheet3bppBytes, 0x00);
  util::PngImage image = SolidBlock(7);
  image.palette.assign(9, {0, 0, 0, 255});
  image.indices[3] = 8;
  image.indices[40] = 8;
  auto result = zelda3::ImportSheetBlocksPng(blank, image, 0,
                                             zelda3::GrayscaleSheetPalette());
  EXPECT_EQ(result.status().code(), absl::StatusCode::kInvalidArgument);
  const std::string message(result.status().message());
  EXPECT_NE(message.find("2 pixel(s)"), std::string::npos) << message;
  EXPECT_NE(message.find("(3,0) index 8"), std::string::npos) << message;
  EXPECT_NE(message.find("(8,2) index 8"), std::string::npos) << message;
}

TEST(GfxSheetPngTest, RgbPngsMapExactlyToThePaletteOrFail) {
  const std::vector<uint8_t> blank(zelda3::kGfxSheet3bppBytes, 0x00);
  const auto palette = zelda3::GrayscaleSheetPalette();
  util::PngImage image;
  image.width = image.height = 16;
  image.rgba.assign(16 * 16 * 4, 0);  // alpha 0 -> index 0
  for (int i = 0; i < 16; ++i) {
    std::copy(palette[5].begin(), palette[5].end(), image.rgba.begin() + i * 4);
    image.rgba[i * 4 + 3] = 255;
  }
  auto ok = zelda3::ImportSheetBlocksPng(blank, image, 0, palette);
  ASSERT_TRUE(ok.ok()) << ok.status();
  EXPECT_EQ(ok->changed_blocks, (std::vector<int>{0}));

  image.rgba[0] = 1;  // not a palette color
  auto bad = zelda3::ImportSheetBlocksPng(blank, image, 0, palette);
  EXPECT_FALSE(bad.ok());
  EXPECT_NE(std::string(bad.status().message()).find("(0,0) #01"),
            std::string::npos)
      << bad.status();
}

TEST(GfxSheetPngTest, WritingUnchangedPixelsLeavesTheRomAlone) {
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  auto result = zelda3::WriteGfxSheet(rom, 0x33, fixture.sheets.at(0x33), {});
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->placement, zelda3::GfxSheetPlacement::kInPlace);
  EXPECT_EQ(rom.vector(), fixture.bytes);
}

nlohmann::json RunCommand(cli::resources::CommandHandler& handler,
                          const std::vector<std::string>& args, Rom& rom,
                          absl::Status* status = nullptr) {
  std::string out;
  const absl::Status run = handler.Run(args, &rom, &out);
  if (status != nullptr) {
    *status = run;
  } else {
    EXPECT_TRUE(run.ok()) << run << out;
  }
  const auto brace = out.find('{');
  return brace == std::string::npos
             ? nlohmann::json()
             : nlohmann::json::parse(out.substr(brace), nullptr, false);
}

TEST(GfxSheetPngTest, HighHalfSheetsMatchVanillaLoadSpriteGraphics) {
  // usdasm LoadSpriteGraphics ($00:E590) sends spriteset values $52, $53,
  // $5A-$5C, $5E and $5F to the high-half 3bpp->4bpp expansion.
  std::vector<int> high;
  for (int sheet = 0; sheet < zelda3::kGfxSheetCount; ++sheet) {
    if (zelda3::IsHighHalfSpriteSheet(sheet))
      high.push_back(sheet);
  }
  EXPECT_EQ(high, (std::vector<int>{0xC5, 0xC6, 0xCD, 0xCE, 0xCF, 0xD1, 0xD2}));
}

TEST(GfxSheetPngCommandTest, RefusesJapaneseTableRoms) {
  // The fixture leaves $7FD9 = 0, which LoadGameData reads as a Japanese ROM
  // with other pointer tables; the gfx commands must not guess.
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto png_path = UniqueTempPath("sheet_jp", ".png");
  cli::GfxExportCommandHandler handler;
  std::string out;
  const absl::Status status = handler.Run(
      {"--sheet=0x20", "--png=" + png_path.string(), "--format=json"}, &rom,
      &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("Japanese"), std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(png_path));
}

TEST(GfxSheetPngCommandTest, DryRunShowsExactChangesAndWriteSavesACopy) {
  auto fixture = BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 0x01;  // US pointer tables, as the fixture uses
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto png_path = UniqueTempPath("sheet_edit", ".png");
  const auto out_path = UniqueTempPath("sheet_edit_out", ".sfc");

  cli::GfxExportCommandHandler exporter;
  RunCommand(exporter,
             {"--sheet=0x40", "--png=" + png_path.string(), "--format=json"},
             rom);
  // Paint block 9 of the exported PNG with index 6.
  auto png_bytes = util::ReadBinaryFile(png_path.string());
  ASSERT_TRUE(png_bytes.ok());
  auto image = Decode(*png_bytes);
  for (int y = 16; y < 32; ++y) {
    for (int x = 16; x < 32; ++x) {
      image.indices[y * 128 + x] = 6;
    }
  }
  std::vector<std::array<uint8_t, 4>> palette(8, {0, 0, 0, 255});
  ASSERT_TRUE(util::WriteBinaryFile(
                  png_path.string(),
                  *util::EncodeIndexedPng(128, 32, image.indices, palette))
                  .ok());

  cli::GfxImportCommandHandler importer;
  // Without registered free space a grown sheet cannot be written; the dry
  // run still previews the change and says why, and fails like the write.
  const auto diff_path = UniqueTempPath("sheet_edit_diff", ".png");
  absl::Status refused_status;
  const auto refused =
      RunCommand(importer,
                 {"--sheet=0x40", "--png=" + png_path.string(), "--dry-run",
                  "--diff-png=" + diff_path.string(), "--format=json"},
                 rom, &refused_status);
  EXPECT_EQ(refused_status.code(), absl::StatusCode::kFailedPrecondition)
      << refused_status;
  EXPECT_EQ(refused.value("mode", ""), "dry-run") << refused.dump(2);
  EXPECT_EQ(refused.value("changed_blocks", ""), "9") << refused.dump(2);
  EXPECT_TRUE(refused.contains("shared_by") && refused["shared_by"].is_object())
      << refused.dump(2);
  EXPECT_FALSE(refused.contains("shared_by_error")) << refused.dump(2);
  EXPECT_FALSE(refused.contains("palette_half"));

  // Diff image: before, after, then the changed pixels in index 8.
  const auto before_sheet = zelda3::ReadGfxSheetData(rom, 0x40);
  ASSERT_TRUE(before_sheet.ok());
  const auto before_pixels = gfx::SnesTo8bppSheet(*before_sheet, 3);
  const auto diff_bytes = util::ReadBinaryFile(diff_path.string());
  ASSERT_TRUE(diff_bytes.ok()) << diff_bytes.status();
  const auto diff = Decode(*diff_bytes);
  ASSERT_EQ(diff.width, 128);
  ASSERT_EQ(diff.height, 96);
  int highlighted = 0;
  for (int y = 0; y < 32; ++y) {
    for (int x = 0; x < 128; ++x) {
      const int i = y * 128 + x;
      const bool in_block9 = x >= 16 && x < 32 && y >= 16;
      const uint8_t before = before_pixels[i] & 0x07;
      const uint8_t after = in_block9 ? 6 : before;
      ASSERT_EQ(diff.indices[i], before) << x << "," << y;
      ASSERT_EQ(diff.indices[4096 + i], after) << x << "," << y;
      ASSERT_EQ(diff.indices[8192 + i], before != after ? 8 : 0)
          << x << "," << y;
      highlighted += before != after;
    }
  }
  EXPECT_GT(highlighted, 0);
  std::filesystem::remove(diff_path);
  EXPECT_NE(refused.value("write_status", "").find("free space"),
            std::string::npos)
      << refused.dump(2);
  EXPECT_NE(refused.value("hint", "").find("--project-context"),
            std::string::npos)
      << refused.dump(2);

  // A project whose manifest registers the fixture's free space.
  const auto project_dir = UniqueTempPath("gfx_import_project");
  std::filesystem::create_directories(project_dir);
  {
    std::ofstream manifest(project_dir / "manifest.json");
    manifest << R"json({"manifest_version":3,
      "graphics_sheet_regions":{"allocation_regions":[
        {"start":"0x1C8000","end":"0x1E8000"}]}})json";
    std::ofstream project_file(project_dir / "gfx.yaze");
    project_file << "[project]\nname=Gfx import\n\n[files]\n"
                    "hack_manifest_file=manifest.json\n";
  }
  const std::string project_arg =
      "--project-context=" + (project_dir / "gfx.yaze").string();
  // An output must never replace the other output or any command input.
  const auto project_path = project_dir / "gfx.yaze";
  const auto collision = project_dir / "collision.sfc";
  const std::vector<uint8_t> sentinel = {'k', 'e', 'e', 'p'};
  ASSERT_TRUE(util::WriteBinaryFile(collision.string(), sentinel).ok());
  const auto project_before = util::ReadBinaryFile(project_path.string());
  const auto png_before = util::ReadBinaryFile(png_path.string());
  ASSERT_TRUE(project_before.ok());
  ASSERT_TRUE(png_before.ok());
  std::vector<std::pair<std::filesystem::path, std::filesystem::path>> aliases =
      {{collision, collision},
       {out_path, project_path},
       {project_path, diff_path},
       {png_path, diff_path}};
  std::error_code link_error;
  const auto collision_link = project_dir / "collision-link.png";
  std::filesystem::create_hard_link(collision, collision_link, link_error);
  if (!link_error)
    aliases.emplace_back(collision, collision_link);
  link_error.clear();
  const auto project_link = project_dir / "project-link.png";
  std::filesystem::create_hard_link(project_path, project_link, link_error);
  if (!link_error)
    aliases.emplace_back(out_path, project_link);
  for (const auto& [output, diff] : aliases) {
    SCOPED_TRACE(output.string() + " / " + diff.string());
    absl::Status alias_status;
    RunCommand(importer,
               {"--sheet=0x40", "--png=" + png_path.string(), "--write",
                "--out=" + output.string(), "--diff-png=" + diff.string(),
                project_arg, "--format=json"},
               rom, &alias_status);
    EXPECT_EQ(alias_status.code(), absl::StatusCode::kInvalidArgument);
    const auto collision_after = util::ReadBinaryFile(collision.string());
    const auto project_after = util::ReadBinaryFile(project_path.string());
    const auto png_after = util::ReadBinaryFile(png_path.string());
    ASSERT_TRUE(collision_after.ok());
    ASSERT_TRUE(project_after.ok());
    ASSERT_TRUE(png_after.ok());
    EXPECT_EQ(*collision_after, sentinel);
    EXPECT_EQ(*project_after, *project_before);
    EXPECT_EQ(*png_after, *png_before);
    EXPECT_FALSE(std::filesystem::exists(out_path));
    EXPECT_FALSE(std::filesystem::exists(diff_path));
    EXPECT_EQ(rom.vector(), fixture.bytes);
  }
  // gfx-room-import refuses the same aliases before reading the room.
  cli::GfxRoomImportCommandHandler alias_room_importer;
  std::vector<std::filesystem::path> room_outputs = {png_path, project_path};
  if (std::filesystem::exists(project_link))
    room_outputs.push_back(project_link);
  for (const auto& output : room_outputs) {
    SCOPED_TRACE(output.string());
    absl::Status alias_status;
    RunCommand(alias_room_importer,
               {"--room=0", "--png=" + png_path.string(), "--write",
                "--out=" + output.string(), project_arg, "--format=json"},
               rom, &alias_status);
    EXPECT_EQ(alias_status.code(), absl::StatusCode::kInvalidArgument);
    EXPECT_NE(std::string(alias_status.message()).find("must differ"),
              std::string::npos)
        << alias_status;
    const auto project_after = util::ReadBinaryFile(project_path.string());
    const auto png_after = util::ReadBinaryFile(png_path.string());
    ASSERT_TRUE(project_after.ok());
    ASSERT_TRUE(png_after.ok());
    EXPECT_EQ(*project_after, *project_before);
    EXPECT_EQ(*png_after, *png_before);
    EXPECT_EQ(rom.vector(), fixture.bytes);
  }
  // --project and --manifest are not read; refusing them keeps a grown sheet
  // from being reported as having no free space when the manifest has some.
  for (const std::string& unread :
       {"--project=" + (project_dir / "gfx.yaze").string(),
        "--manifest=" + (project_dir / "manifest.json").string()}) {
    absl::Status unread_status;
    RunCommand(importer,
               {"--sheet=0x40", "--png=" + png_path.string(), "--dry-run",
                unread, "--format=json"},
               rom, &unread_status);
    EXPECT_EQ(unread_status.code(), absl::StatusCode::kInvalidArgument)
        << unread;
    EXPECT_NE(std::string(unread_status.message()).find("--project-context"),
              std::string::npos)
        << unread_status;
  }
  const auto dry = RunCommand(importer,
                              {"--sheet=0x40", "--png=" + png_path.string(),
                               "--dry-run", project_arg, "--format=json"},
                              rom);
  EXPECT_EQ(dry.value("changed_blocks", ""), "9") << dry.dump(2);
  EXPECT_EQ(dry.value("changed_tiles", 0), 4);
  EXPECT_EQ(dry.value("mode", ""), "dry-run");
  EXPECT_EQ(dry.value("write_status", ""), "ok");
  EXPECT_EQ(dry.value("placement", ""), "relocated") << dry.dump(2);
  EXPECT_FALSE(dry.contains("hint"));
  EXPECT_GT(dry.value("rom_bytes_changed", 0), 0);
  EXPECT_EQ(rom.vector(), fixture.bytes);  // dry run writes nothing

  absl::Status missing_out;
  RunCommand(importer,
             {"--sheet=0x40", "--png=" + png_path.string(), "--write"}, rom,
             &missing_out);
  EXPECT_FALSE(missing_out.ok());

  const auto written =
      RunCommand(importer,
                 {"--sheet=0x40", "--png=" + png_path.string(), "--write",
                  "--out=" + out_path.string(), project_arg, "--format=json"},
                 rom);
  EXPECT_EQ(written.value("mode", ""), "write") << written.dump(2);
  EXPECT_EQ(rom.vector(), fixture.bytes);  // the loaded ROM is untouched
  Rom saved;
  ASSERT_TRUE(saved.LoadFromFile(out_path.string()).ok());
  auto sheet = zelda3::ReadGfxSheetData(saved, 0x40);
  ASSERT_TRUE(sheet.ok());
  auto roundtrip = zelda3::ExportSheetBlocksPng(
      *sheet, zelda3::GrayscaleSheetPalette(), 9, 1);
  ASSERT_TRUE(roundtrip.ok());
  for (uint8_t value : Decode(*roundtrip).indices) {
    ASSERT_EQ(value, 6);
  }
  // Only sheet 0x40's own bytes (and no other sheet) changed.
  for (uint16_t other = 0; other < zelda3::kGfxSheetCount; ++other) {
    if (other != 0x40) {
      ASSERT_EQ(*zelda3::ReadGfxSheetData(saved, other),
                fixture.sheets.at(other))
          << other;
    }
  }
  // Read-only projects can still inspect a proposed edit, but cannot publish
  // a fresh ROM even though this path uses WriteBinaryFile rather than SaveToFile.
  {
    std::ofstream project_file(project_dir / "gfx.yaze", std::ios::app);
    project_file << "\n[rom]\nwrite_policy=read_only\n";
  }
  const auto readonly_dry =
      RunCommand(importer,
                 {"--sheet=0x40", "--png=" + png_path.string(), "--dry-run",
                  project_arg, "--format=json"},
                 rom);
  EXPECT_EQ(readonly_dry.value("mode", ""), "dry-run");
  const auto readonly_out = project_dir / "refused.sfc";
  absl::Status readonly_status;
  RunCommand(importer,
             {"--sheet=0x40", "--png=" + png_path.string(), "--write",
              "--out=" + readonly_out.string(), project_arg, "--format=json"},
             rom, &readonly_status);
  EXPECT_EQ(readonly_status.code(), absl::StatusCode::kPermissionDenied);
  EXPECT_FALSE(std::filesystem::exists(readonly_out));
  cli::GfxRoomImportCommandHandler room_importer;
  RunCommand(room_importer,
             {"--room=0", "--png=" + png_path.string(), "--write",
              "--out=" + readonly_out.string(), project_arg, "--format=json"},
             rom, &readonly_status);
  EXPECT_EQ(readonly_status.code(), absl::StatusCode::kPermissionDenied);
  EXPECT_FALSE(std::filesystem::exists(readonly_out));
  EXPECT_EQ(rom.vector(), fixture.bytes);
  std::filesystem::remove(png_path);
  std::filesystem::remove(out_path);
  std::filesystem::remove_all(project_dir);
}

// Sheet ids and rgb: palettes parse with yaze::util::ParseHexString (Ubuntu
// 22.04's Abseil has no SimpleHexAtoi). Colors must be exactly six hex digits.
TEST(GfxSheetPngCommandTest, ParsesHexSheetIdsAndRgbPalettes) {
  auto fixture = BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 0x01;  // US pointer tables
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto png_path = UniqueTempPath("sheet_rgb", ".png");
  const std::string colors =
      "#000000,#FF0000,#00FF00,#0000FF,#FFFF00,#00FFFF,#FF00FF,#FFFFFF";

  cli::GfxExportCommandHandler exporter;
  for (const std::string sheet : {"0x40", "$40", "64"}) {
    SCOPED_TRACE(sheet);
    const auto report =
        RunCommand(exporter,
                   {"--sheet=" + sheet, "--png=" + png_path.string(),
                    "--palette=rgb:" + colors, "--format=json"},
                   rom);
    EXPECT_EQ(report["sheet"], "0x40");
    EXPECT_EQ(report["palette"], colors);
  }

  for (const std::string bad : {"#0x1234", "#12345G", "#12345", "#-12345"}) {
    SCOPED_TRACE(bad);
    absl::Status status;
    RunCommand(exporter,
               {"--sheet=0x40", "--png=" + png_path.string(),
                "--palette=rgb:" + bad + colors.substr(7), "--format=json"},
               rom, &status);
    EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  }
  for (const std::string bad : {"0x", "$", "0x4G", "0x0x40"}) {
    SCOPED_TRACE(bad);
    absl::Status status;
    RunCommand(
        exporter,
        {"--sheet=" + bad, "--png=" + png_path.string(), "--format=json"}, rom,
        &status);
    EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  }
  std::filesystem::remove(png_path);
}

// Oracle ROM: export -> import identity for three real sheets (Stalfos,
// Farore, and a background sheet).
TEST(GfxSheetPngRomTest, OracleSheetsRoundTripThroughPng) {
  const char* env = std::getenv("YAZE_TEST_ROM_OOS");
  if (env == nullptr || !std::filesystem::exists(env)) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM";
  }
  std::ifstream file(env, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  for (uint16_t sheet : {0x92, 0xC8, 0x20}) {
    SCOPED_TRACE(sheet);
    auto data = zelda3::ReadGfxSheetData(rom, sheet);
    ASSERT_TRUE(data.ok());
    auto png =
        zelda3::ExportSheetBlocksPng(*data, zelda3::GrayscaleSheetPalette());
    ASSERT_TRUE(png.ok());
    auto imported = zelda3::ImportSheetBlocksPng(
        *data, Decode(*png), 0, zelda3::GrayscaleSheetPalette());
    ASSERT_TRUE(imported.ok()) << imported.status();
    EXPECT_EQ(imported->snes_3bpp, *data);
    Rom copy = rom;
    ASSERT_TRUE(
        zelda3::WriteGfxSheet(copy, sheet, imported->snes_3bpp, {}).ok());
    EXPECT_EQ(copy.vector(), rom.vector());
  }
}

// ---------------------------------------------------------------------------
// Room background sets
// ---------------------------------------------------------------------------

TEST(RoomBackgroundPngTest, StackedExportImportsBackUnchanged) {
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  zelda3::RoomBackgroundSet set;
  set.sheets = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x13, 113};  // 113 = 2bpp
  auto png = zelda3::ExportRoomBackgroundPng(rom, set,
                                             zelda3::GrayscaleSheetPalette());
  ASSERT_TRUE(png.ok()) << png.status();
  auto image = Decode(*png);
  EXPECT_EQ(image.width, 128);
  EXPECT_EQ(image.height, 256);
  auto unchanged = zelda3::ImportRoomBackgroundPng(
      rom, set, image, zelda3::GrayscaleSheetPalette());
  ASSERT_TRUE(unchanged.ok()) << unchanged.status();
  EXPECT_TRUE(unchanged->empty());

  // Paint block 2 of slot 1 (sheet 0x11): only that sheet changes.
  auto edited = image;
  for (int y = 32; y < 48; ++y) {
    for (int x = 32; x < 48; ++x) {
      edited.indices[y * 128 + x] = 5;
    }
  }
  auto one = zelda3::ImportRoomBackgroundPng(rom, set, edited,
                                             zelda3::GrayscaleSheetPalette());
  ASSERT_TRUE(one.ok()) << one.status();
  ASSERT_EQ(one->size(), 1u);
  EXPECT_EQ((*one)[0].sheet, 0x11);
  EXPECT_EQ((*one)[0].slots, (std::vector<int>{1}));
  EXPECT_EQ((*one)[0].result.changed_blocks, (std::vector<int>{2}));

  // Sheet 0x13 is in slots 3 and 6: editing only one copy is refused.
  auto conflict = image;
  conflict.indices[(3 * 32) * 128] = 7;
  EXPECT_FALSE(zelda3::ImportRoomBackgroundPng(rom, set, conflict,
                                               zelda3::GrayscaleSheetPalette())
                   .ok());
  // Editing both copies the same way is one import listing both slots.
  conflict.indices[(6 * 32) * 128] = 7;
  auto both = zelda3::ImportRoomBackgroundPng(rom, set, conflict,
                                              zelda3::GrayscaleSheetPalette());
  ASSERT_TRUE(both.ok()) << both.status();
  ASSERT_EQ(both->size(), 1u);
  EXPECT_EQ((*both)[0].slots, (std::vector<int>{3, 6}));

  // The 2bpp slot must stay as it was.
  auto twobpp = image;
  twobpp.indices[(7 * 32) * 128 + 5] = 3;
  EXPECT_FALSE(zelda3::ImportRoomBackgroundPng(rom, set, twobpp,
                                               zelda3::GrayscaleSheetPalette())
                   .ok());
  util::PngImage wrong_size = SolidBlock(1);
  EXPECT_FALSE(zelda3::ImportRoomBackgroundPng(rom, set, wrong_size,
                                               zelda3::GrayscaleSheetPalette())
                   .ok());
}

// The cheap resolver must pick the sheets Room::LoadRoomGraphics picks.
TEST(RoomBackgroundPngRomTest, ResolverMatchesRoomLoadRoomGraphics) {
  const char* env = std::getenv("YAZE_TEST_ROM_OOS");
  if (env == nullptr || !std::filesystem::exists(env)) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM";
  }
  std::ifstream file(env, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  zelda3::GameData data;
  zelda3::LoadOptions options;
  options.load_graphics = false;
  options.expand_rom = false;
  ASSERT_TRUE(zelda3::LoadGameData(rom, data, options).ok());

  const auto sets = zelda3::ResolveAllRoomBackgroundSets(rom, data);
  ASSERT_EQ(sets.size(), 296u);
  for (const auto& set : sets) {
    auto room = zelda3::LoadRoomHeaderFromRom(&rom, set.room);
    room.SetGameData(&data);
    room.LoadRoomGraphics();
    const auto blocks = room.blocks();
    for (int i = 0; i < 8; ++i) {
      ASSERT_EQ(set.sheets[i], blocks[i])
          << "room " << set.room << " slot " << i;
    }
  }

  // CLI: export room 0x88, flip one block of slot 3, dry-run the import.
  const auto png_path = UniqueTempPath("room88", ".png");
  cli::GfxRoomExportCommandHandler exporter;
  const auto exported = RunCommand(
      exporter, {"--room=0x88", "--png=" + png_path.string(), "--format=json"},
      rom);
  ASSERT_TRUE(exported.contains("slots")) << exported.dump(2);
  auto image = Decode(*util::ReadBinaryFile(png_path.string()));
  std::vector<std::array<uint8_t, 4>> palette(8, {0, 0, 0, 255});
  ASSERT_TRUE(util::WriteBinaryFile(
                  png_path.string(),
                  *util::EncodeIndexedPng(128, 256, image.indices, palette))
                  .ok());
  cli::GfxRoomImportCommandHandler importer;
  const auto unchanged =
      RunCommand(importer,
                 {"--room=0x88", "--png=" + png_path.string(), "--dry-run",
                  "--format=json"},
                 rom);
  EXPECT_EQ(unchanged.value("rom_bytes_changed", -1), 0) << unchanged.dump(2);
  EXPECT_TRUE(unchanged["sheets"].empty());

  std::vector<uint8_t> flipped = image.indices;
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      flipped[(96 + y) * 128 + x] = image.indices[(96 + 15 - y) * 128 + x];
    }
  }
  ASSERT_TRUE(
      util::WriteBinaryFile(png_path.string(),
                            *util::EncodeIndexedPng(128, 256, flipped, palette))
          .ok());
  const auto dry = RunCommand(importer,
                              {"--room=0x88", "--png=" + png_path.string(),
                               "--dry-run", "--format=json"},
                              rom);
  ASSERT_EQ(dry["sheets"].size(), 1u) << dry.dump(2);
  EXPECT_EQ(dry["sheets"][0]["sheet"],
            exported["slots"][3]["sheet"].get<std::string>());
  EXPECT_EQ(dry["sheets"][0]["changed_blocks"], nlohmann::json::array({0}));
  EXPECT_NE(dry.value("rooms_affected", "").find("088"), std::string::npos);
  std::filesystem::remove(png_path);
}

TEST(GfxSheetPngCommandTest, ExportRefusesAliasedPngAndMetadataBeforeWriting) {
  auto fixture = BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 1;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto path = UniqueTempPath("aliased_export", ".png");
  cli::GfxExportCommandHandler exporter;
  absl::Status status;
  RunCommand(
      exporter,
      {"--sheet=0x12", "--png=" + path.string(), "--json=" + path.string()},
      rom, &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_FALSE(std::filesystem::exists(path));
  EXPECT_EQ(rom.vector(), fixture.bytes);
}

class RoomSheetPaletteRomTest : public ::testing::TestWithParam<const char*> {
 protected:
  void SetUp() override {
    const char* path = std::getenv(GetParam());
    if (path == nullptr || !std::filesystem::exists(path)) {
      GTEST_SKIP() << "Set " << GetParam() << " to a disposable ROM";
    }
    ASSERT_TRUE(rom_.LoadFromFile(path).ok());
    zelda3::LoadOptions options;
    options.expand_rom = false;
    ASSERT_TRUE(zelda3::LoadGameData(rom_, data_, options).ok());
    directory_ = UniqueTempPath("room_palette", "");
    ASSERT_TRUE(std::filesystem::create_directory(directory_));
  }
  void TearDown() override {
    if (!directory_.empty())
      std::filesystem::remove_all(directory_);
  }
  Rom rom_;
  zelda3::GameData data_;
  std::filesystem::path directory_;
};

TEST_P(RoomSheetPaletteRomTest,
       ExportColorsMatchRenderedRoomsAndKeepRawIndices) {
  const auto before = rom_.vector();
  // Cave / adjacent cave / mine / alternate palette: compare the actual
  // prepared renderer's palette, not a second hand-written palette formula.
  for (int room_id : {0xE6, 0xE7, 0x89, 0x04}) {
    auto room = zelda3::LoadRoomFromRom(&rom_, room_id);
    room.SetGameData(&data_);
    room.PrepareForRender();
    for (int slot = 0; slot < 8; ++slot) {
      for (int row : {1, 2, 5}) {
        SCOPED_TRACE(::testing::Message()
                     << room_id << ":" << slot << ":" << row);
        auto context =
            zelda3::ResolveRoomSheetPalette(rom_, data_, room_id, slot, row);
        ASSERT_TRUE(context.ok()) << context.status();
        ASSERT_EQ(context->background.sheets[slot], room.blocks()[slot]);
        ASSERT_EQ(context->palette_offset, room.BackgroundPaletteOffset(slot));
        for (int index = 0; index < 8; ++index) {
          const int column =
              index == 0 ? 0 : index + room.BackgroundPaletteOffset(slot);
          const auto rgb = room.rendered_palette()[row * 16 + column];
          EXPECT_EQ(context->colors[index],
                    (zelda3::SheetColor{rgb.r, rgb.g, rgb.b}));
          EXPECT_EQ(context->cgram_indices[index], row * 16 + column);
        }
        const uint16_t sheet = context->background.sheets[slot];
        if (zelda3::GetGfxSheetStorageKind(sheet) ==
            zelda3::GfxSheetStorageKind::kCompressed2bpp)
          continue;
        const auto raw = zelda3::ReadGfxSheetData(rom_, sheet);
        ASSERT_TRUE(raw.ok()) << raw.status();
        auto png = zelda3::ExportSheetBlocksPng(*raw, context->colors);
        ASSERT_TRUE(png.ok()) << png.status();
        const auto image = Decode(*png);
        EXPECT_EQ(image.indices, gfx::SnesTo8bppSheet(*raw, 3));
        EXPECT_EQ(image.palette[0][3], 0);
        for (int index = 1; index < 8; ++index) {
          EXPECT_EQ(image.palette[index],
                    (std::array<uint8_t, 4>{context->colors[index][0],
                                            context->colors[index][1],
                                            context->colors[index][2], 255}));
        }
        auto imported =
            zelda3::ImportSheetBlocksPng(*raw, image, 0, context->colors);
        ASSERT_TRUE(imported.ok()) << imported.status();
        EXPECT_EQ(imported->snes_3bpp, *raw);
      }
    }
  }
  EXPECT_EQ(rom_.vector(), before);
}

TEST_P(RoomSheetPaletteRomTest, SpritePaletteHalvesMatchRoomCgram) {
  for (int room_id : {0x12, 0x89}) {
    auto room = zelda3::LoadRoomFromRom(&rom_, room_id);
    room.SetGameData(&data_);
    const auto cgram = zelda3::BuildDungeonSpriteRenderPalette(room, &data_);
    for (int row : {0, 5, 6}) {
      for (bool high : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << room_id << ":" << row << (high ? " high" : " low"));
        auto palette =
            zelda3::RoomSpriteSheetPalette(rom_, data_, room_id, row, high);
        ASSERT_TRUE(palette.ok()) << palette.status();
        for (int i = 0; i < 8; ++i) {
          const auto& color = cgram[(8 + row) * 16 + (high ? 8 : 0) + i];
          EXPECT_EQ((*palette)[i],
                    (zelda3::SheetColor{color.r, color.g, color.b}));
        }
      }
    }
  }
  // The CLI picks the half from the sheet.
  cli::GfxExportCommandHandler exporter;
  for (const auto& [sheet, half] :
       std::vector<std::pair<std::string, std::string>>{
           {"0xC5", "high (columns 8-15)"}, {"0xC4", "low (columns 0-7)"}}) {
    const auto png_path = directory_ / ("sprite" + sheet + ".png");
    const auto out =
        RunCommand(exporter,
                   {"--sheet=" + sheet, "--png=" + png_path.string(),
                    "--palette=room-sprite:0x12:5", "--format=json"},
                   rom_);
    EXPECT_EQ(out.value("palette_half", ""), half) << out.dump(2);
  }
}

TEST_P(RoomSheetPaletteRomTest, GroupSwitchChangesHalfAndRecordsFallback) {
  // Controlled entrance changes exercise both loader modes on real palettes.
  constexpr std::array<int, 8> uw = {8, 8, 8, 8, 0, 0, 0, 0};
  constexpr std::array<int, 8> ow = {8, 0, 0, 8, 8, 8, 0, 0};
  for (uint8_t main : {0x00, 0x20}) {
    data_.room_default_entrances[5] = {
        1, main, zelda3::RoomEntranceSource::kNeighbour, 4};
    for (int slot = 0; slot < 8; ++slot) {
      auto context = zelda3::ResolveRoomSheetPalette(rom_, data_, 5, slot, 2);
      ASSERT_TRUE(context.ok()) << context.status();
      EXPECT_EQ(context->palette_offset, (main == 0 ? uw : ow)[slot]);
      EXPECT_EQ(context->main.source,
                zelda3::RoomMainBlocksetSource::kInferredDefault);
      EXPECT_EQ(context->entrance.via_room, 4);
    }
  }
  data_.room_default_entrances[5].main_blockset = 0xFF;
  auto fallback = zelda3::ResolveRoomSheetPalette(rom_, data_, 5, 2, 2);
  ASSERT_TRUE(fallback.ok());
  EXPECT_EQ(fallback->main.source,
            zelda3::RoomMainBlocksetSource::kHeaderFallback);
  EXPECT_EQ(fallback->entrance.entrance_id, -1);
  for (const auto [slot, row] : {std::pair{-1, 2}, {8, 2}, {2, -1}, {2, 8}}) {
    EXPECT_FALSE(
        zelda3::ResolveRoomSheetPalette(rom_, data_, 5, slot, row).ok());
  }
}

TEST_P(RoomSheetPaletteRomTest, CliContextExportImportReopenAndBundle) {
  const auto before = rom_.vector();
  const auto context = zelda3::ResolveRoomSheetPalette(rom_, data_, 0xE6, 2, 2);
  ASSERT_TRUE(context.ok()) << context.status();
  const int sheet = context->background.sheets[2];
  const std::string sheet_arg = "--sheet=" + std::to_string(sheet);
  const std::string spec = "--palette=room-slot:0xE6:2:2";
  const auto png_path = directory_ / "sheet.png";
  const auto json_path = directory_ / "sheet.json";
  const auto output = directory_ / "reopened.sfc";
  cli::GfxExportCommandHandler exporter;
  const auto result = RunCommand(exporter,
                                 {sheet_arg, spec, "--png=" + png_path.string(),
                                  "--json=" + json_path.string()},
                                 rom_);
  ASSERT_TRUE(result.contains("room_context")) << result.dump();
  EXPECT_EQ(result["room_context"]["palette_half"], "right");
  EXPECT_EQ(result["room_context"]["raw_index_to_cgram"][6], 46);
  const auto sidecar_bytes = util::ReadBinaryFile(json_path.string());
  ASSERT_TRUE(sidecar_bytes.ok());
  const auto sidecar =
      nlohmann::json::parse(sidecar_bytes->begin(), sidecar_bytes->end());
  EXPECT_EQ(sidecar["room_context"], result["room_context"]);
  auto image = Decode(*util::ReadBinaryFile(png_path.string()));
  const auto original = zelda3::ReadGfxSheetData(rom_, sheet);
  ASSERT_TRUE(original.ok());
  // Exercise the real writer and a fresh ROM read, without changing a pixel.
  cli::GfxImportCommandHandler importer;
  auto imported = RunCommand(importer,
                             {sheet_arg, spec, "--png=" + png_path.string(),
                              "--write", "--out=" + output.string()},
                             rom_);
  EXPECT_EQ(imported.value("rom_bytes_changed", -1), 0) << imported.dump();
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(output.string()).ok());
  EXPECT_EQ(*zelda3::ReadGfxSheetData(reopened, sheet), *original);

  // CLI per-slot bundle colors and raw bytes must agree with the same room.
  cli::GfxRoomExportCommandHandler room_exporter;
  const auto bundle = directory_ / "bundle";
  const auto bundle_result = RunCommand(
      room_exporter, {"--room=0xE6", "--row=2", "--out-dir=" + bundle.string()},
      rom_);
  ASSERT_TRUE(bundle_result.contains("manifest")) << bundle_result.dump();
  ASSERT_EQ(bundle_result["manifest"]["slots"].size(), 8);
  for (const auto& entry : bundle_result["manifest"]["slots"]) {
    if (entry["status"] != "exported")
      continue;
    const auto path = bundle / entry["png"].get<std::string>();
    const auto decoded = Decode(*util::ReadBinaryFile(path.string()));
    const auto raw = zelda3::ReadGfxSheetData(rom_, entry["sheet"].get<int>());
    ASSERT_TRUE(raw.ok());
    EXPECT_EQ(decoded.indices, gfx::SnesTo8bppSheet(*raw, 3));
    for (int i = 0; i < 8; ++i) {
      EXPECT_EQ(decoded.palette[i][0], entry["colors_rgb"][i][0]);
      EXPECT_EQ(decoded.palette[i][1], entry["colors_rgb"][i][1]);
      EXPECT_EQ(decoded.palette[i][2], entry["colors_rgb"][i][2]);
    }
  }
  absl::Status refused;
  RunCommand(room_exporter, {"--room=0xE6", "--out-dir=" + bundle.string()},
             rom_, &refused);
  EXPECT_FALSE(refused.ok());
  EXPECT_TRUE(std::filesystem::exists(bundle / "manifest.json"));
  RunCommand(exporter,
             {"--sheet=" + std::to_string((sheet + 1) % 100), spec,
              "--png=" + (directory_ / "wrong.png").string()},
             rom_, &refused);
  EXPECT_EQ(refused.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_FALSE(std::filesystem::exists(directory_ / "wrong.png"));
  // Existing explicit left-half behavior remains available.
  const auto legacy =
      RunCommand(exporter,
                 {sheet_arg, "--palette=room-bg:0xE6:2",
                  "--png=" + (directory_ / "left.png").string()},
                 rom_);
  EXPECT_FALSE(legacy.contains("room_context"));
  EXPECT_EQ(rom_.vector(), before);
}

INSTANTIATE_TEST_SUITE_P(OracleAndVanilla, RoomSheetPaletteRomTest,
                         ::testing::Values("YAZE_TEST_ROM_OOS",
                                           "YAZE_TEST_ROM_VANILLA"));

TEST(GfxSheetPngCommandTest,
     PerWorldWindowExportAndImportIsolateWorldsAndFailClosed) {
  // 1. Non-OOSG ROM rejects --world and 0xDF+ sheets.
  {
    auto non_window = BuildGfxSheetTestRom();
    non_window.bytes[0x7FD9] = 0x01;
    Rom plain_rom;
    ASSERT_TRUE(plain_rom.LoadFromData(non_window.bytes).ok());
    cli::GfxExportCommandHandler exporter;
    absl::Status status;
    RunCommand(exporter,
               {"--sheet=0xF7", "--world=dw",
                "--png=" + UniqueTempPath("no_win", ".png").string()},
               plain_rom, &status);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  }

  // 2. OOSG ROM exports and imports DW sheet 0xF7 without altering LW sheet 0xF7.
  auto fixture = BuildWindowGfxSheetTestRom();
  const auto lw_orig = MakeTestSheetContents(0x701, zelda3::kGfxSheet3bppBytes);
  auto dw_orig = MakeTestSheetContents(0x702, zelda3::kGfxSheet3bppBytes);
  // Seed block 0 with incompressible noise so clearing/painting block 0
  // compresses smaller and fits cleanly in place without needing relocation.
  for (int tile : zelda3::GfxSheetBlockTiles(0)) {
    for (int i = 0; i < 24; ++i) {
      dw_orig[static_cast<size_t>(tile) * 24u + i] =
          static_cast<uint8_t>((tile * 53 + i * 97 + 19) & 0xFFu);
    }
  }
  uint32_t cursor = 0x2F0000u;
  cursor = StoreWindowCompressedSheet(fixture.bytes,
                                      zelda3::GfxSheetWindowWorld::kLightWorld,
                                      0xF7, cursor, lw_orig);
  StoreWindowCompressedSheet(fixture.bytes,
                             zelda3::GfxSheetWindowWorld::kDarkWorld, 0xF7,
                             cursor, dw_orig);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());

  const auto png_path = UniqueTempPath("win_dw_f7", ".png");
  const auto out_rom_path = UniqueTempPath("win_dw_f7_out", ".sfc");
  cli::GfxExportCommandHandler exporter;
  const auto exported = RunCommand(
      exporter, {"--sheet=0xF7", "--world=dw", "--png=" + png_path.string()},
      rom);
  EXPECT_EQ(exported.value("world", ""), "dw");

  auto png_bytes = util::ReadBinaryFile(png_path.string());
  ASSERT_TRUE(png_bytes.ok());
  auto image = Decode(*png_bytes);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      image.indices[y * 128 + x] = 5;
    }
  }
  std::vector<std::array<uint8_t, 4>> pal(8, {0, 0, 0, 255});
  ASSERT_TRUE(
      util::WriteBinaryFile(png_path.string(),
                            *util::EncodeIndexedPng(image.width, image.height,
                                                    image.indices, pal))
          .ok());

  cli::GfxImportCommandHandler importer;
  // Missing --world on 0xF7 fails closed.
  {
    absl::Status missing_world;
    RunCommand(importer,
               {"--sheet=0xF7", "--png=" + png_path.string(), "--dry-run"}, rom,
               &missing_world);
    EXPECT_EQ(missing_world.code(), absl::StatusCode::kInvalidArgument);
  }
  const auto import_res =
      RunCommand(importer,
                 {"--sheet=0xF7", "--world=dw", "--png=" + png_path.string(),
                  "--write", "--out=" + out_rom_path.string()},
                 rom);
  EXPECT_EQ(import_res.value("world", ""), "dw");
  EXPECT_EQ(import_res.value("write_status", ""), "ok");

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(out_rom_path.string()).ok());
  std::filesystem::remove(png_path);
  std::filesystem::remove(out_rom_path);
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(
                reopened, 0xF7, zelda3::GfxSheetWindowWorld::kLightWorld),
            lw_orig);
  EXPECT_NE(*zelda3::ReadGfxSheetDataForWorld(
                reopened, 0xF7, zelda3::GfxSheetWindowWorld::kDarkWorld),
            dw_orig);
}

TEST(GfxSheetPngCommandTest,
     Bank23OracleSheetsExportImportAndRoomBackgroundWithoutWindowHeader) {
  const auto fixture = BuildOracleGfxSheetTestRom();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());

  // Seed block 0 of sheet 0xDF with incompressible pixels so clearing block 0
  // fits cleanly in place without external free-space config.
  auto seeded = fixture.sheets.at(0xDF);
  for (int tile : zelda3::GfxSheetBlockTiles(0)) {
    for (int i = 0; i < 24; ++i) {
      seeded[static_cast<size_t>(tile) * 24u + i] =
          static_cast<uint8_t>((tile * 37 + i * 73 + 11) & 0xFFu);
    }
  }
  zelda3::GfxSheetWritePolicy policy;
  policy.allocation_regions.push_back({0x130000u, 0x140000u});
  ASSERT_TRUE(
      zelda3::WriteGfxSheetForWorld(rom, 0xDF, std::nullopt, seeded, policy)
          .ok());

  const auto png_path = UniqueTempPath("bank23_df", ".png");
  const auto out_rom_path = UniqueTempPath("bank23_df_out", ".sfc");
  cli::GfxExportCommandHandler exporter;
  RunCommand(exporter, {"--sheet=0xDF", "--png=" + png_path.string()}, rom);

  auto png_bytes = util::ReadBinaryFile(png_path.string());
  ASSERT_TRUE(png_bytes.ok());
  auto image = Decode(*png_bytes);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      image.indices[y * 128 + x] = 0;
    }
  }
  std::vector<std::array<uint8_t, 4>> pal(8, {0, 0, 0, 255});
  ASSERT_TRUE(
      util::WriteBinaryFile(png_path.string(),
                            *util::EncodeIndexedPng(image.width, image.height,
                                                    image.indices, pal))
          .ok());

  cli::GfxImportCommandHandler importer;
  const auto imported =
      RunCommand(importer,
                 {"--sheet=0xDF", "--png=" + png_path.string(), "--write",
                  "--out=" + out_rom_path.string()},
                 rom);
  EXPECT_EQ(imported.value("write_status", ""), "ok");

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(out_rom_path.string()).ok());
  std::filesystem::remove(png_path);
  std::filesystem::remove(out_rom_path);
  EXPECT_NE(*zelda3::ReadGfxSheetDataForWorld(reopened, 0xDF, std::nullopt),
            seeded);

  // Room background export also decodes 0xDF/0xFE sheets and leaves 0xFF blank.
  zelda3::RoomBackgroundSet set;
  set.sheets = {0xDF, 0xFE, 0xFF, 0x10, 0x10, 0x10, 0x10, 0x10};
  auto room_png = zelda3::ExportRoomBackgroundPng(
      reopened, set, zelda3::GrayscaleSheetPalette());
  ASSERT_TRUE(room_png.ok()) << room_png.status();
  const auto decoded_room = Decode(*room_png);
  EXPECT_EQ(decoded_room.width, 128);
  EXPECT_EQ(decoded_room.height, 256);
  EXPECT_EQ(decoded_room.indices[32 * 128], 0xFE & 7);
  EXPECT_EQ(decoded_room.indices[64 * 128], 0);
}

TEST(GfxSheetPngTest,
     CopySheetCharsRemapsPaletteBroadcastsAndPreservesUntouchedBytes) {
  const auto fixture = BuildOracleGfxSheetTestRom();
  // Sheet 0xFE has solid 3bpp pixel index 6 (0xFE & 7) in every char.
  const auto src = fixture.sheets.at(0xFE);
  const auto dst = fixture.sheets.at(0x48);

  // Broadcast single source char 0x20 -> chars 0x06 and 0x07 with index 6->5.
  auto copied =
      zelda3::CopySheetChars(src, dst, {0x20}, {0x06, 0x07}, {{6, 5}});
  ASSERT_TRUE(copied.ok()) << copied.status();
  EXPECT_TRUE(copied->untouched_bytes_preserved);
  EXPECT_EQ(copied->changed_chars, (std::vector<int>{6, 7}));
  EXPECT_EQ(copied->changed_blocks, (std::vector<int>{3}));
  for (int tile : {6, 7}) {
    const auto unpacked = gfx::UnpackBppTile(
        copied->snes_3bpp, static_cast<uint32_t>(tile) * 24u, 3);
    for (uint8_t px : unpacked.data) {
      EXPECT_EQ(px, 5);
    }
  }
  for (int tile = 0; tile < 64; ++tile) {
    if (tile == 6 || tile == 7) {
      continue;
    }
    const size_t begin = static_cast<size_t>(tile) * 24u;
    EXPECT_TRUE(std::equal(copied->snes_3bpp.begin() + begin,
                           copied->snes_3bpp.begin() + begin + 24u,
                           dst.begin() + begin))
        << "tile " << tile;
  }

  // Intra-sheet overlapping swap (0x06,0x07 -> 0x07,0x06) stays atomic.
  std::vector<uint8_t> seeded = dst;
  std::fill_n(seeded.begin() + 6 * 24, 24, 0x11);
  std::fill_n(seeded.begin() + 7 * 24, 24, 0x22);
  auto swapped = zelda3::CopySheetChars(seeded, seeded, {6, 7}, {7, 6});
  ASSERT_TRUE(swapped.ok()) << swapped.status();
  for (int i = 0; i < 24; ++i) {
    EXPECT_EQ(swapped->snes_3bpp[7 * 24 + i], 0x11);
    EXPECT_EQ(swapped->snes_3bpp[6 * 24 + i], 0x22);
  }
}

TEST(GfxSheetPngCommandTest,
     GfxCopyCharsCommandWritesExpandedDonorAndEnforcesReservedBlocks) {
  auto fixture = BuildOracleGfxSheetTestRom();
  // Sheet 0x48 blocks 1..15 stay incompressible so reducing size or keeping
  // size fits cleanly; seed chars 6/7 incompressible so remapped write shrinks.
  auto sheet48 = fixture.sheets.at(0x48);
  for (int tile : {6, 7}) {
    for (int i = 0; i < 24; ++i) {
      sheet48[static_cast<size_t>(tile) * 24u + i] =
          static_cast<uint8_t>((tile * 41 + i * 67 + 5) & 0xFFu);
    }
  }
  zelda3::GfxSheetWritePolicy seed_policy;
  seed_policy.allocation_regions.push_back({0x130000u, 0x140000u});
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  ASSERT_TRUE(zelda3::WriteGfxSheetForWorld(rom, 0x48, std::nullopt, sheet48,
                                            seed_policy)
                  .ok());

  const auto project_dir = UniqueTempPath("gfx_copy_chars_proj");
  std::filesystem::create_directories(project_dir);
  const auto project_path = project_dir / "copy.yaze";
  {
    std::ofstream manifest(project_dir / "manifest.json");
    manifest << R"json({"manifest_version":3,
      "graphics_sheet_regions":{"allocation_regions":[
        {"start":"0x130000","end":"0x140000"}]}})json";
    std::ofstream project_file(project_path);
    project_file << "[project]\nname=Copy chars\n\n[files]\n"
                    "hack_manifest_file=manifest.json\n\n"
                    "[graphics_sheets]\nreserved_blocks=0x48:0\n";
  }

  cli::GfxCopyCharsCommandHandler handler;
  const std::string project_arg = "--project-context=" + project_path.string();

  // Chars 0/1 belong to reserved block 0 on sheet 0x48 and must be refused.
  absl::Status reserved_status;
  const auto refused = RunCommand(
      handler,
      {"--from-sheet=0xFE", "--from-chars=0x20", "--to-sheet=0x48",
       "--to-chars=0x00,0x01", "--index-map=6:5", project_arg, "--dry-run"},
      rom, &reserved_status);
  EXPECT_EQ(reserved_status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(refused.value("write_status", "").find("reserved"),
            std::string::npos);

  // Chars 6/7 are in block 3 (unreserved); dry-run and write succeed with
  // literal-donor SHA-256 receipt fields.
  const auto dry = RunCommand(
      handler,
      {"--from-sheet=0xFE", "--from-chars=0x20", "--to-sheet=0x48",
       "--to-chars=0x06,0x07", "--index-map=6:5", project_arg, "--dry-run"},
      rom);
  EXPECT_EQ(dry.value("write_status", ""), "ok");
  EXPECT_TRUE(dry.value("changed", false));
  EXPECT_TRUE(dry.value("untouched_bytes_preserved", false));
  EXPECT_NE(dry.value("before_sha256", ""), dry.value("after_sha256", ""));
  ASSERT_TRUE(dry.contains("mappings") && dry["mappings"].size() == 2u);

  const auto out_rom = project_dir / "copied_out.sfc";
  const auto json_out = project_dir / "receipt.json";
  const auto written = RunCommand(
      handler,
      {"--from-sheet=0xFE", "--from-chars=0x20", "--to-sheet=0x48",
       "--to-chars=0x06,0x07", "--index-map=6:5", project_arg,
       "--json=" + json_out.string(), "--write", "--out=" + out_rom.string()},
      rom);
  EXPECT_EQ(written.value("write_status", ""), "ok");

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(out_rom.string()).ok());
  const auto after_48 =
      zelda3::ReadGfxSheetDataForWorld(reopened, 0x48, std::nullopt);
  ASSERT_TRUE(after_48.ok()) << after_48.status();
  for (int tile : {6, 7}) {
    const auto unpacked =
        gfx::UnpackBppTile(*after_48, static_cast<uint32_t>(tile) * 24u, 3);
    for (uint8_t px : unpacked.data) {
      EXPECT_EQ(px, 5);
    }
  }
  std::filesystem::remove_all(project_dir);
}

TEST(GfxSheetPngTest, CopySheetCharsRejectsBadArgumentsAndRemapsOnce) {
  const auto fixture = BuildOracleGfxSheetTestRom();
  const auto src = fixture.sheets.at(0xFE);  // solid pixel index 6
  const auto dst = fixture.sheets.at(0x48);
  const auto code = absl::StatusCode::kInvalidArgument;

  EXPECT_EQ(zelda3::CopySheetChars(src, dst, {}, {6}).status().code(), code);
  EXPECT_EQ(zelda3::CopySheetChars(src, dst, {0x20}, {}).status().code(), code);
  // Counts must be 1:N or N:N, never 2:3.
  EXPECT_EQ(
      zelda3::CopySheetChars(src, dst, {0x20, 0x21}, {6, 7, 8}).status().code(),
      code);
  // Out-of-range source / destination chars, including negative values.
  EXPECT_EQ(zelda3::CopySheetChars(src, dst, {0x40}, {6}).status().code(),
            code);
  EXPECT_EQ(zelda3::CopySheetChars(src, dst, {-1}, {6}).status().code(), code);
  EXPECT_EQ(zelda3::CopySheetChars(src, dst, {0x20}, {0x40}).status().code(),
            code);
  EXPECT_EQ(zelda3::CopySheetChars(src, dst, {0x20}, {-1}).status().code(),
            code);
  // A destination char may not be listed twice.
  EXPECT_EQ(zelda3::CopySheetChars(src, dst, {0x20}, {6, 6}).status().code(),
            code);
  // Index-map entries must be 0-7 and each source index may appear once.
  EXPECT_EQ(
      zelda3::CopySheetChars(src, dst, {0x20}, {6}, {{8, 0}}).status().code(),
      code);
  EXPECT_EQ(
      zelda3::CopySheetChars(src, dst, {0x20}, {6}, {{0, -1}}).status().code(),
      code);
  EXPECT_EQ(zelda3::CopySheetChars(src, dst, {0x20}, {6}, {{1, 2}, {1, 3}})
                .status()
                .code(),
            code);
  // Sheets must be exactly 0x600 bytes.
  EXPECT_EQ(zelda3::CopySheetChars(std::vector<uint8_t>(0x5FF), dst, {0}, {6})
                .status()
                .code(),
            code);
  EXPECT_EQ(zelda3::CopySheetChars(src, std::vector<uint8_t>(0x601), {0}, {6})
                .status()
                .code(),
            code);

  // The remap is a single simultaneous lookup: 6:5 and 5:4 do not chain.
  auto once = zelda3::CopySheetChars(src, dst, {0x20}, {6}, {{6, 5}, {5, 4}});
  ASSERT_TRUE(once.ok()) << once.status();
  for (uint8_t px : gfx::UnpackBppTile(once->snes_3bpp, 6 * 24u, 3).data) {
    EXPECT_EQ(px, 5);
  }
  // Indices without a mapping are kept as they are.
  auto kept = zelda3::CopySheetChars(src, dst, {0x20}, {6}, {{1, 2}});
  ASSERT_TRUE(kept.ok()) << kept.status();
  for (uint8_t px : gfx::UnpackBppTile(kept->snes_3bpp, 6 * 24u, 3).data) {
    EXPECT_EQ(px, 6);
  }
  // Copying a char onto an identical char changes nothing.
  auto noop = zelda3::CopySheetChars(dst, dst, {3}, {3});
  ASSERT_TRUE(noop.ok()) << noop.status();
  EXPECT_TRUE(noop->changed_chars.empty());
  EXPECT_TRUE(noop->changed_blocks.empty());
  EXPECT_EQ(noop->snes_3bpp, dst);
}

TEST(GfxSheetPngCommandTest, GfxCopyCharsCommandRefusesBadFlagsAndAliasedOut) {
  const auto fixture = BuildOracleGfxSheetTestRom();
  const auto dir = UniqueTempPath("gfx_copy_chars_flags");
  std::filesystem::create_directories(dir);
  const auto rom_path = dir / "input.sfc";
  ASSERT_TRUE(util::WriteBinaryFile(rom_path.string(), fixture.bytes).ok());
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path.string()).ok());

  cli::GfxCopyCharsCommandHandler handler;
  const std::vector<std::string> base = {"--from-sheet=0xFE",
                                         "--from-chars=0x20", "--to-sheet=0x48",
                                         "--to-chars=0x06"};
  auto with = [&](std::vector<std::string> extra) {
    auto args = base;
    args.insert(args.end(), extra.begin(), extra.end());
    return args;
  };
  auto code_of = [&](const std::vector<std::string>& args) {
    absl::Status status;
    RunCommand(handler, args, rom, &status);
    return status.code();
  };

  // Exactly one of --dry-run / --write; --write needs --out.
  EXPECT_EQ(code_of(base), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(code_of(with(
                {"--dry-run", "--write", "--out=" + (dir / "o.sfc").string()})),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(code_of(with({"--write"})), absl::StatusCode::kInvalidArgument);
  // A required flag missing.
  EXPECT_EQ(code_of({"--from-sheet=0xFE", "--from-chars=0x20",
                     "--to-sheet=0x48", "--dry-run"}),
            absl::StatusCode::kInvalidArgument);
  // Sheet ids beyond the usable range (0xFF is the sentinel row) and bad chars.
  EXPECT_FALSE(code_of({"--from-sheet=0xFF", "--from-chars=0x20",
                        "--to-sheet=0x48", "--to-chars=0x06", "--dry-run"}) ==
               absl::StatusCode::kOk);
  EXPECT_FALSE(code_of({"--from-sheet=0xFE", "--from-chars=0x20",
                        "--to-sheet=0x100", "--to-chars=0x06", "--dry-run"}) ==
               absl::StatusCode::kOk);
  EXPECT_EQ(
      code_of({"--from-sheet=0xFE", "--from-chars=0x20,0x21", "--to-sheet=0x48",
               "--to-chars=0x06,0x07,0x08", "--dry-run"}),
      absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(code_of({"--from-sheet=0xFE", "--from-chars=0x20",
                     "--to-sheet=0x48", "--to-chars=0x06,0x06", "--dry-run"}),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(code_of(with({"--index-map=6:9", "--dry-run"})),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(code_of(with({"--index-map=6:5,6:4", "--dry-run"})),
            absl::StatusCode::kInvalidArgument);
  // --from-world needs a per-world window header, which this ROM lacks.
  EXPECT_FALSE(code_of(with({"--from-world=dw", "--dry-run"})) ==
               absl::StatusCode::kOk);

  // --out may never be the input ROM; the input stays byte-identical.
  EXPECT_FALSE(code_of(with({"--write", "--out=" + rom_path.string()})) ==
               absl::StatusCode::kOk);
  auto after = util::ReadBinaryFile(rom_path.string());
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(*after, fixture.bytes);

  // --diff-png writes a decodable indexed PNG on a dry run and the ROM stays
  // untouched.
  const auto diff_path = dir / "diff.png";
  const auto dry =
      RunCommand(handler,
                 with({"--index-map=6:5", "--diff-png=" + diff_path.string(),
                       "--dry-run"}),
                 rom);
  EXPECT_EQ(dry.value("write_status", ""), "ok");
  auto diff_bytes = util::ReadBinaryFile(diff_path.string());
  ASSERT_TRUE(diff_bytes.ok());
  EXPECT_TRUE(util::DecodePng(*diff_bytes).ok());
  EXPECT_EQ(rom.vector(), fixture.bytes);
  std::filesystem::remove_all(dir);
}

TEST(GfxSheetPngCommandTest, GfxCopyCharsCommandRelocatesGrownSheetOnly) {
  // Copying noisy chars into a solid, tightly compressed expanded sheet grows
  // its stream, so the write must relocate it into the project's allocation
  // region and touch nothing but that region and the sheet's own pointer row.
  const auto fixture = BuildOracleGfxSheetTestRom();
  const auto dir = UniqueTempPath("gfx_copy_chars_reloc");
  std::filesystem::create_directories(dir);
  const auto project_path = dir / "reloc.yaze";
  {
    // Manifest regions are SNES LoROM addresses: $26:8000-$28:8000 is PC
    // 0x130000-0x140000, which the fixture leaves free. (A PC value here is
    // not a mapped address, so the project silently loads no manifest.)
    std::ofstream manifest(dir / "manifest.json");
    manifest << R"json({"manifest_version":3,
      "graphics_sheet_regions":{"allocation_regions":[
        {"start":"0x268000","end":"0x288000"}]}})json";
    std::ofstream project_file(project_path);
    project_file << "[project]\nname=Reloc\n\n[files]\n"
                    "hack_manifest_file=manifest.json\n";
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto before_fe = fixture.sheets.at(0xFE);
  const auto donor = fixture.sheets.at(0x48);  // chars 6/7 are noise

  cli::GfxCopyCharsCommandHandler handler;
  const auto out_rom = dir / "out.sfc";
  const auto written = RunCommand(
      handler,
      {"--from-sheet=0x48", "--from-chars=0x06,0x07", "--to-sheet=0xFE",
       "--to-chars=0x00,0x01", "--project-context=" + project_path.string(),
       "--write", "--out=" + out_rom.string()},
      rom);
  EXPECT_EQ(written.value("write_status", ""), "ok");
  EXPECT_EQ(written.value("placement", ""), "relocated");
  EXPECT_TRUE(written.value("untouched_bytes_preserved", false));

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(out_rom.string()).ok());
  const auto after_fe =
      zelda3::ReadGfxSheetDataForWorld(reopened, 0xFE, std::nullopt);
  ASSERT_TRUE(after_fe.ok()) << after_fe.status();
  for (int tile = 0; tile < 64; ++tile) {
    const size_t begin = static_cast<size_t>(tile) * 24u;
    const auto& expected = tile < 2 ? donor : before_fe;
    const size_t expected_begin = tile < 2 ? (6u + tile) * 24u : begin;
    EXPECT_TRUE(std::equal(after_fe->begin() + begin,
                           after_fe->begin() + begin + 24u,
                           expected.begin() + expected_begin))
        << "tile " << tile;
  }
  // Source sheet and every other sheet still decode to their original bytes.
  for (const auto& [sheet, expected] : fixture.sheets) {
    if (sheet == 0xFE || sheet > 0xFE) {
      continue;
    }
    auto read = zelda3::ReadGfxSheetDataForWorld(reopened, sheet, std::nullopt);
    ASSERT_TRUE(read.ok()) << "sheet 0x" << std::hex << sheet;
    EXPECT_EQ(*read, expected) << "sheet 0x" << std::hex << sheet;
  }
  // Byte-level footprint: only the allocation region and sheet 0xFE's pointer
  // row (bank/high/low) may differ from the input.
  const auto tables = OracleGfxSheetTables();
  const std::set<uint32_t> pointer_row = {
      tables.bank + 0xFE, tables.high + 0xFE, tables.low + 0xFE};
  ASSERT_EQ(reopened.vector().size(), fixture.bytes.size());
  size_t changed_outside = 0;
  size_t changed_inside = 0;
  for (size_t i = 0; i < fixture.bytes.size(); ++i) {
    if (reopened.vector()[i] == fixture.bytes[i]) {
      continue;
    }
    if (i >= 0x130000 && i < 0x140000) {
      ++changed_inside;
    } else if (pointer_row.count(static_cast<uint32_t>(i)) == 0) {
      ++changed_outside;
      ADD_FAILURE() << "unexpected byte change at PC 0x" << std::hex << i;
    }
  }
  EXPECT_EQ(changed_outside, 0u);
  EXPECT_GT(changed_inside, 0u);
  std::filesystem::remove_all(dir);
}

// ---------------------------------------------------------------------------
// Donor remap (--remap-to-palette)
// ---------------------------------------------------------------------------

std::vector<zelda3::SheetColor> RemapTestRow() {
  return {{0x00, 0x00, 0x00}, {0xF8, 0x00, 0x00}, {0x00, 0xF8, 0x00},
          {0x00, 0x00, 0xF8}, {0xF8, 0xF8, 0x00}, {0x00, 0xF8, 0xF8},
          {0xF8, 0x00, 0xF8}, {0xF8, 0xF8, 0xF8}};
}

// RGBA donor: every pixel slightly off one of the row's opaque colors, so
// it only imports through the nearest-color remap.
util::PngImage NearMissDonor(int width, int height, int colors = 7) {
  util::PngImage image;
  image.width = width;
  image.height = height;
  image.rgba.assign(static_cast<size_t>(width) * height * 4, 0);
  const auto row = RemapTestRow();
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      uint8_t* p = &image.rgba[(static_cast<size_t>(y) * width + x) * 4];
      const auto& c = row[1 + (x / 2 + y) % colors];
      p[0] = static_cast<uint8_t>(c[0] == 0 ? 6 : c[0] - 6);
      p[1] = c[1];
      p[2] = c[2];
      p[3] = 255;
    }
  }
  return image;
}

TEST(GfxSheetPngTest, RemapMapsDonorColorsToNearestRowColor) {
  // Six base colors, so the near-black pixel below is tile 0's seventh.
  auto donor = NearMissDonor(16, 16, 6);
  donor.rgba[3] = 0;  // pixel (0,0) transparent
  // A near-black opaque pixel must not become transparent index 0.
  donor.rgba[4] = donor.rgba[5] = donor.rgba[6] = 0x08;
  const auto row = RemapTestRow();
  // #080808's nearest row color is index 1, which tile 0's near-red pixels
  // already use: tile 0 fits the budget (7 colors) but would merge two donor
  // colors, so it is refused by default and listed as collapsed.
  auto remapped = zelda3::RemapPngToPalette(donor, row);
  ASSERT_TRUE(remapped.ok()) << remapped.status();
  EXPECT_TRUE(remapped->refused);
  EXPECT_TRUE(remapped->image.indices.empty());
  EXPECT_TRUE(remapped->over_budget.empty());
  EXPECT_EQ(remapped->collapsed, (std::vector<int>{0}));
  EXPECT_TRUE(remapped->tiles[0].collapsed);
  EXPECT_FALSE(remapped->tiles[0].over_budget);
  EXPECT_EQ(remapped->tiles[0].source_colors, 7);
  EXPECT_EQ(remapped->tiles[0].used_indices, 6);
  EXPECT_EQ(remapped->tiles[0].merged_colors, 1);
  EXPECT_FALSE(remapped->tiles[1].collapsed);
  // Preview outlines the collapsed (within budget) tile orange.
  auto collapsed_preview =
      zelda3::ExportPaletteRemapPreviewPng(donor, row, *remapped, {}, 1);
  ASSERT_TRUE(collapsed_preview.ok()) << collapsed_preview.status();
  const auto collapsed_image = Decode(*collapsed_preview);
  EXPECT_EQ(collapsed_image.rgba[0], 0xFF);
  EXPECT_EQ(collapsed_image.rgba[1], 0x80);
  EXPECT_EQ(collapsed_image.rgba[2], 0x00);

  zelda3::PaletteRemapOptions merge;
  merge.merge_over_budget = true;
  remapped = zelda3::RemapPngToPalette(donor, row, merge);
  ASSERT_TRUE(remapped.ok()) << remapped.status();
  ASSERT_FALSE(remapped->refused);
  EXPECT_TRUE(remapped->over_budget.empty());
  EXPECT_EQ(remapped->collapsed, (std::vector<int>{0}));
  ASSERT_EQ(remapped->tiles.size(), 4u);
  EXPECT_EQ(remapped->colors_available, 7);
  EXPECT_EQ(remapped->image.indices[0], 0);
  EXPECT_EQ(remapped->image.indices[1], 1);  // ties keep the lowest index
  EXPECT_EQ(remapped->image.indices[2], 2);
  EXPECT_EQ(remapped->max_error, 240);  // #080808 -> #F80000
  EXPECT_EQ(remapped->tiles[0].opaque_pixels, 63);
  EXPECT_GT(remapped->mean_error, 0.0);
  EXPECT_EQ(remapped->image.palette.size(), 8u);
  EXPECT_EQ(remapped->image.palette[0][3], 0);

  // The remapped image is a legal gfx-import input.
  const std::vector<uint8_t> blank(zelda3::kGfxSheet3bppBytes, 0x00);
  zelda3::SheetPalette sheet_palette;
  std::copy(row.begin(), row.end(), sheet_palette.begin());
  auto imported =
      zelda3::ImportSheetBlocksPng(blank, remapped->image, 3, sheet_palette);
  ASSERT_TRUE(imported.ok()) << imported.status();
  EXPECT_EQ(imported->changed_blocks, (std::vector<int>{3}));

  // A 4bpp row is accepted; other sizes are not.
  std::vector<zelda3::SheetColor> row16(16, {0x10, 0x10, 0x10});
  EXPECT_TRUE(zelda3::RemapPngToPalette(donor, row16).ok());
  EXPECT_FALSE(zelda3::RemapPngToPalette(donor, {{0, 0, 0}}).ok());
  donor.width = 12;
  EXPECT_FALSE(zelda3::RemapPngToPalette(donor, row).ok());
}

TEST(GfxSheetPngTest, RemapRefusesTilesWithMoreColorsThanTheRow) {
  auto donor = NearMissDonor(16, 8);
  // Tile 1 (x 8-15) gets 9 distinct opaque colors; differences below one
  // SNES step (8) would not count, so use steps of 16.
  for (int k = 0; k < 9; ++k) {
    uint8_t* p = &donor.rgba[(8 + k % 8 + (k / 8) * 16) * 4];
    p[0] = p[1] = p[2] = static_cast<uint8_t>(16 * (k + 1));
  }
  // Two colors one BGR555 step apart count once in tile 0.
  donor.rgba[0] = 0xF0;
  donor.rgba[4] = 0xF4;
  const auto row = RemapTestRow();
  auto refused = zelda3::RemapPngToPalette(donor, row);
  ASSERT_TRUE(refused.ok()) << refused.status();
  EXPECT_TRUE(refused->refused);
  EXPECT_TRUE(refused->image.indices.empty());
  EXPECT_EQ(refused->over_budget, (std::vector<int>{1}));
  // Over budget implies collapsed; tile 0's one-step reds count once.
  EXPECT_EQ(refused->collapsed, (std::vector<int>{1}));
  EXPECT_FALSE(refused->tiles[0].collapsed);
  EXPECT_FALSE(refused->tiles[0].over_budget);
  EXPECT_LE(refused->tiles[0].source_colors, 7);
  EXPECT_GT(refused->tiles[1].source_colors, 7);
  EXPECT_EQ(refused->tiles[1].x, 8);

  zelda3::PaletteRemapOptions merge;
  merge.merge_over_budget = true;
  auto merged = zelda3::RemapPngToPalette(donor, row, merge);
  ASSERT_TRUE(merged.ok());
  EXPECT_FALSE(merged->refused);
  EXPECT_EQ(merged->over_budget, (std::vector<int>{1}));
  EXPECT_EQ(merged->image.indices.size(), 16u * 8u);

  // Preview: donor | remapped | error, at 2x, over-budget tile outlined.
  auto preview =
      zelda3::ExportPaletteRemapPreviewPng(donor, row, *refused, {}, 2);
  ASSERT_TRUE(preview.ok()) << preview.status();
  const auto image = Decode(*preview);
  EXPECT_EQ(image.width, 16 * 2 * 3 + 8);
  EXPECT_EQ(image.height, 16);
  EXPECT_FALSE(image.indexed);
  const uint8_t* outline = &image.rgba[(8 * 2) * 4];  // tile 1, top-left
  EXPECT_EQ(outline[0], 0xFF);
  EXPECT_EQ(outline[1], 0x00);
  EXPECT_EQ(outline[2], 0xFF);
}

TEST(GfxSheetPngTest, CropPngKeepsIndexedPaletteAndRejectsOutOfBounds) {
  util::PngImage image = SolidBlock(2, 2);
  image.indices[1 * 32 + 17] = 5;
  auto crop = zelda3::CropPng(image, {16, 16, 16, 16});
  EXPECT_FALSE(crop.ok());  // only 16 rows tall
  crop = zelda3::CropPng(image, {16, 0, 16, 16});
  ASSERT_TRUE(crop.ok()) << crop.status();
  EXPECT_TRUE(crop->indexed);
  EXPECT_EQ(crop->palette.size(), image.palette.size());
  EXPECT_EQ(crop->indices[1 * 16 + 1], 5);
}

TEST(GfxSheetPngCommandTest, RemapToPaletteImportsADonorCropAndReadsBack) {
  auto fixture = BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 0x01;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto dir = UniqueTempPath("gfx_remap");
  std::filesystem::create_directories(dir);
  // 40x24 donor; the crop at (8,8) is one 16x16 block.
  auto donor = NearMissDonor(40, 24);
  const auto donor_path = dir / "donor.png";
  ASSERT_TRUE(util::WriteBinaryFile(
                  donor_path.string(),
                  *util::EncodeRgbaPng(donor.width, donor.height, donor.rgba))
                  .ok());
  const auto row = RemapTestRow();
  std::string rgb = "--remap-to-palette=rgb:";
  for (size_t i = 0; i < 8; ++i) {
    const auto& c = row[i];
    rgb += absl::StrFormat("%s#%02X%02X%02X", i ? "," : "", c[0], c[1], c[2]);
  }
  {
    std::ofstream manifest(dir / "manifest.json");
    manifest << R"json({"manifest_version":3,
      "graphics_sheet_regions":{"allocation_regions":[
        {"start":"0x1C8000","end":"0x1E8000"}]}})json";
    std::ofstream project_file(dir / "gfx.yaze");
    project_file << "[project]\nname=Gfx remap\n\n[files]\n"
                    "hack_manifest_file=manifest.json\n";
  }
  const std::string project_arg =
      "--project-context=" + (dir / "gfx.yaze").string();
  cli::GfxImportCommandHandler importer;

  // Without the remap, the donor's off-palette colors are refused.
  absl::Status plain_status;
  RunCommand(
      importer,
      {"--sheet=0x40", "--png=" + donor_path.string(), "--src-rect=8,8,16,16",
       "--dry-run", project_arg, "--format=json"},
      rom, &plain_status);
  EXPECT_EQ(plain_status.code(), absl::StatusCode::kInvalidArgument)
      << plain_status;

  // Remap-only flags need --remap-to-palette; --palette conflicts with it.
  absl::Status flag_status;
  RunCommand(importer,
             {"--sheet=0x40", "--png=" + donor_path.string(), "--report",
              "--dry-run", "--format=json"},
             rom, &flag_status);
  EXPECT_EQ(flag_status.code(), absl::StatusCode::kInvalidArgument);
  RunCommand(importer,
             {"--sheet=0x40", "--png=" + donor_path.string(), rgb,
              "--palette=gray", "--dry-run", "--format=json"},
             rom, &flag_status);
  EXPECT_EQ(flag_status.code(), absl::StatusCode::kInvalidArgument);

  const auto preview_path = dir / "preview.png";
  const auto dry = RunCommand(
      importer,
      {"--sheet=0x40", "--png=" + donor_path.string(), "--src-rect=8,8,16,16",
       "--block=2", rgb, "--report", "--remap-preview=" + preview_path.string(),
       "--preview-scale=2", "--dry-run", project_arg, "--format=json"},
      rom);
  ASSERT_TRUE(dry.contains("remap")) << dry.dump(2);
  const auto& remap = dry["remap"];
  EXPECT_FALSE(remap.value("refused", true));
  EXPECT_EQ(remap.value("over_budget_count", -1), 0);
  EXPECT_EQ(remap.value("collapsed_count", -1), 0);
  EXPECT_EQ(remap.value("tiles", 0), 4);
  EXPECT_EQ(remap.value("max_error", 0), 6);
  ASSERT_EQ(remap["tile_report"].size(), 4u);
  EXPECT_EQ(remap["tile_report"][0].value("donor_x", -1), 8);
  EXPECT_EQ(remap["tile_report"][3].value("donor_y", -1), 16);
  // Block 2 starts at sheet Tile8 4; its lower-right tile is 4 + 17.
  EXPECT_EQ(remap["tile_report"][3].value("sheet_tile8", -1), 21);
  EXPECT_EQ(dry.value("src_rect", ""), "8,8,16,16");
  EXPECT_EQ(dry.value("changed_blocks", ""), "2") << dry.dump(2);
  EXPECT_EQ(dry.value("write_status", ""), "ok") << dry.dump(2);
  const auto preview_bytes = util::ReadBinaryFile(preview_path.string());
  ASSERT_TRUE(preview_bytes.ok());
  EXPECT_EQ(Decode(*preview_bytes).width, 16 * 2 * 3 + 8);
  EXPECT_EQ(rom.vector(), fixture.bytes);

  // Over budget: the whole 40x24 donor has 8x8 tiles with 7 colors at most,
  // so paint one tile with 9 colors and expect a listed refusal.
  for (int k = 0; k < 9; ++k) {
    uint8_t* p = &donor.rgba[((8 + k / 8) * 40 + 8 + k % 8) * 4];
    p[0] = p[1] = p[2] = static_cast<uint8_t>(16 * (k + 1));
  }
  const auto busy_path = dir / "busy.png";
  ASSERT_TRUE(util::WriteBinaryFile(
                  busy_path.string(),
                  *util::EncodeRgbaPng(donor.width, donor.height, donor.rgba))
                  .ok());
  absl::Status busy_status;
  const auto busy = RunCommand(
      importer,
      {"--sheet=0x40", "--png=" + busy_path.string(), "--src-rect=8,8,16,16",
       rgb, "--dry-run", project_arg, "--format=json"},
      rom, &busy_status);
  EXPECT_EQ(busy_status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(busy_status.message()).find("Tiles: (8,8) "),
            std::string::npos)
      << busy_status;

  // Within budget but collapsing: in donor tile (8,16) the near-cyan pixels
  // become gray #E0E0E0, whose nearest row color is white (index 7), already
  // used by the tile's near-white pixels. Still 7 colors, so not over
  // budget; refused by default and listed, and with --allow-color-merge it
  // imports and is still reported per tile.
  auto shades = NearMissDonor(40, 24);
  for (int y = 16; y < 24; ++y) {
    for (int x = 8; x < 16; ++x) {
      if ((x / 2 + y) % 7 == 4) {  // row color 5, cyan
        uint8_t* p = &shades.rgba[(y * 40 + x) * 4];
        p[0] = p[1] = p[2] = 0xE0;
      }
    }
  }
  const auto shades_path = dir / "shades.png";
  ASSERT_TRUE(
      util::WriteBinaryFile(
          shades_path.string(),
          *util::EncodeRgbaPng(shades.width, shades.height, shades.rgba))
          .ok());
  absl::Status shades_status;
  RunCommand(
      importer,
      {"--sheet=0x40", "--png=" + shades_path.string(), "--src-rect=8,8,16,16",
       rgb, "--dry-run", project_arg, "--format=json"},
      rom, &shades_status);
  EXPECT_EQ(shades_status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(shades_status.message()).find("Tiles: (8,16) "),
            std::string::npos)
      << shades_status;
  const auto merged = RunCommand(
      importer,
      {"--sheet=0x40", "--png=" + shades_path.string(), "--src-rect=8,8,16,16",
       rgb, "--allow-color-merge", "--dry-run", project_arg, "--format=json"},
      rom);
  ASSERT_TRUE(merged.contains("remap")) << merged.dump(2);
  EXPECT_EQ(merged["remap"].value("collapsed_count", -1), 1);
  EXPECT_TRUE(merged["remap"].value("merged_collapsed", false));
  ASSERT_EQ(merged["remap"]["collapsed_tiles"].size(), 1u);
  EXPECT_EQ(merged["remap"]["collapsed_tiles"][0].value("donor_y", -1), 16);
  EXPECT_EQ(merged["remap"]["collapsed_tiles"][0].value("merged_colors", -1),
            1);

  // Write: the sheet reads back from the new file as imported.
  const auto out_path = dir / "out.sfc";
  const auto written =
      RunCommand(importer,
                 {"--sheet=0x40", "--png=" + donor_path.string(),
                  "--src-rect=8,8,16,16", "--block=2", rgb, "--write",
                  "--out=" + out_path.string(), project_arg, "--format=json"},
                 rom);
  EXPECT_EQ(written.value("readback", ""), "ok") << written.dump(2);
  EXPECT_EQ(written.value("mode", ""), "write");
  EXPECT_EQ(rom.vector(), fixture.bytes);
  std::filesystem::remove_all(dir);
}

TEST(GfxSheetPngCommandTest, OwAreaPaletteOnNativeOverworldNeedsProject) {
  auto fixture = BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 0x01;
  // An OOSOW descriptor signature marks a native/expanded overworld ROM.
  fixture.bytes.resize(0x200000, 0x00);
  const char kMagic[] = "OOSOW";
  std::copy(kMagic, kMagic + 5, fixture.bytes.begin() + 0x147000);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  ASSERT_NE(rom.InspectLyraLayout().presence, rom::LyraLayoutPresence::kAbsent);
  const auto dir = UniqueTempPath("gfx_remap_ow");
  std::filesystem::create_directories(dir);
  const auto donor = NearMissDonor(16, 16);
  const auto donor_path = dir / "donor.png";
  ASSERT_TRUE(util::WriteBinaryFile(
                  donor_path.string(),
                  *util::EncodeRgbaPng(donor.width, donor.height, donor.rgba))
                  .ok());
  cli::GfxImportCommandHandler importer;
  absl::Status status;
  RunCommand(
      importer,
      {"--sheet=0x40", "--png=" + donor_path.string(),
       "--remap-to-palette=ow-area:0x00:2:low", "--dry-run", "--format=json"},
      rom, &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_NE(std::string(status.message()).find("--project-context"),
            std::string::npos)
      << status;
  EXPECT_EQ(rom.vector(), fixture.bytes);
  std::filesystem::remove_all(dir);
}

}  // namespace
}  // namespace yaze::test
