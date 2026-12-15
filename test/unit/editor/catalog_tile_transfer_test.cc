#include "app/editor/graphics/catalog_tile_transfer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/registry/undo_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_tile.h"
#include "core/catalog_placement.h"
#include "core/source_artifact_publisher.h"
#include "miniz/miniz.h"
#include "nlohmann/json.hpp"
#include "test_utils/scoped_env.h"
#include "util/indexed_png.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

constexpr uint16_t kSheet = 0x20;

size_t At(int tile, int x, int y) {
  return (tile / 16 * 8 + y) * 128 + tile % 16 * 8 + x;
}

// Preserves chunk CRCs while reducing a palette/tRNS chunk, so malformed-index
// tests reach semantic validation rather than failing PNG integrity checks.
std::string ShortenPngChunk(const std::string& png, const std::string& type,
                            uint32_t new_length) {
  auto append_u32 = [](std::string& output, uint32_t value) {
    for (int shift : {24, 16, 8, 0})
      output.push_back(static_cast<char>(value >> shift));
  };
  for (size_t offset = 8; offset + 12 <= png.size();) {
    uint32_t length = 0;
    for (int i = 0; i < 4; ++i)
      length = (length << 8) | static_cast<uint8_t>(png[offset + i]);
    if (length > png.size() - offset - 12)
      return {};
    if (png.compare(offset + 4, 4, type) == 0 && new_length <= length) {
      std::string result = png.substr(0, offset);
      append_u32(result, new_length);
      result.append(type);
      result.append(png, offset + 8, new_length);
      append_u32(result, static_cast<uint32_t>(
                             mz_crc32(MZ_CRC32_INIT,
                                      reinterpret_cast<const unsigned char*>(
                                          result.data() + offset + 4),
                                      new_length + 4)));
      result.append(png, offset + length + 12, std::string::npos);
      return result;
    }
    offset += length + 12;
  }
  return {};
}

std::vector<uint8_t> SourcePixels() {
  std::vector<uint8_t> pixels(4096);
  for (int tile = 0; tile < 64; ++tile) {
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) {
        pixels[At(tile, x, y)] = (tile + x + y * 3) % 8;
      }
    }
  }
  return pixels;
}

struct ScopedSheet {
  ScopedSheet()
      : data(std::make_unique<zelda3::GameData>()),
        sheet(&gfx::Arena::Get().mutable_gfx_sheets()->at(kSheet)),
        original(std::move(*sheet)),
        previous_owner(gfx::Arena::Get().gfx_sheets_owner()) {
    data->graphics_buffer.assign(223 * 4096, 0);
    data->sheet_store.MarkAllSheetsChanged();
    sheet->Create(128, 32, 8, std::vector<uint8_t>(4096, 0));
    gfx::Arena::Get().set_gfx_sheets_owner(data.get());
    AttachSheetStore(state, data.get());
    state.current_sheet_id = kSheet;
  }
  ~ScopedSheet() {
    *sheet = std::move(original);
    gfx::Arena::Get().set_gfx_sheets_owner(previous_owner);
  }
  std::unique_ptr<zelda3::GameData> data;
  gfx::Bitmap* sheet;
  gfx::Bitmap original;
  const void* previous_owner;
  GraphicsEditorState state;
};

TEST(CatalogTileTransferTest, SuppliedOrderCrossesRowAndPreservesNeighbors) {
  const auto source = SourcePixels();
  const std::vector<uint8_t> before(4096, 6);
  auto plan = PreviewCatalogTileTransfer(kSheet, before, source, {63, 0}, 15);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->before_pixels, before);
  EXPECT_EQ(plan->changed_tiles, (std::vector<int>{15, 16}));
  for (int tile = 0; tile < 64; ++tile) {
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) {
        const auto expected = tile == 15   ? source[At(63, x, y)]
                              : tile == 16 ? source[At(0, x, y)]
                                           : 6;
        EXPECT_EQ(plan->after_pixels[At(tile, x, y)], expected);
      }
    }
  }
}

TEST(CatalogTileTransferTest, PreservesSparseRectangleAndRejectsEdgeWrap) {
  const auto source = SourcePixels();
  const std::vector<uint8_t> before(4096, 6);
  const auto plan =
      PreviewCatalogTileTransfer(kSheet, before, source, {16, 17, 33}, 2, true);
  ASSERT_TRUE(plan.ok()) << plan.status();
  auto expected = before;
  for (const auto mapping :
       std::vector<std::pair<int, int>>{{16, 2}, {17, 3}, {33, 19}})
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x)
        expected[At(mapping.second, x, y)] = source[At(mapping.first, x, y)];
  EXPECT_EQ(plan->after_pixels, expected);
  EXPECT_FALSE(
      PreviewCatalogTileTransfer(kSheet, before, source, {0, 1}, 15, true)
          .ok());
  EXPECT_FALSE(
      PreviewCatalogTileTransfer(kSheet, before, source, {0, 16}, 48, true)
          .ok());
}

TEST(CatalogTileTransferTest, WholeSheetCopiesEveryIndex) {
  std::vector<int> tiles;
  for (int tile = 0; tile < 64; ++tile)
    tiles.push_back(tile);
  const auto source = SourcePixels();
  auto plan = PreviewCatalogTileTransfer(kSheet, std::vector<uint8_t>(4096, 0),
                                         source, tiles, 0);
  ASSERT_TRUE(plan.ok());
  EXPECT_EQ(plan->after_pixels, source);
}

TEST(CatalogTileTransferTest, RejectsIndicesBoundsDuplicatesAndTwoBpp) {
  const auto valid = SourcePixels();
  for (const auto& tiles :
       std::vector<std::vector<int>>{{}, {0, 0}, {-1}, {64}}) {
    EXPECT_FALSE(
        PreviewCatalogTileTransfer(kSheet, valid, valid, tiles, 0).ok());
  }
  for (int start : {-1, 64, 2147483647}) {
    EXPECT_FALSE(
        PreviewCatalogTileTransfer(kSheet, valid, valid, {0}, start).ok());
  }
  EXPECT_FALSE(
      PreviewCatalogTileTransfer(kSheet, valid, valid, {0, 1}, 63).ok());
  for (uint16_t sheet :
       {uint16_t{113}, uint16_t{114}, uint16_t{218}, uint16_t{222},
        static_cast<uint16_t>(zelda3::kNumGfxSheets)}) {
    EXPECT_FALSE(PreviewCatalogTileTransfer(sheet, valid, valid, {0}, 0).ok());
  }
  auto bad = valid;
  bad.back() = 8;
  EXPECT_FALSE(PreviewCatalogTileTransfer(kSheet, valid, bad, {0}, 0).ok());
  EXPECT_FALSE(PreviewCatalogTileTransfer(kSheet, bad, valid, {0}, 0).ok());
  bad.pop_back();
  EXPECT_FALSE(PreviewCatalogTileTransfer(kSheet, valid, bad, {0}, 0).ok());
}

