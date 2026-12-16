#include "cli/handlers/game/overworld_preview_pack_commands.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "absl/strings/str_format.h"
#include "core/compiled_build_receipt.h"
#include "core/overworld_graphics_preview.h"
#include "unique_temp_path.h"
#include "util/indexed_png.h"

namespace yaze::cli::handlers {
namespace {

namespace fs = std::filesystem;
using ojson = nlohmann::ordered_json;

constexpr int kChars = 20;

std::string ReadText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void WriteText(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out << text;
}

// Character i is drawn in row 2 + i % 3 by display word i; its pixels use
// values (i + x + y) % 16.
std::vector<uint8_t> MakeResident() {
  std::vector<uint8_t> resident(kChars * 32);
  for (int i = 0; i < kChars; ++i) {
    std::array<uint8_t, 64> pixels{};
    for (int p = 0; p < 64; ++p)
      pixels[p] = static_cast<uint8_t>((i + p % 8 + p / 8) % 16);
    EncodePackTile8(pixels, resident.data() + i * 32);
  }
  return resident;
}

std::string FrameHex(int frame) {
  std::vector<uint8_t> raw(64);
  std::array<uint8_t, 64> pixels{};
  for (int slot = 0; slot < 2; ++slot) {
    for (int p = 0; p < 64; ++p)
      pixels[p] = static_cast<uint8_t>((frame * 5 + slot + p) % 16);
    EncodePackTile8(pixels, raw.data() + slot * 32);
  }
  std::string hex;
  for (uint8_t b : raw)
    hex += absl::StrFormat("%02x", b);
  return hex;
}

ojson MakeMetadata() {
  ojson meta = ojson::object();
  ojson palette = ojson::array();
  for (int i = 0; i < 128; ++i)
    palette.push_back((i * 251) & 0x7FFF);
  meta["palette"] = palette;
  ojson words = ojson::object();
  for (int i = 0; i < kChars; ++i) {
    const int word = (((2 + i % 3) & 7) << 10) | i;
    words[std::to_string(i)] = {word, word, word, word};
  }
  // Animation slots drawn in row 5.
  words["300"] = {(5 << 10) | 448, (5 << 10) | 449, (5 << 10) | 448,
                  (5 << 10) | 449};
  // Out of numeric order, as merged packs have: the round trip keeps it.
  const int word5 = (4 << 10) | 5;
  words["25"] = {word5, word5, word5, word5};
  meta["display_words"] = words;
  ojson anim = ojson::object();
  anim["slots"] = {448, 449};
  anim["frame_count"] = 3;
  anim["frame_payloads"] = ojson::array();
  for (int f = 0; f < 3; ++f) {
    ojson payload = ojson::object();
    payload["byte_count"] = 64;
    payload["format"] = "snes4bpp";
    payload["payload_hex"] = FrameHex(f);
    payload["tile_count"] = 2;
    anim["frame_payloads"].push_back(payload);
  }
  meta["animation"] = anim;
  return meta;
}

class PreviewPackCommandTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = test::UniqueTempPath("preview_pack");
    pack_ = root_ / "graphics-preview" / "pack";
    const auto resident = MakeResident();
    WriteText(pack_ / "resident.4bpp",
              std::string(resident.begin(), resident.end()));
    WriteText(pack_ / "metadata.json", MakeMetadata().dump(2));
    ojson manifest = ojson::object();
    manifest["schema_version"] = 1;
    ojson area = ojson::object();
    area["parent_map"] = 0x90;
    area["bg_character_base_word"] = 0x2000;
    area["metadata_path"] = "pack/metadata.json";
    area["transfers"] = ojson::array();
    area["transfers"].push_back({{"path", "pack/resident.4bpp"},
                                 {"format", "snes4bpp"},
                                 {"source_offset", 0},
                                 {"byte_count", kChars * 32},
                                 {"vram_word_address", 0x2000}});
    manifest["areas"] = ojson::array({area});
    manifest_ = root_ / "graphics-preview" / "preview-v1.json";
    WriteText(manifest_, manifest.dump(2) + "\n");
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  absl::Status Run(resources::CommandHandler& handler,
                   std::vector<std::string> args,
                   nlohmann::json* json = nullptr) {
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

  absl::Status Export(const fs::path& out, bool manifest = false) {
    OverworldPreviewPackExportCommandHandler handler;
    if (manifest) {
      return Run(handler, {"--manifest", manifest_.string(), "--map", "0x90",
                           "--out-dir", out.string()});
    }
    return Run(handler, {"--pack", pack_.string(), "--out-dir", out.string()});
  }

  // Edits the pack (pack mode) into a new copy and returns its metadata.
  absl::Status Edit(std::vector<std::string> flags, const fs::path& out,
                    nlohmann::json* json = nullptr) {
    OverworldPreviewPackEditCommandHandler handler;
    std::vector<std::string> args = {"--pack", pack_.string()};
    args.insert(args.end(), flags.begin(), flags.end());
    args.push_back("--out");
    args.push_back(out.string());
    return Run(handler, args, json);
  }

  absl::Status EditManifest(std::vector<std::string> flags, const fs::path& out,
                            nlohmann::json* json = nullptr) {
    OverworldPreviewPackEditCommandHandler handler;
    std::vector<std::string> args = {"--manifest", manifest_.string(), "--map",
                                     "0x90"};
    args.insert(args.end(), flags.begin(), flags.end());
    args.push_back("--out");
    args.push_back(out.string());
    return Run(handler, args, json);
  }

  ojson Meta(const fs::path& dir) {
    return ojson::parse(ReadText(dir / "metadata.json"));
  }

  fs::path root_, pack_, manifest_;
};

TEST_F(PreviewPackCommandTest, CompiledPreviewPreservesSparsePairedPages) {
  zelda3::OverworldGraphicsPreview graphics;
  zelda3::OverworldGraphicsDisplayOverrides display;
  for (int page : {0xA0, 0xA1}) {
    graphics[page][2].fill(3);
    graphics[page][3][63] = 15;
    graphics[page][448][0] = 9;
    display[page].bg_palette_words.emplace().fill(0x7fff);
    display[page].display_words[0x80] = {2, 3, 0x21C0, 0x8003};
  }
  display[0xA1].display_words[0x80][0] = 0x4002;
  (*display[0xA1].bg_palette_words)[3] = 0x1F;
  core::CompiledBuildIdentity build;
  build.output_rom_sha256 = std::string(64, 'a');
  const auto dir = root_ / "compiled";
  const auto path = dir / "preview-v1.json";
  const auto export_status =
      ExportCompiledAreaPreview(dir, {0xA0, 0xA1}, graphics, display, build);
  ASSERT_TRUE(export_status.ok()) << export_status;

  const auto text = ReadText(path);
  const auto doc = ojson::parse(text);
  EXPECT_EQ(doc.at("build_snapshot").at("output_rom_sha256"),
            build.output_rom_sha256);
  EXPECT_EQ(doc.at("build_snapshot").at("animation_frame"), 0);
  const auto& areas = doc.at("areas");
  ASSERT_EQ(areas.size(), 2u);
  EXPECT_EQ(areas[0].at("compile_resident"), false);
  EXPECT_EQ(areas[1].at("compile_resident"), false);
  EXPECT_EQ(areas[0].at("transfers"), areas[1].at("transfers"));
  EXPECT_EQ(areas[0].at("transfers").size(), 2u);
  EXPECT_NE(areas[0].at("metadata_path"), areas[1].at("metadata_path"));
  zelda3::OverworldGraphicsDisplayOverrides restored;
  const auto reloaded =
      core::LoadOverworldGraphicsPreview(path.string(), nullptr, &restored);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  EXPECT_EQ(*reloaded, graphics);
  EXPECT_EQ(restored, display);
  EXPECT_FALSE(reloaded->at(0xA0).contains(4));

  // An existing output is protected even if it contains an older pack.
  graphics[0xA1][2][4] = 11;
  EXPECT_FALSE(
      ExportCompiledAreaPreview(dir, {0xA0, 0xA1}, graphics, display, build)
          .ok());
  EXPECT_EQ(ReadText(path), text);
  EXPECT_NE(*core::LoadOverworldGraphicsPreview(path.string()), graphics);
}

TEST_F(PreviewPackCommandTest, CompiledPreviewRefusesMissingOrInvalidPages) {
  const auto dir = root_ / "invalid";
  const core::CompiledBuildIdentity build;
  zelda3::OverworldGraphicsPreview graphics;
  zelda3::OverworldGraphicsDisplayOverrides display;
  auto write = [&](const std::vector<int>& screens) {
    return ExportCompiledAreaPreview(dir, screens, graphics, display, build);
  };
  EXPECT_FALSE(write({}).ok());
  graphics[0x90][0].fill(1);
  display[0x90].bg_palette_words.emplace().fill(0);
  EXPECT_FALSE(write({0x90, 0x98}).ok());
  EXPECT_FALSE(write({0x98}).ok());
  graphics[0x90][0][0] = 16;
  EXPECT_FALSE(write({0x90}).ok());
  EXPECT_FALSE(fs::exists(dir));

  // The editor rejects a palette outside the SNES range on reload.
  graphics[0x90][0][0] = 0;
  (*display[0x90].bg_palette_words)[0] = 0x8000;
  EXPECT_FALSE(write({0x90}).ok());
  EXPECT_FALSE(fs::exists(dir));
}

TEST(PreviewPackTile8Test, EncodeDecodeRoundTrips) {
  std::array<uint8_t, 64> pixels{};
  for (int p = 0; p < 64; ++p)
    pixels[p] = static_cast<uint8_t>((p * 7) % 16);
  uint8_t bytes[32];
  EncodePackTile8(pixels, bytes);
  EXPECT_EQ(DecodePackTile8(bytes), pixels);
}

TEST(PreviewPackTile8Test, HomeRowIsMostUsedThenLowest) {
  ojson meta = ojson::object();
  meta["display_words"] = {
      {"1", {(3 << 10) | 7, (3 << 10) | 7, (1 << 10) | 7, (6 << 10) | 9}},
      {"2", {(6 << 10) | 9, (2 << 10) | 9, 0, 0}}};
  const auto rows = PackCharacterRows(meta);
  EXPECT_EQ(rows.at(7), 3);
  EXPECT_EQ(rows.at(9), 6);
  EXPECT_EQ(rows.at(0), 0);
}

TEST(PreviewPackTile8Test, ParsesIndexLists) {
  auto list = ParsePackIndexList("40-42,32");
  ASSERT_TRUE(list.ok());
  EXPECT_EQ(*list, (std::vector<int>{32, 40, 41, 42}));
  EXPECT_TRUE(ParsePackIndexList("none")->empty());
  EXPECT_FALSE(ParsePackIndexList("32,32").ok());
  EXPECT_FALSE(ParsePackIndexList("40-32").ok());
}

TEST_F(PreviewPackCommandTest, ExportThenImportIsByteIdentical) {
  const auto exported = root_ / "export";
  ASSERT_TRUE(Export(exported).ok());
  ASSERT_TRUE(fs::exists(exported / "resident.png"));
  ASSERT_TRUE(fs::exists(exported / "animation.png"));
  const auto out = root_ / "out";
  nlohmann::json report;
  ASSERT_TRUE(Edit({"--png", (exported / "resident.png").string(), "--anim-png",
                    (exported / "animation.png").string(), "--palette-tsv",
                    (exported / "palette.tsv").string(), "--display-words-tsv",
                    (exported / "display_words.tsv").string()},
                   out, &report)
                  .ok())
      << report.dump(2);
  EXPECT_EQ(ReadText(out / "resident.4bpp"), ReadText(pack_ / "resident.4bpp"));
  EXPECT_EQ(ReadText(out / "metadata.json"), ReadText(pack_ / "metadata.json"));
  EXPECT_FALSE(report["resident_changed"].get<bool>());
  EXPECT_FALSE(report["metadata_changed"].get<bool>());
  EXPECT_EQ(report["pack_sha256_before"], report["pack_sha256_after"]);
  EXPECT_TRUE(report["readback_verified"].get<bool>());
}

TEST_F(PreviewPackCommandTest, ManifestExportThenImportIsByteIdentical) {
  const auto exported = root_ / "export";
  ASSERT_TRUE(Export(exported, /*manifest=*/true).ok());
  const auto out = root_ / "out";
  nlohmann::json report;
  ASSERT_TRUE(EditManifest({"--png", (exported / "resident.png").string()}, out,
                           &report)
                  .ok())
      << report.dump(2);
  EXPECT_EQ(ReadText(out / "pack" / "resident.4bpp"),
            ReadText(pack_ / "resident.4bpp"));
  EXPECT_EQ(ReadText(out / "preview-v1.json"), ReadText(manifest_));
  EXPECT_EQ(report["manifest_sha256_before"], report["manifest_sha256_after"]);
}

TEST_F(PreviewPackCommandTest, PixelImportChangesOnlyEditedCharacters) {
  const auto exported = root_ / "export";
  ASSERT_TRUE(Export(exported).ok());
  // Recolor character 4 (row 2 + 4 % 3 = 3) to value 9 everywhere.
  std::string hex;
  for (int p = 0; p < 64; ++p)
    hex += absl::StrFormat("%02x", 3 * 16 + 9);
  const auto out = root_ / "out";
  nlohmann::json report;
  ASSERT_TRUE(Edit({"--tile8", "4=" + hex}, out, &report).ok())
      << report.dump(2);
  EXPECT_EQ(report["diff"]["changed_characters"], nlohmann::json({4}));
  const auto bytes = ReadText(out / "resident.4bpp");
  std::array<uint8_t, 64> expected{};
  expected.fill(9);
  EXPECT_EQ(
      DecodePackTile8(reinterpret_cast<const uint8_t*>(bytes.data()) + 4 * 32),
      expected);
}

TEST_F(PreviewPackCommandTest, RejectsPixelOutsideCharacterRow) {
  // Character 0 is drawn in row 2; index 0x31 (row 3) must be refused.
  std::string hex;
  for (int p = 0; p < 64; ++p)
    hex += p == 10 ? "31" : "21";
  const auto out = root_ / "out";
  nlohmann::json report;
  const auto status = Edit({"--tile8", "0=" + hex}, out, &report);
  EXPECT_FALSE(status.ok());
  EXPECT_NE(std::string(status.message()).find("outside their character's row"),
            std::string::npos);
  EXPECT_FALSE(fs::exists(out / "resident.4bpp"));
}

TEST_F(PreviewPackCommandTest, RejectsPngPixelOutsideRow) {
  // A PNG of one character at --at-char 1 (row 3) painted with row 2 indices.
  std::vector<uint8_t> indices(64, 2 * 16 + 1);
  std::vector<std::array<uint8_t, 4>> palette(128, {0, 0, 0, 255});
  auto png = util::EncodeIndexedPng(8, 8, indices, palette);
  ASSERT_TRUE(png.ok());
  const auto path = root_ / "one.png";
  ASSERT_TRUE(util::WriteBinaryFile(path.string(), *png).ok());
  EXPECT_FALSE(
      Edit({"--png", path.string(), "--at-char", "1"}, root_ / "out").ok());
  EXPECT_TRUE(
      Edit({"--png", path.string(), "--at-char", "0"}, root_ / "out2").ok());
}

TEST_F(PreviewPackCommandTest, PaletteRowAndColorEditsReadBack) {
  std::string row;
  for (int c = 0; c < 16; ++c)
    row += absl::StrFormat("%s0x%04X", c ? "," : "", 0x100 + c);
  const auto out = root_ / "out";
  nlohmann::json report;
  ASSERT_TRUE(
      Edit({"--palette-row", "6=" + row, "--palette-color", "127=0x7FFF"}, out,
           &report)
          .ok());
  const auto meta = Meta(out);
  for (int c = 0; c < 16; ++c)
    EXPECT_EQ(meta["palette"][96 + c].get<int>(), 0x100 + c);
  EXPECT_EQ(meta["palette"][127].get<int>(), 0x7FFF);
  EXPECT_EQ(report["diff"]["palette_indices_changed"].size(),
            17u);  // row 6 + 127
  EXPECT_FALSE(Edit({"--palette-color", "127=0x8000"}, root_ / "bad").ok());
}

TEST_F(PreviewPackCommandTest, DisplayWordEditsReadBackInTileOrder) {
  const auto out = root_ / "out";
  nlohmann::json report;
  ASSERT_TRUE(Edit({"--display-word", "150=0x0801,2,3,0x1C04", "--display-word",
                    "1=5,5,5,5", "--remove-display-word", "2"},
                   out, &report)
                  .ok());
  const auto meta = Meta(out);
  const auto& words = meta["display_words"];
  EXPECT_EQ(words["150"], ojson({0x0801, 2, 3, 0x1C04}));
  EXPECT_EQ(words["1"], ojson({5, 5, 5, 5}));
  EXPECT_FALSE(words.contains("2"));
  std::vector<int> order;
  for (const auto& [key, value] : words.items())
    order.push_back(std::stoi(key));
  EXPECT_TRUE(std::is_sorted(order.begin(), order.end()));
  EXPECT_EQ(report["diff"]["display_words"]["added"], nlohmann::json({150}));
  EXPECT_EQ(report["diff"]["display_words"]["removed"], nlohmann::json({2}));
  EXPECT_EQ(report["diff"]["display_words"]["changed"], nlohmann::json({1}));
}

TEST_F(PreviewPackCommandTest, DisplayWordsTsvReplacesTheSet) {
  const auto tsv = root_ / "words.tsv";
  WriteText(tsv, "# tile16 w0 w1 w2 w3\n9\t1 2 3 4\n3 0x10 0x11 0x12 0x13\n");
  const auto out = root_ / "out";
  ASSERT_TRUE(Edit({"--display-words-tsv", tsv.string()}, out).ok());
  const auto meta = Meta(out);
  // Rows keep the file's order.
  EXPECT_EQ(meta["display_words"],
            ojson({{"9", {1, 2, 3, 4}}, {"3", {16, 17, 18, 19}}}));
  WriteText(tsv, "3 1 2 3\n");
  EXPECT_FALSE(Edit({"--display-words-tsv", tsv.string()}, root_ / "x").ok());
}

TEST_F(PreviewPackCommandTest, AnimationSlotsAndFramesReadBack) {
  // Three slots (448, 450, 452), drawn by display word 300's row 5 for
  // 448; the others fall back to --default-row 5.
  std::vector<uint8_t> indices(24 * 24);
  for (int y = 0; y < 24; ++y)
    for (int x = 0; x < 24; ++x)
      indices[y * 24 + x] = static_cast<uint8_t>(5 * 16 + (x + y / 8) % 16);
  std::vector<std::array<uint8_t, 4>> palette(128, {0, 0, 0, 255});
  auto png = util::EncodeIndexedPng(24, 24, indices, palette);
  ASSERT_TRUE(png.ok());
  const auto path = root_ / "anim.png";
  ASSERT_TRUE(util::WriteBinaryFile(path.string(), *png).ok());
  const auto out = root_ / "out";
  nlohmann::json report;
  ASSERT_TRUE(Edit({"--anim-slots", "448,450,452", "--anim-png", path.string(),
                    "--default-row", "5"},
                   out, &report)
                  .ok())
      << report.dump(2);
  const auto meta = Meta(out);
  EXPECT_EQ(meta["animation"]["slots"], ojson({448, 450, 452}));
  EXPECT_EQ(meta["animation"]["frame_count"], 3);
  ASSERT_EQ(meta["animation"]["frame_payloads"].size(), 3u);
  for (int f = 0; f < 3; ++f) {
    const auto& payload = meta["animation"]["frame_payloads"][f];
    EXPECT_EQ(payload["byte_count"], 96);
    EXPECT_EQ(payload["tile_count"], 3);
    EXPECT_EQ(payload["sha256"].get<std::string>().size(), 64u);
  }
  EXPECT_EQ(report["diff"]["animation"]["frames_changed"],
            nlohmann::json({0, 1, 2}));

  // A slot count change without new frames is refused; none removes it.
  EXPECT_FALSE(Edit({"--anim-slots", "448"}, root_ / "bad").ok());
  EXPECT_FALSE(Edit({"--anim-slots", "447,448"}, root_ / "bad2").ok());
  const auto cleared = root_ / "cleared";
  ASSERT_TRUE(Edit({"--anim-slots", "none"}, cleared).ok());
  EXPECT_FALSE(Meta(cleared).contains("animation"));
}

TEST_F(PreviewPackCommandTest, CompileFlagsEditManifestArea) {
  const auto out = root_ / "out";
  nlohmann::json report;
  ASSERT_TRUE(EditManifest({"--compile-resident", "on",
                            "--compile-palette-indices", "32-127"},
                           out, &report)
                  .ok())
      << report.dump(2);
  auto manifest = ojson::parse(ReadText(out / "preview-v1.json"));
  const auto& area = manifest["areas"][0];
  EXPECT_TRUE(area["compile_resident"].get<bool>());
  ASSERT_EQ(area["compile_palette_indices"].size(), 96u);
  EXPECT_EQ(area["compile_palette_indices"][0], 32);
  EXPECT_EQ(area["compile_palette_indices"][95], 127);
  EXPECT_EQ(report["diff"]["manifest"]["compile_palette_indices_after"],
            "32-127");
  // The copy is a whole manifest directory: unchanged pack files come along.
  EXPECT_EQ(ReadText(out / "pack" / "metadata.json"),
            ReadText(pack_ / "metadata.json"));

  const auto off = root_ / "off";
  ASSERT_TRUE(EditManifest({"--compile-resident", "off",
                            "--compile-palette-indices", "none"},
                           off)
                  .ok());
  manifest = ojson::parse(ReadText(off / "preview-v1.json"));
  EXPECT_FALSE(manifest["areas"][0]["compile_resident"].get<bool>());
  EXPECT_FALSE(manifest["areas"][0].contains("compile_palette_indices"));

  EXPECT_FALSE(
      EditManifest({"--compile-palette-indices", "16-40"}, root_ / "bad").ok());
  EXPECT_FALSE(Edit({"--compile-resident", "on"}, root_ / "bad2").ok());
}

TEST_F(PreviewPackCommandTest, CharCountUpdatesManifestByteCount) {
  const auto out = root_ / "out";
  ASSERT_TRUE(EditManifest({"--char-count", "12"}, out).ok());
  EXPECT_EQ(fs::file_size(out / "pack" / "resident.4bpp"), 12u * 32);
  const auto manifest = ojson::parse(ReadText(out / "preview-v1.json"));
  EXPECT_EQ(manifest["areas"][0]["transfers"][0]["byte_count"], 12 * 32);
}

TEST_F(PreviewPackCommandTest, DryRunAndOutputGuards) {
  OverworldPreviewPackEditCommandHandler handler;
  const auto before = ReadText(pack_ / "metadata.json");
  nlohmann::json report;
  ASSERT_TRUE(
      Run(handler,
          {"--pack", pack_.string(), "--palette-color", "5=1", "--dry-run"},
          &report)
          .ok());
  EXPECT_FALSE(report["written"].get<bool>());
  EXPECT_TRUE(report["metadata_changed"].get<bool>());
  EXPECT_NE(report["metadata_sha256_before"], report["metadata_sha256_after"]);
  EXPECT_EQ(ReadText(pack_ / "metadata.json"), before);
  // No mode, or an existing non-empty --out, is refused.
  EXPECT_FALSE(Run(handler, {"--pack", pack_.string()}).ok());
  EXPECT_FALSE(Edit({}, pack_).ok());
  EXPECT_EQ(ReadText(pack_ / "metadata.json"), before);
  // --in-place must be asked for and rewrites only changed files.
  ASSERT_TRUE(Run(handler, {"--pack", pack_.string(), "--palette-color", "5=1",
                            "--in-place"})
                  .ok());
  EXPECT_EQ(Meta(pack_)["palette"][5], 1);
}

}  // namespace
}  // namespace yaze::cli::handlers