TEST(CatalogTileTransferTest, ApplyUsesOneRealUndoActionAndRestoresNeighbors) {
  ScopedSheet scoped;
  UndoManager undo;
  const std::vector<uint8_t> before(4096, 0);
  auto plan =
      PreviewCatalogTileTransfer(kSheet, before, SourcePixels(), {35}, 2);
  ASSERT_TRUE(plan.ok());
  plan->destination_owner = scoped.data.get();
  plan->destination_revision = scoped.data->sheet_store.Revision(kSheet);
  ASSERT_TRUE(ApplyCatalogTileTransfer(*plan, scoped.state, &undo).ok());
  EXPECT_EQ(scoped.sheet->vector(), plan->after_pixels);
  EXPECT_EQ(scoped.state.modified_sheets.count(kSheet), 1u);
  EXPECT_EQ(undo.UndoStackSize(), 1u);
  ASSERT_TRUE(undo.Undo().ok());
  EXPECT_EQ(scoped.sheet->vector(), before);
  const auto current = scoped.data->sheet_store.Sheet(kSheet);
  EXPECT_TRUE(std::equal(current.begin(), current.end(), before.begin()));
  EXPECT_FALSE(undo.CanUndo());
  ASSERT_TRUE(undo.Redo().ok());
  EXPECT_EQ(scoped.sheet->vector(), plan->after_pixels);
}

TEST(CatalogTileTransferTest, CatalogCropAppliesAndUndoesOneAlignedSelection) {
  ScopedSheet scoped;
  UndoManager undo;
  const std::vector<uint8_t> before(4096, 0);
  CatalogAssetPreview art{24, 16, 3, std::vector<uint8_t>(24 * 16, 2)};
  art.indexed_pixels[0] = 7;  // outside the selected crop
  art.indexed_pixels[8] = 5;
  art.indexed_pixels.back() = 6;
  auto plan =
      core::PreviewCatalogPlacement(kSheet, before, art, {8, 0, 16, 16}, 46);
  ASSERT_TRUE(plan.ok()) << plan.status();
  auto& copy = plan->copy;
  copy.destination_owner = scoped.data.get();
  copy.destination_revision = scoped.data->sheet_store.Revision(kSheet);
  ASSERT_TRUE(ApplyCatalogTileTransfer(copy, scoped.state, &undo).ok());
  EXPECT_EQ(scoped.sheet->vector()[At(46, 0, 0)], 5);
  EXPECT_EQ(scoped.sheet->vector()[At(63, 7, 7)], 6);
  EXPECT_EQ(scoped.sheet->vector()[At(48, 0, 0)], 0);
  EXPECT_EQ(undo.UndoStackSize(), 1u);
  ASSERT_TRUE(undo.Undo().ok());
  EXPECT_EQ(scoped.sheet->vector(), before);
  EXPECT_FALSE(ApplyCatalogTileTransfer(copy, scoped.state, &undo).ok());
  ASSERT_TRUE(undo.Redo().ok());
  EXPECT_EQ(scoped.sheet->vector(), copy.after_pixels);
}

TEST(CatalogTileTransferTest, RejectsStalePixelsAndRequiresUndo) {
  ScopedSheet scoped;
  UndoManager undo;
  auto plan = PreviewCatalogTileTransfer(kSheet, std::vector<uint8_t>(4096, 0),
                                         SourcePixels(), {1}, 0);
  ASSERT_TRUE(plan.ok());
  plan->destination_owner = scoped.data.get();
  plan->destination_revision = scoped.data->sheet_store.Revision(kSheet);
  EXPECT_FALSE(ApplyCatalogTileTransfer(*plan, scoped.state, nullptr).ok());
  auto other = plan->before_pixels;
  other.back() = 1;
  ASSERT_TRUE(CommitSheetPixels(scoped.state, kSheet, other).ok());
  EXPECT_FALSE(ApplyCatalogTileTransfer(*plan, scoped.state, &undo).ok());
  EXPECT_EQ(scoped.sheet->vector(), other);
  EXPECT_FALSE(undo.CanUndo());
}

TEST(CatalogTileTransferTest,
     RejectsOwnerNavigationFloatingAndInactiveSession) {
  ScopedSheet scoped;
  UndoManager undo;
  auto plan = PreviewCatalogTileTransfer(kSheet, std::vector<uint8_t>(4096, 0),
                                         SourcePixels(), {1}, 0);
  ASSERT_TRUE(plan.ok());
  EXPECT_FALSE(ApplyCatalogTileTransfer(*plan, scoped.state, &undo).ok());
  auto other_owner = std::make_unique<zelda3::GameData>();
  plan->destination_owner = other_owner.get();
  EXPECT_FALSE(ApplyCatalogTileTransfer(*plan, scoped.state, &undo).ok());
  plan->destination_owner = scoped.data.get();
  plan->destination_revision = scoped.data->sheet_store.Revision(kSheet);
  scoped.state.current_sheet_id = kSheet + 1;
  EXPECT_FALSE(ApplyCatalogTileTransfer(*plan, scoped.state, &undo).ok());
  scoped.state.current_sheet_id = kSheet;
  scoped.state.selection.is_floating = true;
  EXPECT_FALSE(ApplyCatalogTileTransfer(*plan, scoped.state, &undo).ok());
  scoped.state.selection.is_floating = false;
  gfx::Arena::Get().set_gfx_sheets_owner(other_owner.get());
  EXPECT_FALSE(ApplyCatalogTileTransfer(*plan, scoped.state, &undo).ok());
  EXPECT_FALSE(undo.CanUndo());
}

TEST(CatalogTileTransferTest, NoOpLeavesHistoryEmptyAndRejectsForgedPixels) {
  ScopedSheet scoped;
  UndoManager undo;
  const std::vector<uint8_t> zero(4096, 0);
  auto plan = PreviewCatalogTileTransfer(kSheet, zero, zero, {0}, 0);
  ASSERT_TRUE(plan.ok());
  plan->destination_owner = scoped.data.get();
  plan->destination_revision = scoped.data->sheet_store.Revision(kSheet);
  ASSERT_TRUE(ApplyCatalogTileTransfer(*plan, scoped.state, &undo).ok());
  EXPECT_FALSE(undo.CanUndo());
  EXPECT_TRUE(scoped.state.modified_sheets.empty());
  plan->after_pixels[0] = 8;
  EXPECT_FALSE(ApplyCatalogTileTransfer(*plan, scoped.state, &undo).ok());
  plan->after_pixels = zero;
  plan->sheet_id = 113;
  scoped.state.current_sheet_id = 113;
  EXPECT_FALSE(ApplyCatalogTileTransfer(*plan, scoped.state, &undo).ok());
}

// Producer/consumer check against an explicitly supplied local catalog.
// No production default path: CI and developers opt in with the environment.
TEST(CatalogTileTransferTest, OptInRealCatalogLoadsCopiesAndUndoes) {
  const char* filename = std::getenv("YAZE_TEST_GRAPHICS_CATALOG");
  if (filename == nullptr || *filename == '\0') {
    GTEST_SKIP()
        << "YAZE_TEST_GRAPHICS_CATALOG is unset; real catalog integration "
           "was not exercised";
  }
  auto sources = LoadCatalogSheetSources(filename);
  ASSERT_TRUE(sources.ok()) << sources.status();
  ASSERT_FALSE(sources->empty()) << "The supplied catalog has no sheet sources";
  for (const auto& source : *sources) {
    ASSERT_EQ(source.indexed_pixels.size(), 4096u) << source.id;
    ASSERT_TRUE(std::all_of(source.indexed_pixels.begin(),
                            source.indexed_pixels.end(),
                            [](uint8_t index) { return index <= 7; }))
        << source.id;
  }

  const auto& source = sources->front();
  SCOPED_TRACE(source.id + " from " + source.source_path);
  ScopedSheet scoped;
  UndoManager undo;
  // Guarantee that the copied tile differs even when the source tile is blank.
  const uint8_t background = (source.indexed_pixels[At(0, 0, 0)] + 1) % 8;
  const std::vector<uint8_t> before(4096, background);
  ASSERT_TRUE(CommitSheetPixels(scoped.state, kSheet, before).ok());
  auto plan = PreviewCatalogTileTransfer(kSheet, before, source.indexed_pixels,
                                         {0}, 17);
  ASSERT_TRUE(plan.ok()) << plan.status();
  plan->destination_owner = scoped.data.get();
  plan->destination_revision = scoped.data->sheet_store.Revision(kSheet);
  EXPECT_EQ(plan->changed_tiles, (std::vector<int>{17}));
  auto expected = before;
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      expected[At(17, x, y)] = source.indexed_pixels[At(0, x, y)];
    }
  }
  EXPECT_EQ(plan->after_pixels, expected);
  ASSERT_TRUE(ApplyCatalogTileTransfer(*plan, scoped.state, &undo).ok());
  EXPECT_EQ(undo.UndoStackSize(), 1u);
  EXPECT_EQ(scoped.sheet->vector(), expected);
  auto store_pixels = [&scoped]() {
    const auto pixels = scoped.data->sheet_store.Sheet(kSheet);
    return std::vector<uint8_t>(pixels.begin(), pixels.end());
  };
  EXPECT_EQ(store_pixels(), expected);
  // Whole-sheet comparison also proves both adjacent tiles stayed unchanged.
  ASSERT_TRUE(undo.Undo().ok());
  EXPECT_EQ(scoped.sheet->vector(), before);
  EXPECT_EQ(store_pixels(), before);
  EXPECT_FALSE(undo.CanUndo());
  ASSERT_TRUE(undo.Redo().ok());
  EXPECT_EQ(scoped.sheet->vector(), expected);
  EXPECT_EQ(store_pixels(), expected);
}

TEST(CatalogTileTransferTest, ReloadingSamePixelsInvalidatesPreviewRevision) {
  ScopedSheet scoped;
  UndoManager undo;
  auto plan = PreviewCatalogTileTransfer(kSheet, std::vector<uint8_t>(4096, 0),
                                         SourcePixels(), {0}, 0);
  ASSERT_TRUE(plan.ok());
  plan->destination_owner = scoped.data.get();
  plan->destination_revision = scoped.data->sheet_store.Revision(kSheet);
  scoped.data->sheet_store.MarkAllSheetsChanged();
  EXPECT_FALSE(ApplyCatalogTileTransfer(*plan, scoped.state, &undo).ok());
  EXPECT_FALSE(undo.CanUndo());
  EXPECT_TRUE(scoped.state.modified_sheets.empty());
}

class CatalogSheetLoaderTest : public testing::Test {
 protected:
  void SetUp() override {
    directory =
        std::filesystem::temp_directory_path() /
        ("yaze_catalog_tiles_" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    const auto native = gfx::IndexedToSnesSheet(SourcePixels(), 3);
    raw.assign(native.begin(), native.end());
    Write("sheet.bin", raw);
    Write("source.sfc", "local source fixture");
    sheet = {{"id", "terrain"},
             {"title", "Terrain"},
             {"role", "source-sheet"},
             {"raw_path", "sheet.bin"},
             {"decoded_sha256", core::ComputeSourceArtifactSha256(raw)},
             {"local_hint", "source.sfc"},
             {"source_sha256",
              core::ComputeSourceArtifactSha256("local source fixture")}};
  }
  void TearDown() override {
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
  }
  void Write(const std::string& name, const std::string& bytes) {
    std::ofstream out(directory / name, std::ios::binary);
    out.write(bytes.data(), bytes.size());
  }
  absl::StatusOr<std::vector<CatalogSheetSource>> Load() {
    nlohmann::json document = {{"schema_version", 1}, {"references", {sheet}}};
    Write("catalog.json", document.dump());
    return LoadCatalogSheetSources((directory / "catalog.json").string());
  }
  std::filesystem::path directory;
  std::string raw;
  nlohmann::json sheet;
};

TEST_F(CatalogSheetLoaderTest,
       RelativePathsDecodeExactIndicesAndSkipReferences) {
  nlohmann::json document = {
      {"schema_version", 1},
      {"references",
       {nullptr,
        {{"id", "screenshot"}},
        {{"role", "terrain-reference"}, {"raw_path", "unread.bin"}},
        sheet}}};
  Write("catalog.json", document.dump());
  auto loaded = LoadCatalogSheetSources((directory / "catalog.json").string());
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_EQ(loaded->size(), 1u);
  EXPECT_EQ(loaded->front().indexed_pixels, SourcePixels());
  EXPECT_EQ(loaded->front().id, "terrain");
  EXPECT_EQ(loaded->front().source_path, (directory / "source.sfc").string());
}

TEST_F(CatalogSheetLoaderTest, ExplicitSourceRomAndAbsolutePathsAreSupported) {
  sheet["source_rom"] = (directory / "source.sfc").string();
  sheet["raw_path"] = (directory / "sheet.bin").string();
  sheet.erase("local_hint");
  EXPECT_TRUE(Load().ok());
}

TEST_F(CatalogSheetLoaderTest,
       LegacyRawKeepsRelativeParentPathsAndOptionalMetadata) {
  std::filesystem::create_directory(directory / "nested");
  sheet["raw_path"] = "../sheet.bin";
  sheet["local_hint"] = "../source.sfc";
  sheet["group"] = "Other dungeon";
  sheet["category"] = "wall";
  sheet["material"] = "brick";
  sheet["palette_bgr555"] = std::vector<uint16_t>(8, 0x4210);
  const auto filename = directory / "nested" / "catalog.json";
  {
    std::ofstream stream(filename);
    stream << nlohmann::json({{"schema_version", 1}, {"references", {sheet}}});
  }
  const auto loaded = LoadCatalogSheetSources(filename.string());
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_EQ(loaded->size(), 1u);
  EXPECT_EQ(loaded->front().group, "Other dungeon");
  EXPECT_EQ(loaded->front().category, "wall");
  EXPECT_EQ(loaded->front().material, "brick");
  EXPECT_EQ(loaded->front().palette, std::vector<uint16_t>(8, 0x4210));
  EXPECT_EQ(loaded->front().indexed_pixels, SourcePixels());
}

TEST_F(CatalogSheetLoaderTest, RefusesChangedRawAndSourceHashes) {
  Write("sheet.bin", std::string(1536, '\0'));
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kDataLoss);
  Write("sheet.bin", raw);
  Write("source.sfc", "changed source");
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kDataLoss);
}

TEST_F(CatalogSheetLoaderTest, RefusesWrongSizeMissingAndMalformedSheet) {
  Write("sheet.bin", raw.substr(0, 1535));
  EXPECT_FALSE(Load().ok());
  Write("sheet.bin", raw + "x");
  EXPECT_FALSE(Load().ok());
  Write("sheet.bin", raw);
  sheet["raw_path"] = "missing.bin";
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kNotFound);
  sheet["raw_path"] = "sheet.bin";
  sheet["decoded_sha256"] = "not-a-hash";
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  sheet.erase("decoded_sha256");
  EXPECT_FALSE(Load().ok());
}

TEST_F(CatalogSheetLoaderTest, ChecksEachReferencesSourceHashEvenWhenCached) {
  auto second = sheet;
  second["id"] = "other";
  second["source_sha256"] = std::string(64, '0');
  Write("catalog.json",
        nlohmann::json({{"schema_version", 1}, {"references", {sheet, second}}})
            .dump());
  auto loaded = LoadCatalogSheetSources((directory / "catalog.json").string());
  EXPECT_EQ(loaded.status().code(), absl::StatusCode::kDataLoss);
}

TEST_F(CatalogSheetLoaderTest, RejectsUnsupportedSchemaAndInvalidJson) {
  Write("catalog.json", R"({"schema_version":2,"references":[]})");
  EXPECT_FALSE(
      LoadCatalogSheetSources((directory / "catalog.json").string()).ok());
  Write("catalog.json", "{");
  EXPECT_FALSE(
      LoadCatalogSheetSources((directory / "catalog.json").string()).ok());
}

class CatalogIndexedPageLoaderTest : public CatalogSheetLoaderTest {
 protected:
  void SetUp() override {
    CatalogSheetLoaderTest::SetUp();
    page_pixels = SourcePixels();
    std::vector<std::array<uint8_t, 4>> colors;
    for (int i = 0; i < 8; ++i) {
      colors.push_back({uint8_t(i * 32), uint8_t(i * 16), uint8_t(i * 8),
                        uint8_t(i == 0 ? 0 : 255)});
      palette.push_back(uint16_t(i * 4 | (i * 2 << 5) | (i << 10)));
    }
    const auto png = util::EncodeIndexedPng(128, 32, page_pixels, colors);
    ASSERT_TRUE(png.ok()) << png.status();
    png_bytes.assign(png->begin(), png->end());
    Write("page-0.png", png_bytes);
    auto second_pixels = page_pixels;
    for (auto& pixel : second_pixels)
      pixel = 7 - pixel;
    const auto second = util::EncodeIndexedPng(128, 32, second_pixels, colors);
    ASSERT_TRUE(second.ok()) << second.status();
    second_bytes.assign(second->begin(), second->end());
    Write("page-1.png", second_bytes);
    sheet = {{"id", "fixture.castle-arch"},
             {"title", "Independent castle arch"},
             {"source_kind", "indexed-png"},
             {"group", "Architecture"},
             {"category", "arch"},
             {"material", "stone"},
             {"game", "A different dungeon game"},
             {"credit", "Fixture author"},
             {"source_origin", "original/source.png"},
             {"source_sha256", std::string(64, 'a')},
             {"palette_bgr555", palette},
             {"pages",
              {{{"path", "page-0.png"},
                {"sha256", core::ComputeSourceArtifactSha256(png_bytes)}},
               {{"path", "page-1.png"},
                {"sha256", core::ComputeSourceArtifactSha256(second_bytes)}}}},
             {"pixel_size", {16, 8}},
             {"assembly",
              {{{"x", 0}, {"y", 0}, {"page", 0}, {"page_tile", 5}},
               {{"x", 1},
                {"y", 0},
                {"page", 1},
                {"page_tile", 63},
                {"h", true},
                {"v", true}}}},
             {"physical_binding", nullptr}};
  }
  std::vector<uint8_t> page_pixels;
  std::vector<uint16_t> palette;
  std::string png_bytes, second_bytes;
};

TEST_F(CatalogIndexedPageLoaderTest,
       RetainsGenericMetadataAndSeparatePageIdentity) {
  sheet["preview_path"] = "page-0.png";
  sheet["preview_sha256"] = core::ComputeSourceArtifactSha256(png_bytes);
  const auto loaded = Load();
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_EQ(loaded->size(), 2u);
  const auto& first = loaded->front();
  EXPECT_EQ(first.id, "fixture.castle-arch.page-0");
  EXPECT_EQ(first.asset_id, "fixture.castle-arch");
  EXPECT_EQ(first.group, "Architecture");
  EXPECT_EQ(first.category, "arch");
  EXPECT_EQ(first.material, "stone");
  EXPECT_EQ(first.game, "A different dungeon game");
  EXPECT_EQ(first.credit, "Fixture author");
  EXPECT_EQ(first.source_origin, "original/source.png");
  EXPECT_EQ(first.source_sha256, std::string(64, 'a'));
  EXPECT_EQ(first.page_sha256, core::ComputeSourceArtifactSha256(png_bytes));
  std::error_code canonical_error;
  const auto canonical_preview =
      std::filesystem::canonical(directory / "page-0.png", canonical_error);
  ASSERT_FALSE(canonical_error) << canonical_error.message();
  EXPECT_EQ(first.preview_path, canonical_preview.string());
  EXPECT_EQ(first.indexed_pixels, page_pixels);
  EXPECT_EQ(first.palette, palette);
  EXPECT_EQ(first.pixel_width, 16);
  EXPECT_EQ(first.pixel_height, 8);
  EXPECT_EQ(first.page_count, 2);
  EXPECT_EQ(loaded->at(1).page, 1);
  EXPECT_FALSE(first.resources_bound);
}

TEST_F(CatalogIndexedPageLoaderTest,
       AssemblesMultiplePagesAndBothFlipsExactly) {
  const auto loaded = Load();
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  const auto image = AssembleCatalogAsset(*loaded, "fixture.castle-arch");
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_EQ(image->width, 16);
  EXPECT_EQ(image->height, 8);
  EXPECT_EQ(image->palette, palette);
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x) {
      EXPECT_EQ(image->indexed_pixels[y * 16 + x], page_pixels[At(5, x, y)]);
      EXPECT_EQ(image->indexed_pixels[y * 16 + 8 + x],
                7 - page_pixels[At(63, 7 - x, 7 - y)]);
    }
}

TEST_F(CatalogIndexedPageLoaderTest,
       AssemblesEveryFlipAndPreservesSparseHoles) {
  sheet["pixel_size"] = {40, 16};
  sheet["assembly"] = nlohmann::json::array();
  for (int flip = 0; flip < 4; ++flip)
    sheet["assembly"].push_back({{"x", flip},
                                 {"y", 1},
                                 {"page", 0},
                                 {"page_tile", 5},
                                 {"h", bool(flip & 1)},
                                 {"v", bool(flip & 2)}});
  const auto loaded = Load();
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  const auto image = AssembleCatalogAsset(*loaded, "fixture.castle-arch");
  ASSERT_TRUE(image.ok()) << image.status();
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 40; ++x)
      EXPECT_EQ(image->indexed_pixels[y * 40 + x], 0);
    for (int flip = 0; flip < 4; ++flip)
      for (int x = 0; x < 8; ++x)
        EXPECT_EQ(
            image->indexed_pixels[(y + 8) * 40 + flip * 8 + x],
            page_pixels[At(5, flip & 1 ? 7 - x : x, flip & 2 ? 7 - y : y)]);
    for (int x = 32; x < 40; ++x)
      EXPECT_EQ(image->indexed_pixels[(y + 8) * 40 + x], 0);
  }
}

TEST_F(CatalogIndexedPageLoaderTest, SinglePageAndFourBppKeepTheirIndices) {
  std::vector<uint8_t> pixels(4096, 15);
  std::vector<std::array<uint8_t, 4>> colors(16, {248, 248, 248, 255});
  colors[0][3] = 0;
  const auto png = util::EncodeIndexedPng(128, 32, pixels, colors);
  ASSERT_TRUE(png.ok());
  const std::string bytes(png->begin(), png->end());
  Write("four.png", bytes);
  sheet.erase("pages");
  sheet.erase("assembly");
  sheet.erase("pixel_size");
  sheet.erase("palette_bgr555");
  sheet["bpp"] = 4;
  sheet["indexed_path"] = "four.png";
  sheet["indexed_sha256"] = core::ComputeSourceArtifactSha256(bytes);
  const auto loaded = Load();
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_EQ(loaded->size(), 1u);
  EXPECT_EQ(loaded->front().id, "fixture.castle-arch");
  EXPECT_EQ(loaded->front().bpp, 4);
  EXPECT_EQ(loaded->front().indexed_pixels, pixels);
  const auto image = AssembleCatalogAsset(*loaded, "fixture.castle-arch");
  ASSERT_TRUE(image.ok());
  EXPECT_EQ(image->indexed_pixels, pixels);
  EXPECT_FALSE(PreviewCatalogTileTransfer(kSheet, std::vector<uint8_t>(4096),
                                          pixels, {0}, 0)
                   .ok());
  sheet["bpp"] = 3;
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(CatalogIndexedPageLoaderTest,
       RejectsUnknownDepthPaletteAndUnboundClaim) {
  const auto valid = sheet;
  for (const auto& depth : nlohmann::json::array({2, 5, "3"})) {
    sheet = valid;
    sheet["bpp"] = depth;
    EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  }
  sheet = valid;
  sheet["palette_bgr555"][1] = 0x8000;
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  sheet = valid;
  sheet["palette_bgr555"][1] = 0;
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  sheet = valid;
  sheet["physical_binding"] = {{"sheet", 0x63}};
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(CatalogIndexedPageLoaderTest, RejectsMalformedAssemblyAndMissingPages) {
  const auto valid = sheet;
  for (const auto& change : std::vector<std::pair<std::string, nlohmann::json>>{
           {"page", 2}, {"page_tile", 64}, {"x", 2}, {"y", 1}, {"h", 1}}) {
    sheet = valid;
    sheet["assembly"][0][change.first] = change.second;
    EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  }
  sheet = valid;
  sheet["assembly"].push_back(sheet["assembly"][0]);
  EXPECT_FALSE(Load().ok());
  sheet = valid;
  sheet["pixel_size"] = {2048, 2048};
  EXPECT_FALSE(Load().ok());
  sheet = valid;
  sheet.erase("assembly");
  EXPECT_FALSE(Load().ok());
  sheet = valid;
  auto loaded = Load();
  ASSERT_TRUE(loaded.ok());
  loaded->pop_back();
  EXPECT_FALSE(AssembleCatalogAsset(*loaded, "fixture.castle-arch").ok());
  EXPECT_EQ(AssembleCatalogAsset(*loaded, "missing").status().code(),
            absl::StatusCode::kNotFound);
}

TEST_F(CatalogIndexedPageLoaderTest, RejectsChangedPageHashAndMalformedPng) {
  Write("page-0.png", "changed");
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kDataLoss);
  Write("page-0.png", png_bytes);
  sheet["pages"][0]["sha256"] = "not-a-hash";
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  sheet["pages"][0]["sha256"] = core::ComputeSourceArtifactSha256("not a PNG");
  Write("page-0.png", "not a PNG");
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(CatalogIndexedPageLoaderTest,
       RejectsWrongPageDimensionsAndPaletteAlpha) {
  std::vector<std::array<uint8_t, 4>> colors;
  for (int i = 0; i < 8; ++i)
    colors.push_back({uint8_t(i * 32), uint8_t(i * 16), uint8_t(i * 8),
                      uint8_t(i == 0 ? 0 : 255)});
  auto png = util::EncodeIndexedPng(64, 64, page_pixels, colors);
  ASSERT_TRUE(png.ok());
  std::string bytes(png->begin(), png->end());
  Write("page-0.png", bytes);
  sheet["pages"][0]["sha256"] = core::ComputeSourceArtifactSha256(bytes);
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  colors[1][3] = 128;
  png = util::EncodeIndexedPng(128, 32, page_pixels, colors);
  ASSERT_TRUE(png.ok());
  bytes.assign(png->begin(), png->end());
  Write("page-0.png", bytes);
  sheet["pages"][0]["sha256"] = core::ComputeSourceArtifactSha256(bytes);
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(CatalogIndexedPageLoaderTest,
       RejectsUndefinedPaletteIndicesAndOpaqueZero) {
  auto bytes = ShortenPngChunk(png_bytes, "PLTE", 6);
  ASSERT_FALSE(bytes.empty());
  bytes = ShortenPngChunk(bytes, "tRNS", 2);
  ASSERT_FALSE(bytes.empty());
  Write("page-0.png", bytes);
  sheet.erase("palette_bgr555");
  sheet["pages"][0]["sha256"] = core::ComputeSourceArtifactSha256(bytes);
  const auto malformed = Load();
  EXPECT_EQ(malformed.status().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_NE(std::string(malformed.status().message()).find("undefined palette"),
            std::string::npos);
  std::vector<std::array<uint8_t, 4>> colors(8, {0, 0, 0, 255});
  const auto png = util::EncodeIndexedPng(128, 32, page_pixels, colors);
  ASSERT_TRUE(png.ok());
  bytes.assign(png->begin(), png->end());
  Write("page-0.png", bytes);
  sheet["pages"][0]["sha256"] = core::ComputeSourceArtifactSha256(bytes);
  const auto opaque = Load();
  EXPECT_EQ(opaque.status().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_NE(
      std::string(opaque.status().message()).find("index0 must be transparent"),
      std::string::npos);
}

TEST_F(CatalogIndexedPageLoaderTest,
       RejectsTraversalAbsoluteEscapeAndSymlinkEscape) {
  const auto valid = sheet;
  for (const std::string& path :
       {"../page-0.png", "sub/../page-0.png", "C:\\outside.png"}) {
    sheet = valid;
    sheet["pages"][0]["path"] = path;
    EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  }
  const auto outside = directory.parent_path() /
                       (directory.filename().string() + "_outside.png");
  {
    std::ofstream output(outside, std::ios::binary);
    output.write(png_bytes.data(), png_bytes.size());
  }
  sheet = valid;
  sheet["pages"][0]["path"] = outside.string();
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  std::error_code error;
  std::filesystem::create_symlink(outside, directory / "escape.png", error);
  if (!error) {
    sheet["pages"][0]["path"] = "escape.png";
    EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  }
  std::filesystem::remove(outside, error);
}

TEST_F(CatalogIndexedPageLoaderTest,
       DistinguishesMissingUnreadableAndDirectory) {
  const auto valid = sheet;
  sheet["pages"][0]["path"] = "missing.png";
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kNotFound);
  sheet = valid;
  sheet["pages"][0]["path"] = ".";
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kFailedPrecondition);
  sheet = valid;
  std::error_code error;
  const auto original =
      std::filesystem::status(directory / "page-0.png").permissions();
  std::filesystem::permissions(directory / "page-0.png",
                               std::filesystem::perms::none, error);
  constexpr auto readable = std::filesystem::perms::owner_read |
                            std::filesystem::perms::group_read |
                            std::filesystem::perms::others_read;
  if (!error &&
      (std::filesystem::status(directory / "page-0.png").permissions() &
       readable) == std::filesystem::perms::none)
    EXPECT_EQ(Load().status().code(), absl::StatusCode::kPermissionDenied);
  std::filesystem::permissions(directory / "page-0.png", original, error);
}

TEST_F(CatalogIndexedPageLoaderTest,
       RejectsOptionalPreviewEscapeAndInvalidPng) {
  sheet["preview_path"] = "../outside.png";
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  sheet["preview_path"] = "missing.png";
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kNotFound);
  Write("preview.png", "not a PNG");
  sheet["preview_path"] = "preview.png";
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(CatalogIndexedPageLoaderTest,
       RejectsAmbiguousPayloadAndPageIdentityCollision) {
  const auto valid = sheet;
  sheet["raw_path"] = "sheet.bin";
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  sheet = valid;
  sheet["source_kind"] = "unknown-image-kind";
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  sheet = valid;
  sheet.erase("pages");
  EXPECT_EQ(Load().status().code(), absl::StatusCode::kInvalidArgument);
  auto second = valid;
  second["id"] = "fixture.castle-arch.page-0";
  second.erase("assembly");
  second.erase("pixel_size");
  second["pages"] = {valid["pages"][0]};
  Write("catalog.json",
        nlohmann::json({{"schema_version", 1}, {"references", {valid, second}}})
            .dump());
  EXPECT_EQ(LoadCatalogSheetSources((directory / "catalog.json").string())
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(CatalogIndexedPageLoaderTest,
       ParsesStatusAndAssociativeLinksInIndexedReferences) {
  sheet["status"] = "approved";
  sheet["linked_maps"] =
      nlohmann::json::array({{{"id", "0x42"}, {"name", "South Harbor"}}, 19});
  sheet["linked_rooms"] = nlohmann::json::array({"0x10B"});
  sheet["linked_sheets"] = nlohmann::json::array({"0xE0", 225});
  sheet["planning_targets"] =
      nlohmann::json::array({"overworld:0x42", "room:0x10B"});
  sheet["linked_sprites"] =
      nlohmann::json::array({{{"id", "0x55"}, {"name", "Harbor NPC"}}});

  auto loaded = Load();
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_FALSE(loaded->empty());
  const auto& first = (*loaded)[0];
  EXPECT_EQ(first.status, "approved");
  ASSERT_EQ(first.linked_maps.size(), 2u);
  EXPECT_EQ(first.linked_maps[0].id, 0x42);
  EXPECT_EQ(first.linked_maps[0].name, "South Harbor");
  EXPECT_EQ(first.linked_maps[1].id, 19);
  ASSERT_EQ(first.linked_rooms.size(), 1u);
  EXPECT_EQ(first.linked_rooms[0].id, 0x10B);
  ASSERT_EQ(first.linked_sprites.size(), 1u);
  EXPECT_EQ(first.linked_sprites[0].id, 0x55);
  EXPECT_EQ(first.linked_sprites[0].name, "Harbor NPC");
  ASSERT_EQ(first.linked_sheets.size(), 2u);
  EXPECT_EQ(first.linked_sheets[0].id, 0xE0);
  EXPECT_EQ(first.linked_sheets[1].id, 225);
  ASSERT_EQ(first.planning_targets.size(), 2u);
  EXPECT_EQ(first.planning_targets[0], "overworld:0x42");
}

class McgfxCatalogTest : public testing::Test {
 protected:
  void SetUp() override {
    directory_ =
        std::filesystem::temp_directory_path() /
        ("yaze_mcgfx_catalog_" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(directory_);

    // Build a 32x32 RGBA test sheet:
    //  - [0..7,   0..15]: red   (240, 20, 20, 255), with (1,1) magenta key
    //  - [8..15,  0..15]: blue  (20, 40, 240, 255)
    //  - [16..31, 0..7]:  green (20, 200, 40, 255)
    //  - [16..31, 8..15]: yellow(240, 220, 20, 255)
    //  - [8..15, 16..23]: white (240, 240, 240, 255) for subtile_center
    std::vector<uint8_t> rgba(32 * 32 * 4, 0);
    auto set_px = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b,
                      uint8_t a) {
      const size_t idx = (static_cast<size_t>(y) * 32 + x) * 4;
      rgba[idx + 0] = r;
      rgba[idx + 1] = g;
      rgba[idx + 2] = b;
      rgba[idx + 3] = a;
    };
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 8; ++x)
        set_px(x, y, 240, 20, 20, 255);
      for (int x = 8; x < 16; ++x)
        set_px(x, y, 20, 40, 240, 255);
    }
    set_px(1, 1, 248, 0, 248, 255);  // MCGFX magenta transparency key
    for (int y = 0; y < 8; ++y)
      for (int x = 16; x < 32; ++x)
        set_px(x, y, 20, 200, 40, 255);
    for (int y = 8; y < 16; ++y)
      for (int x = 16; x < 32; ++x)
        set_px(x, y, 240, 220, 20, 255);
    for (int y = 16; y < 24; ++y)
      for (int x = 8; x < 16; ++x)
        set_px(x, y, 240, 240, 240, 255);

    auto png = util::EncodeRgbaPng(32, 32, rgba);
    ASSERT_TRUE(png.ok()) << png.status();
    std::ofstream out(directory_ / "sheet.png", std::ios::binary);
    out.write(reinterpret_cast<const char*>(png->data()),
              static_cast<std::streamsize>(png->size()));
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(directory_, ec);
  }

  void WriteText(const std::string& name, const std::string& content) {
    std::ofstream out(directory_ / name, std::ios::binary | std::ios::trunc);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
  }

  std::filesystem::path directory_;
};

TEST_F(McgfxCatalogTest,
       ResolvesPortableSheetAndRootWithoutGuessingAMissingFile) {
  test::ScopedEnvVar library("OOS_REFERENCE_LIBRARY", directory_.string());
  WriteText("library.json", R"json({
    "schema_version": 1, "catalog_type": "dungeons",
    "sheet_inventory": {
      "ice": {"path": "$OOS_REFERENCE_LIBRARY/sheet.png"},
      "sheet.png": {"path": "$OOS_REFERENCE_LIBRARY/missing.png"}},
    "source_roots":{"MCGFX":"$OOS_REFERENCE_LIBRARY/."},
    "objects": [
      {"id":"indexed","source_sheet":"ice","bbox":[0,0,8,8]},
      {"id":"rooted","source_sheet":"MCGFX/sheet.png","bbox":[0,0,8,8]},
      {"id":"absent","source_sheet":"sheet.png","bbox":[0,0,8,8]}
    ]})json");
  const auto data =
      LoadCatalogSheetSources((directory_ / "library.json").string());
  ASSERT_TRUE(data.ok()) << data.status();
  ASSERT_EQ(data->size(), 3);
  for (int i : {0, 1}) {
    ASSERT_FALSE((*data)[i].resolved_source_sheet_path.empty());
    EXPECT_TRUE(std::filesystem::equivalent(
        (*data)[i].resolved_source_sheet_path, directory_ / "sheet.png"));
  }
  EXPECT_TRUE((*data)[2].resolved_source_sheet_path.empty());
  EXPECT_EQ((*data)[0].source_sha256.size(), 64);
  EXPECT_EQ((*data)[0].source_sha256, (*data)[1].source_sha256);
  WriteText("stale.json", R"json({
    "schema_version": 1, "catalog_type": "dungeons",
    "sheet_inventory": {"ice": {"path": "$OOS_REFERENCE_LIBRARY/sheet.png",
    "sha256":"0000000000000000000000000000000000000000000000000000000000000000"}},
    "objects": [{"id":"stale","source_sheet":"ice","bbox":[0,0,8,8]}]
  })json");
  EXPECT_EQ(LoadCatalogSheetSources((directory_ / "stale.json").string())
                .status()
                .code(),
            absl::StatusCode::kDataLoss);
}

TEST_F(McgfxCatalogTest, LoadsDirectoryAndReconstructsAllSymmetryModes) {
  nlohmann::ordered_json dungeons_doc = {
      {"schema_version", 1},
      {"catalog_type", "dungeons"},
      {"sheet_inventory", {{"sheet.png", {{"path", "sheet.png"}}}}},
      {"objects",
       {{{"id", "obj_full"},
         {"source_sheet", "sheet.png"},
         {"category", "walls"},
         {"name", "Full Wall"},
         {"bbox", {0, 0, 16, 16}},
         {"tile_dims", {2, 2}},
         {"symmetry_mode", "full"},
         {"alignment_note", "Exact 16x16 crop"}},
        {{"id", "obj_mirror_h"},
         {"source_sheet", "sheet.png"},
         {"category", "doors"},
         {"name", "H-Mirrored Door"},
         {"bbox", {0, 0, 16, 16}},
         {"tile_dims", {2, 2}},
         {"symmetry_mode", "mirror_h_half"},
         {"alignment_note", "Left half mirrored horizontally"}},
        {{"id", "obj_mirror_v"},
         {"source_sheet", "sheet.png"},
         {"category", "walls"},
         {"name", "V-Mirrored Trim"},
         {"bbox", {16, 0, 16, 16}},
         {"tile_dims", {2, 2}},
         {"symmetry_mode", "mirror_v_half"},
         {"alignment_note", "Top half mirrored vertically"}},
        {{"id", "obj_virtual"},
         {"source_sheet",
          "oracles-disasm:ages/tilesetMappings11+paletteData4f70"},
         {"class", "wall_sets"},
         {"name", "Virtual Disasm Wall"},
         {"bbox", {0, 0, 16, 16}},
         {"tile_dims", {2, 2}},
         {"symmetry_mode", "full"},
         {"alignment_note", "Virtual reference"}}}}};

  nlohmann::ordered_json interiors_doc = {
      {"schema", "oos.mcgfx_object_catalog.v1"},
      {"domain", "interiors"},
      {"sheet_inventory", {{"sheet.png", {{"path", "sheet.png"}}}}},
      {"objects",
       {{{"id", "obj_subtile"},
         {"source_sheet", "sheet.png"},
         {"category", "props"},
         {"name", "Subtile Centered Pot"},
         {"bbox", {0, 16, 16, 16}},
         {"tile_dims", {2, 2}},
         {"symmetry_mode", "subtile_8px"},
         {"alignment_note", "8x8 subtile centered in 16x16 canvas"},
         {"rebuild_spec",
          {{"bg_mode", "alpha"},
           {"assembly", "subtile_center"},
           {"subtile_box", {8, 16, 8, 8}}}}}}}};

  // Auxiliary non-catalog JSON in the same directory must be skipped cleanly.
  WriteText("color_theory.json", R"({"schema_version": 1, "cgram": []})");
  WriteText("dungeons_catalog.json", dungeons_doc.dump(2) + "\n");
  WriteText("interiors_catalog.json", interiors_doc.dump(2) + "\n");

  const auto loaded = LoadCatalogSheetSources(directory_.string());
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_EQ(loaded->size(), 5u);

  // Full mode keeps left red, right blue, and keys (1,1) magenta to alpha=0.
  const auto full_art = AssembleCatalogAsset(*loaded, "obj_full");
  ASSERT_TRUE(full_art.ok()) << full_art.status();
  EXPECT_TRUE(full_art->is_rgba);
  EXPECT_EQ(full_art->width, 16);
  EXPECT_EQ(full_art->height, 16);
  EXPECT_EQ(full_art->rgba_pixels[0], 240);
  EXPECT_EQ(full_art->rgba_pixels[2], 20);
  EXPECT_EQ(full_art->rgba_pixels[3], 255);
  EXPECT_EQ(full_art->rgba_pixels[(1 * 16 + 1) * 4 + 3], 0);  // keyed magenta
  EXPECT_EQ(full_art->rgba_pixels[15 * 4 + 0], 20);
  EXPECT_EQ(full_art->rgba_pixels[15 * 4 + 2], 240);
  EXPECT_EQ(full_art->indexed_pixels.size(), 256u);
  EXPECT_EQ(full_art->indexed_pixels[1 * 16 + 1], 0);
  EXPECT_GT(full_art->indexed_pixels[0], 0);

  // mirror_h_half mirrors left red half onto right half.
  const auto h_art = AssembleCatalogAsset(*loaded, "obj_mirror_h");
  ASSERT_TRUE(h_art.ok()) << h_art.status();
  EXPECT_EQ(h_art->width, 16);
  EXPECT_EQ(h_art->height, 16);
  EXPECT_EQ(h_art->rgba_pixels[15 * 4 + 0], 240);
  EXPECT_EQ(h_art->rgba_pixels[15 * 4 + 2], 20);
  EXPECT_EQ(h_art->rgba_pixels[(1 * 16 + 14) * 4 + 3], 0);  // mirrored magenta

  // mirror_v_half mirrors top green half onto bottom half.
  const auto v_art = AssembleCatalogAsset(*loaded, "obj_mirror_v");
  ASSERT_TRUE(v_art.ok()) << v_art.status();
  EXPECT_EQ(v_art->rgba_pixels[0 * 4 + 1], 200);
  EXPECT_EQ(v_art->rgba_pixels[(15 * 16 + 0) * 4 + 1], 200);
  EXPECT_EQ(v_art->rgba_pixels[(15 * 16 + 0) * 4 + 0], 20);

  // subtile_8px centers [8, 16, 8, 8] white square at (4, 4) in 16x16.
  const auto sub_art = AssembleCatalogAsset(*loaded, "obj_subtile");
  ASSERT_TRUE(sub_art.ok()) << sub_art.status();
  EXPECT_EQ(sub_art->width, 16);
  EXPECT_EQ(sub_art->height, 16);
  EXPECT_EQ(sub_art->rgba_pixels[0 * 4 + 3], 0);
  EXPECT_EQ(sub_art->rgba_pixels[(4 * 16 + 4) * 4 + 0], 240);
  EXPECT_EQ(sub_art->rgba_pixels[(4 * 16 + 4) * 4 + 3], 255);

  // Virtual disasm entry loads with metadata & class->category fallback.
  const auto virt_it =
      std::find_if(loaded->begin(), loaded->end(),
                   [](const auto& s) { return s.id == "obj_virtual"; });
  ASSERT_NE(virt_it, loaded->end());
  EXPECT_EQ(virt_it->category, "wall_sets");
  const auto virt_art = AssembleCatalogAsset(*loaded, "obj_virtual");
  ASSERT_TRUE(virt_art.ok()) << virt_art.status();
  EXPECT_EQ(virt_art->width, 16);
  EXPECT_EQ(virt_art->height, 16);
}

TEST_F(McgfxCatalogTest, SaveCatalogEntryBboxUpdatesOnlyTargetAndReloads) {
  nlohmann::ordered_json doc = {
      {"schema_version", 1},
      {"catalog_type", "dungeons"},
      {"sheet_inventory", {{"sheet.png", {{"path", "sheet.png"}}}}},
      {"objects",
       {{{"id", "target_obj"},
         {"source_sheet", "sheet.png"},
         {"category", "doors"},
         {"name", "Target Door"},
         {"bbox", {0, 0, 16, 16}},
         {"tile_dims", {2, 2}},
         {"symmetry_mode", "full"},
         {"alignment_note", "Initial note"},
         {"custom_extra", 42}},
        {{"id", "sibling_obj"},
         {"source_sheet", "sheet.png"},
         {"category", "walls"},
         {"name", "Sibling Wall"},
         {"bbox", {16, 0, 16, 16}},
         {"tile_dims", {2, 2}},
         {"symmetry_mode", "full"},
         {"alignment_note", "Untouched sibling"}}}}};
  const auto cat_path = (directory_ / "dungeons_catalog.json").string();
  WriteText("dungeons_catalog.json", doc.dump(2) + "\n");

  const auto save_status = SaveCatalogEntryBbox(
      cat_path, "target_obj", CatalogArtRect{8, 0, 24, 16}, "mirror_h_half");
  ASSERT_TRUE(save_status.ok()) << save_status;

  // Reject missing entry or invalid symmetry without corrupting the file.
  EXPECT_EQ(
      SaveCatalogEntryBbox(cat_path, "missing", {0, 0, 8, 8}, "full").code(),
      absl::StatusCode::kNotFound);
  EXPECT_EQ(SaveCatalogEntryBbox(cat_path, "target_obj", {0, 0, 8, 8}, "bogus")
                .code(),
            absl::StatusCode::kInvalidArgument);

  std::ifstream in(cat_path);
  const auto saved_json = nlohmann::ordered_json::parse(in);
  ASSERT_EQ(saved_json["objects"].size(), 2u);
  const auto& updated = saved_json["objects"][0];
  EXPECT_EQ(updated["bbox"], nlohmann::ordered_json::array({8, 0, 24, 16}));
  EXPECT_EQ(updated["tile_dims"], nlohmann::ordered_json::array({3, 2}));
  EXPECT_EQ(updated["symmetry_mode"], "mirror_h_half");
  EXPECT_EQ(updated["alignment_note"], "Initial note");
  EXPECT_EQ(updated["custom_extra"], 42);
  // Preserves key order of the untouched object.
  std::vector<std::string> keys;
  for (auto it = updated.begin(); it != updated.end(); ++it)
    keys.push_back(it.key());
  EXPECT_EQ(keys.front(), "id");
  EXPECT_EQ(keys.back(), "custom_extra");
  EXPECT_EQ(saved_json["objects"][1]["bbox"],
            nlohmann::ordered_json::array({16, 0, 16, 16}));

  const auto reloaded = LoadCatalogSheetSources(cat_path);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  ASSERT_EQ(reloaded->size(), 2u);
  EXPECT_EQ((*reloaded)[0].source_bbox, (CatalogArtRect{8, 0, 24, 16}));
  EXPECT_EQ((*reloaded)[0].pixel_width, 24);
  EXPECT_EQ((*reloaded)[0].pixel_height, 16);
  EXPECT_EQ((*reloaded)[0].symmetry_mode, "mirror_h_half");
  EXPECT_EQ((*reloaded)[0].catalog_entry_id, "target_obj");
  EXPECT_FALSE((*reloaded)[0].catalog_file_path.empty());
}

TEST_F(McgfxCatalogTest, LoadsViaCatalogIndexFile) {
  nlohmann::ordered_json sub_doc = {
      {"schema_version", 1},
      {"sheet_inventory", {{"sheet.png", {{"path", "sheet.png"}}}}},
      {"objects",
       {{{"id", "indexed_item"},
         {"source_sheet", "sheet.png"},
         {"category", "props"},
         {"name", "Indexed Item"},
         {"bbox", {0, 0, 8, 8}},
         {"symmetry_mode", "full"}}}}};
  WriteText("sub.json", sub_doc.dump(2) + "\n");
  WriteText("index.json", R"({"catalogs": ["sub.json"]})");

  const auto loaded =
      LoadCatalogSheetSources((directory_ / "index.json").string());
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_EQ(loaded->size(), 1u);
  EXPECT_EQ(loaded->front().id, "indexed_item");
}

TEST(McgfxCatalogOptInTest, OptInRealMcgfxCatalogLoadsAllEntriesAndAssembles) {
  const char* catalog_path = std::getenv("YAZE_TEST_MCGFX_CATALOG");
  if (catalog_path == nullptr || *catalog_path == '\0') {
    GTEST_SKIP()
        << "YAZE_TEST_MCGFX_CATALOG is unset; real MCGFX catalog integration "
           "was not exercised";
  }
  const auto sources = LoadCatalogSheetSources(catalog_path);
  ASSERT_TRUE(sources.ok()) << sources.status();
  EXPECT_GE(sources->size(), 600u);
  int resolved_sheets = 0;
  for (const auto& source : *sources) {
    EXPECT_TRUE(source.is_mcgfx_entry) << source.id;
    EXPECT_FALSE(source.catalog_entry_id.empty());
    EXPECT_FALSE(source.catalog_file_path.empty());
    const auto preview = AssembleCatalogAsset(*sources, source.id);
    ASSERT_TRUE(preview.ok()) << source.id << ": " << preview.status();
    EXPECT_GT(preview->width, 0) << source.id;
    EXPECT_GT(preview->height, 0) << source.id;
    EXPECT_EQ(preview->bpp, 3) << source.id;
    EXPECT_EQ(preview->indexed_pixels.size(),
              static_cast<size_t>(preview->width) * preview->height)
        << source.id;
    if (!source.resolved_source_sheet_path.empty()) {
      ++resolved_sheets;
      EXPECT_TRUE(preview->is_rgba) << source.id;
      EXPECT_EQ(preview->rgba_pixels.size(),
                static_cast<size_t>(preview->width) * preview->height * 4)
          << source.id;
    }
  }
  EXPECT_GT(resolved_sheets, 500);
}

}  // namespace
}  // namespace yaze::editor
