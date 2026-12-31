#include "app/editor/graphics/graphics_scratch_asset.h"
#include "app/editor/graphics/planar_item_frame.h"
#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include "zelda3/graphics/project_graphics_asset_catalog.h"

#include "absl/cleanup/cleanup.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/pixel_editor_panel.h"
#include "app/editor/system/session/background_command_task.h"
#include "app/gfx/resource/arena.h"
#include "gtest/gtest.h"
#include "util/indexed_png.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
class PixelEditorPanelTestPeer {
 public:
  static void BeginStroke(PixelEditorPanel& panel) { panel.BeginStroke(); }
  static void EndStroke(PixelEditorPanel& panel) { panel.EndStroke(); }
  static void Pencil(PixelEditorPanel& panel, int x, int y) {
    panel.ApplyPencil(x, y);
  }
  static void Fill(PixelEditorPanel& panel, int x, int y) {
    panel.ApplyFill(x, y);
  }
};
namespace {

const std::string& ResolvePythonCommandForChildShell() {
  static const std::string* kResolved = []() {
    for (const char* candidate : {"python3", "python"}) {
      BackgroundCommandTask probe;
      if (probe.Start(std::string(candidate) + " -c \"import sys\"", "").ok() &&
          probe.Wait().ok()) {
        return new std::string(candidate);
      }
    }
    return new std::string();
  }();
  return *kResolved;
}

std::string BindResolvedPythonCommand(const std::string& command) {
  const std::string& py = ResolvePythonCommandForChildShell();
  constexpr std::string_view kPrefix = "python3 ";
  if (!py.empty() && command.rfind(kPrefix, 0) == 0) {
    return py + command.substr(kPrefix.size() - 1);
  }
  return command;
}

TEST(GraphicsScratchAssetTest, DecodesSnesPlanesAndTileRows) {
  for (int bpp : {2, 3, 4}) {
    std::vector<uint8_t> bytes(64 * 8 * bpp, 0);
    bytes[0] = 0x80;
    bytes[1] = 0x40;
    bytes[63 * 8 * bpp + 14] = 0x01;
    auto asset = DecodeScratchBin(bytes, bpp, "Golden tiles");
    ASSERT_TRUE(asset.ok()) << asset.status();
    EXPECT_EQ(asset->pixels[0], 1);
    EXPECT_EQ(asset->pixels[1], 2);
    EXPECT_EQ(asset->pixels[31 * 128 + 127], 1);
    auto encoded = EncodeScratchBin(*asset);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
    EXPECT_EQ(*encoded, bytes);
  }
}

TEST(GraphicsScratchAssetTest, RejectsIncompleteTilesAndInvalidColors) {
  EXPECT_FALSE(DecodeScratchBin(std::vector<uint8_t>(1535), 3, "Short").ok());
  EXPECT_FALSE(
      DecodeScratchBin(std::vector<uint8_t>(4096), 8, "Unsupported").ok());
  GraphicsScratchAsset asset;
  asset.name = "Invalid colors";
  asset.bpp = 3;
  asset.pixels[0] = 8;
  EXPECT_FALSE(EncodeScratchBin(asset).ok());
}

TEST(GraphicsScratchAssetTest, LibraryPreservesPixelsPaletteAndStableIds) {
  GraphicsScratchLibrary library;
  GraphicsScratchAsset asset;
  asset.name = "Unplaced tree";
  asset.source = "custom/forest.bin @ 1536";
  asset.palette[2] = 0x7c00;
  asset.pixels[4095] = 2;
  ASSERT_TRUE(library.Add(asset).ok());
  ASSERT_TRUE(library.Add(asset).ok());
  auto restored = GraphicsScratchLibrary::Parse(library.Serialize());
  ASSERT_TRUE(restored.ok()) << restored.status();
  ASSERT_EQ(restored->assets.size(), 2);
  EXPECT_NE(restored->assets[0].id, restored->assets[1].id);
  EXPECT_EQ(restored->assets[0].pixels, asset.pixels);
  EXPECT_EQ(restored->assets[0].palette, asset.palette);
  EXPECT_EQ(restored->assets[0].source, asset.source);
  EXPECT_EQ(restored->next_id, library.next_id);
}

TEST(GraphicsScratchAssetTest,
     RejectsMalformedLibrariesWithoutNarrowingValues) {
  GraphicsScratchLibrary library;
  GraphicsScratchAsset asset;
  asset.name = "Asset";
  ASSERT_TRUE(library.Add(asset).ok());
  auto root = nlohmann::json::parse(library.Serialize());
  root["assets"][0]["pixels"][0] = 256;
  EXPECT_FALSE(GraphicsScratchLibrary::Parse(root.dump()).ok());
  root["assets"][0]["pixels"][0] = 0;
  for (const auto& invalid :
       {nlohmann::json(uint64_t{4294967299}), nlohmann::json(int64_t{-1}),
        nlohmann::json(3.5), nlohmann::json("3")}) {
    root["assets"][0]["bpp"] = invalid;
    EXPECT_FALSE(GraphicsScratchLibrary::Parse(root.dump()).ok()) << invalid;
  }
  root["assets"][0]["bpp"] = 4;
  EXPECT_TRUE(GraphicsScratchLibrary::Parse(root.dump()).ok());
  root["assets"].push_back(root["assets"][0]);
  EXPECT_FALSE(GraphicsScratchLibrary::Parse(root.dump()).ok());
  EXPECT_FALSE(GraphicsScratchLibrary::Parse("{broken").ok());
  root["version"] = 2;
  EXPECT_FALSE(GraphicsScratchLibrary::Parse(root.dump()).ok());
}

class GraphicsScratchFileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    folder_ =
        std::filesystem::temp_directory_path() /
        ("yaze-graphics-scratch-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    ASSERT_TRUE(std::filesystem::create_directory(folder_));
    path_ = folder_ / "library.json";
    bin_ = folder_ / "source.bin";
    std::vector<uint8_t> bytes(1536, 0);
    bytes[0] = 0x80;
    std::ofstream out(bin_, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  }
  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(folder_, error);
  }
  std::string Read() {
    std::ifstream input(path_, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), {});
  }
  struct TwoPageCustomSheetFixture {
    std::filesystem::path bin_path;
    std::vector<uint8_t> page0_bytes;
    std::vector<uint8_t> page1_bytes;
    core::CustomGfxManifest manifest;
  };
  TwoPageCustomSheetFixture BuildTwoPageCustomSheetFixture(
      const std::string& sync_command) {
    const auto data_dir = folder_ / "Data/graphics/custom";
    EXPECT_TRUE(std::filesystem::create_directories(data_dir) ||
                std::filesystem::is_directory(data_dir));

    GraphicsScratchAsset page0_src;
    page0_src.name = "p0";
    page0_src.bpp = 4;
    page0_src.pixels[0] = 9;
    GraphicsScratchAsset page1_src;
    page1_src.name = "p1";
    page1_src.bpp = 4;
    page1_src.pixels[0] = 10;
    auto enc0 = EncodeScratchBin(page0_src);
    auto enc1 = EncodeScratchBin(page1_src);
    EXPECT_TRUE(enc0.ok());
    EXPECT_TRUE(enc1.ok());

    const auto custom_bin = data_dir / "sprite_yaze_4bpp.bin";
    {
      std::ofstream out(custom_bin, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char*>(enc0->data()), enc0->size());
      out.write(reinterpret_cast<const char*>(enc1->data()), enc1->size());
      EXPECT_TRUE(out.good());
    }

    std::string primary_pal(32, '\0');
    primary_pal[18] = 0x1F;  // index 9 = $001F (red)
    std::string alt_pal(32, '\0');
    alt_pal[20] = static_cast<char>(0xE0);
    alt_pal[21] = 0x03;  // index 10 = $03E0 (green)
    alt_pal[24] = 0x00;
    alt_pal[25] = 0x7C;  // index 12 = $7C00 (blue)
    {
      std::ofstream p0(data_dir / "primary.pal", std::ios::binary);
      p0.write(primary_pal.data(), primary_pal.size());
      std::ofstream p1(data_dir / "alt.pal", std::ios::binary);
      p1.write(alt_pal.data(), alt_pal.size());
    }

    const nlohmann::json manifest_json = {
        {"schema_version", 2},
        {"assets",
         {{{"id", "demo_sprite"},
           {"label", "Demo Sprite"},
           {"category", "NPCs"},
           {"yaze_4bpp_bin", "Data/graphics/custom/sprite_yaze_4bpp.bin"},
           {"yaze_pal", "Data/graphics/custom/primary.pal"},
           {"companion_pals", {{"alt", "Data/graphics/custom/alt.pal"}}},
           {"tile_layout",
            {{"sheet_width", 128},
             {"sheet_height", 64},
             {"pages",
              {{{"offset", 0},
                {"hex", "0x0000"},
                {"palette", "primary"},
                {"label", "Page 0"}},
               {{"offset", 2048},
                {"hex", "0x0800"},
                {"palette", "alt"},
                {"label", "Page 1"}}}}}},
           {"guardrails",
            {{"allowed_indices", {0, 9, 10, 11, 12, 13, 14, 15}}}},
           {"sync_command", BindResolvedPythonCommand(sync_command)}}}}};

    auto parsed = core::CustomGfxManifest::Parse(
        manifest_json.dump(), folder_ / "Data/graphics/manifest.json", folder_);
    EXPECT_TRUE(parsed.ok()) << parsed.status();
    return TwoPageCustomSheetFixture{custom_bin, std::move(*enc0),
                                     std::move(*enc1), std::move(*parsed)};
  }
  static std::vector<uint8_t> ReadBinaryFile(
      const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
  }
  std::filesystem::path folder_, path_, bin_;
  GraphicsEditorState state_;
  UndoManager history_;
};

TEST_F(GraphicsScratchFileTest,
       ReplacesBoundPageFromIndexedPngAndPreservesNeighbor) {
  auto fixture = BuildTwoPageCustomSheetFixture("exit 0");
  GraphicsScratchView view(&state_, &history_, path_.string());
  fixture.manifest.assets.front().pages[1].editable_tiles = 1;
  const auto& asset = fixture.manifest.assets.front();
  ASSERT_TRUE(view.OpenCustomSheetPage(fixture.manifest, asset, 1).ok());
  const auto replacement = (folder_ / "replace.png").string();
  auto pixels = view.library().assets.back().pixels;
  const std::vector<std::array<uint8_t, 4>> palette(16, {0, 0, 0, 255});
  auto write = [&](uint8_t color) {
    pixels[0] = color;
    auto png = util::EncodeIndexedPng(128, 32, pixels, palette);
    ASSERT_TRUE(png.ok());
    ASSERT_TRUE(util::WriteBinaryFile(replacement, *png).ok());
  };
  write(1);
  ASSERT_FALSE(view.ReplaceCustomPage(view.selected_id(), replacement).ok());
  EXPECT_FALSE(view.IsAssetDirty(view.selected_id()));
  pixels[8] = 11;
  write(12);
  EXPECT_FALSE(view.ReplaceCustomPage(view.selected_id(), replacement).ok());
  EXPECT_FALSE(view.PaintSelectedPixel(8, 0, 11).ok());
  pixels[8] = 0;
  write(12);
  ASSERT_TRUE(view.ReplaceCustomPage(view.selected_id(), replacement).ok());
  const auto saved_status = view.SaveAndSyncSelected();
  ASSERT_TRUE(saved_status.ok()) << saved_status;
  const auto sync_status = view.WaitForSync();
  ASSERT_TRUE(sync_status.ok()) << sync_status;
  const auto saved = ReadBinaryFile(fixture.bin_path);
  EXPECT_TRUE(std::equal(fixture.page0_bytes.begin(), fixture.page0_bytes.end(),
                         saved.begin()));
  GraphicsScratchView reopened(&state_, &history_,
                               (folder_ / "reopened.json").string());
  ASSERT_TRUE(reopened.OpenCustomSheetPage(fixture.manifest, asset, 1).ok());
  EXPECT_EQ(reopened.library().assets.back().pixels, pixels);
}

TEST_F(GraphicsScratchFileTest, CopiesOneTileAcrossPagesAndUndoesTheWholeTile) {
  auto fixture = BuildTwoPageCustomSheetFixture("exit 0");
  auto& asset = fixture.manifest.assets.front();
  asset.pages[1].editable_tiles = 2;
  GraphicsScratchView view(&state_, &history_, path_.string());
  ASSERT_TRUE(view.OpenCustomSheetPage(fixture.manifest, asset, 0).ok());
  const auto donor = view.selected_id();
  ASSERT_TRUE(view.PaintSelectedPixel(0, 0, 12).ok());
  ASSERT_TRUE(view.OpenCustomSheetPage(fixture.manifest, asset, 1).ok());
  const auto target = view.selected_id();
  const auto before = view.AssetById(target)->pixels;
  EXPECT_FALSE(view.CopyTileFrom(donor, 0, 0).ok());
  EXPECT_EQ(view.AssetById(target)->pixels, before);
  ASSERT_TRUE(view.CopyTileFrom(donor, 0, 1).ok());
  auto expected = before;
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x)
      expected[y * 128 + 8 + x] = view.AssetById(donor)->pixels[y * 128 + x];
  EXPECT_EQ(view.AssetById(target)->pixels, expected);
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_EQ(view.AssetById(target)->pixels, before);
  ASSERT_TRUE(history_.Redo().ok());
  EXPECT_EQ(view.AssetById(target)->pixels, expected);
}

TEST_F(GraphicsScratchFileTest, ImportsSavesReopensAndUndoesDetachedAssets) {
  GraphicsScratchView view(&state_, &history_, path_.string());
  ASSERT_TRUE(view.ImportBin(bin_.string(), 3, 0).ok());
  ASSERT_EQ(view.library().assets.size(), 1);
  EXPECT_FALSE(view.HasPendingChanges());
  EXPECT_TRUE(state_.modified_sheets.empty());
  GraphicsScratchView reopened(&state_, &history_, path_.string());
  ASSERT_EQ(reopened.library().assets.size(), 1);
  EXPECT_EQ(reopened.library().assets[0].pixels[0], 1);
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_TRUE(view.HasPendingChanges());
  ASSERT_TRUE(view.Flush().ok());
  EXPECT_TRUE(view.library().assets.empty());
  ASSERT_TRUE(history_.Redo().ok());
  ASSERT_TRUE(view.Flush().ok());
  EXPECT_EQ(view.library().assets.size(), 1);
}

TEST_F(GraphicsScratchFileTest, ItemFramesProjectRoundTrip) {
  const char* source = std::getenv("YAZE_ITEM_SOURCE_ROOT");
  if (!source)
    GTEST_SKIP() << "Set YAZE_ITEM_SOURCE_ROOT to a project code folder";
  const auto catalog = zelda3::DiscoverProjectGraphicsAssets(source);
  int checked = 0;
  for (const auto& dir :
       {"Data/graphics/items", "Data/graphics/item_receipts", "Items/gfx"}) {
    for (const auto& entry : std::filesystem::directory_iterator(
             std::filesystem::path(source) / dir)) {
      const auto& file = entry.path();
      const auto ext = file.extension();
      if (ext != ".2bpp" && ext != ".3bpp" && ext != ".4bpp" && ext != ".bin")
        continue;
      SCOPED_TRACE(file.string());
      if (ext != ".bin") {
        EXPECT_TRUE(std::any_of(catalog.begin(), catalog.end(),
                                [&](const auto& a) { return a.path == file; }));
      }
      // Source is read only. Exercise the actual project writer on a copy.
      const auto copy =
          folder_ / (std::to_string(checked++) + file.filename().string());
      std::filesystem::copy_file(file, copy);
      const auto before = ReadBinaryFile(copy);
      const int depth = ext == ".2bpp" ? 2 : ext == ".3bpp" ? 3 : 4;
      UndoManager history;
      GraphicsScratchView view(&state_, &history, copy.string() + ".json");
      ASSERT_TRUE(view.OpenProjectSourcePage(copy.string(), depth, 0).ok());
      const auto* asset = view.AssetById(view.selected_id());
      ASSERT_NE(asset, nullptr);
      const int last = asset->TileCount() - 1;
      const int pos = PlanarItemFrame{1, 1, last}.Pixel(7, 7, last + 1);
      ASSERT_TRUE(
          view.PaintSelectedPixel(pos % 128, pos / 128, asset->pixels[pos] ^ 1)
              .ok());
      ASSERT_TRUE(view.SaveProjectPages().ok());
      auto expected = before;
      expected[last * 8 * depth + 14] ^= 1;
      EXPECT_EQ(ReadBinaryFile(copy), expected);
    }
  }
  EXPECT_GT(checked, 0);
  RecordProperty("item_files", checked);
}

TEST_F(GraphicsScratchFileTest, ItemFramesEditUndoRetryReopen) {
  const auto file = folder_ / "gust_jar_gbc.4bpp";
  const std::vector<uint8_t> base(1280, 0);
  std::ofstream(file, std::ios::binary)
      .write(reinterpret_cast<const char*>(base.data()), base.size());
  GraphicsScratchView view(&state_, &history_, path_.string());
  ASSERT_TRUE(view.OpenProjectSourcePage(file.string(), 4, 0).ok());
  const auto id = view.selected_id();
  const PlanarItemFrame down{2, 2, 9};
  EXPECT_EQ(down.Label(file.filename().string(), 9), "Down charged");
  EXPECT_EQ(down.Pixel(16, 15, 40), -1);
  EXPECT_EQ(down.Pixel(15, 15, 39), -1);
  for (int x : {0, 15}) {
    const int pos = down.Pixel(x, 15, 40);
    ASSERT_TRUE(view.PaintSelectedPixel(pos % 128, pos / 128, 1).ok());
  }
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_EQ(view.AssetById(id)->pixels[down.Pixel(15, 15, 40)], 0);
  ASSERT_TRUE(history_.Redo().ok());
  EXPECT_FALSE(
      view.SaveProjectPages([] { return absl::AbortedError("Conflict"); })
          .ok());
  EXPECT_EQ(ReadBinaryFile(file), base);
  EXPECT_EQ(view.selected_id(), id);
  ASSERT_TRUE(view.SaveProjectPages().ok());
  auto expected = base;
  expected[38 * 32 + 14] = 128;
  expected[39 * 32 + 14] = 1;
  EXPECT_EQ(ReadBinaryFile(file), expected);
  GraphicsScratchView reopened(&state_, &history_, path_.string());
  ASSERT_TRUE(reopened.OpenProjectSourcePage(file.string(), 4, 0).ok());
  EXPECT_EQ(reopened.AssetById(reopened.selected_id())
                ->pixels[down.Pixel(15, 15, 40)],
            1);
}

TEST_F(GraphicsScratchFileTest,
       ProjectSourceSavesFinalTilesAndPreservesNeighborPages) {
  for (int depth : {2, 3, 4}) {
    const size_t page = 64 * 8 * depth;
    const int last_tiles = depth == 2 ? 58 : 4;
    const size_t tail = last_tiles * 8 * depth;
    const auto file = folder_ / ("icons" + std::to_string(depth) + ".bin");
    const std::vector<uint8_t> baseline(page + tail, 0);
    {
      std::ofstream out(file, std::ios::binary);
      out.write(reinterpret_cast<const char*>(baseline.data()),
                baseline.size());
    }
    GraphicsScratchView view(&state_, &history_, path_.string());
    ASSERT_TRUE(view.OpenProjectSourcePage(file.string(), depth, page).ok());
    const auto id = view.selected_id();
    ASSERT_EQ(view.AssetById(id)->TileCount(), last_tiles);
    const int x = (last_tiles - 1) % 16 * 8 + 7;
    const int y = (last_tiles - 1) / 16 * 8 + 7;
    EXPECT_FALSE(
        view.PaintSelectedPixel(last_tiles % 16 * 8, last_tiles / 16 * 8, 1)
            .ok());
    ASSERT_TRUE(view.PaintSelectedPixel(x, y, 1).ok());
    ASSERT_TRUE(view.OpenProjectSourcePage(file.string(), depth, page).ok());
    EXPECT_EQ(view.selected_id(), id);
    EXPECT_EQ(view.AssetById(id)->pixels[y * 128 + x], 1);
    ASSERT_TRUE(view.HasPendingChanges());
    ASSERT_TRUE(view.SaveProjectPages().ok());
    auto expected = baseline;
    expected[page + (last_tiles - 1) * 8 * depth + 14] = 1;
    EXPECT_EQ(ReadBinaryFile(file), expected);
    GraphicsScratchView reopened(&state_, &history_, path_.string());
    ASSERT_TRUE(
        reopened.OpenProjectSourcePage(file.string(), depth, page).ok());
    EXPECT_FALSE(reopened.IsAssetDirty(reopened.selected_id()));
    EXPECT_EQ(reopened.AssetById(id)->pixels[y * 128 + x], 1);
  }
}

TEST_F(GraphicsScratchFileTest,
       ProjectSourceKeepsDraftOnConflictAndRestoresSourceOnFailedSave) {
  GraphicsScratchView view(&state_, &history_, path_.string());
  ASSERT_TRUE(view.OpenProjectSourcePage(bin_.string(), 3, 0).ok());
  const auto id = view.selected_id();
  const auto base = ReadBinaryFile(bin_);
  ASSERT_TRUE(view.PaintSelectedPixel(0, 0, 2).ok());
  auto saved = view.SaveProjectPages(
      [] { return absl::AbortedError("Project save conflict"); });
  EXPECT_EQ(saved.code(), absl::StatusCode::kAborted);
  EXPECT_EQ(ReadBinaryFile(bin_), base);
  EXPECT_EQ(view.AssetById(id)->pixels[0], 2);
  EXPECT_TRUE(view.IsAssetDirty(id));
  {
    std::fstream disk(bin_, std::ios::binary | std::ios::in | std::ios::out);
    disk.put('Z');
  }
  const auto concurrent = ReadBinaryFile(bin_);
  EXPECT_FALSE(view.SaveProjectPages().ok());
  EXPECT_EQ(ReadBinaryFile(bin_), concurrent);
  EXPECT_FALSE(view.OpenProjectSourcePage(bin_.string(), 3, 0).ok());
  EXPECT_EQ(view.library().assets.size(), 1u);
  EXPECT_EQ(view.AssetById(id)->pixels[0], 2);
  EXPECT_FALSE(view.OpenProjectSourcePage(bin_.string(), 2, 1).ok());
  EXPECT_FALSE(view.OpenProjectSourcePage(bin_.string(), 3, 1536).ok());
  std::ofstream(bin_, std::ios::binary | std::ios::app).put('Z');
  EXPECT_FALSE(view.OpenProjectSourcePage(bin_.string(), 3, 0).ok());
}

TEST_F(GraphicsScratchFileTest, FailedSaveRetainsPendingAsset) {
  GraphicsScratchView view(&state_, &history_,
                           (folder_ / "absent" / "library.json").string());
  EXPECT_FALSE(view.ImportBin(bin_.string(), 3, 0).ok());
  EXPECT_TRUE(view.HasPendingChanges());
  EXPECT_EQ(view.library().assets.size(), 1);
  EXPECT_TRUE(history_.CanUndo());
}

TEST_F(GraphicsScratchFileTest, InvalidExistingFileIsNeverReplaced) {
  {
    std::ofstream out(path_);
    out << "{recovery data";
  }
  GraphicsScratchView view(&state_, &history_, path_.string());
  EXPECT_FALSE(view.ImportBin(bin_.string(), 3, 0).ok());
  EXPECT_EQ(Read(), "{recovery data");
  EXPECT_FALSE(view.HasPendingChanges());
}

TEST_F(GraphicsScratchFileTest, AnotherSessionCannotReplaceNewLibrary) {
  GraphicsScratchView first(&state_, &history_, path_.string());
  UndoManager second_history;
  GraphicsScratchView second(&state_, &second_history, path_.string());
  ASSERT_TRUE(first.ImportBin(bin_.string(), 3, 0).ok());
  const auto original = Read();
  EXPECT_FALSE(second.ImportBin(bin_.string(), 3, 0).ok());
  EXPECT_TRUE(second.HasPendingChanges());
  EXPECT_EQ(Read(), original);
}

TEST_F(GraphicsScratchFileTest, RejectsInvalidRangeBeforeCreatingAsset) {
  GraphicsScratchView view(&state_, &history_, path_.string());
  EXPECT_FALSE(view.ImportBin(bin_.string(), 3, SIZE_MAX).ok());
  EXPECT_TRUE(view.library().assets.empty());
  EXPECT_FALSE(std::filesystem::exists(path_));
}

TEST_F(GraphicsScratchFileTest, CapturesSourcePaletteInsteadOfFullBank) {
  auto data = std::make_unique<zelda3::GameData>();
  data->graphics_buffer.resize(223 * 4096, 1);
  data->sheet_store.MarkAllSheetsChanged();
  auto& arena = gfx::Arena::Get();
  const auto* old_owner = arena.gfx_sheets_owner();
  auto& bitmap = arena.mutable_gfx_sheets()->at(0);
  auto saved_bitmap = std::move(bitmap);
  const absl::Cleanup cleanup = [&] {
    bitmap = std::move(saved_bitmap);
    arena.set_gfx_sheets_owner(old_owner);
    arena.ClearTextureQueue();
  };
  bitmap.Create(128, 32, 8, std::vector<uint8_t>(4096, 1));
  bitmap.SetPalette(gfx::SnesPalette(std::vector<uint16_t>(256, 0x001f)));
  arena.set_gfx_sheets_owner(data.get());
  AttachSheetStore(state_, data.get());
  const std::vector<uint16_t> colors{0,      0x03e0, 0x7c00, 0x03ff,
                                     0x7fe0, 0x7c1f, 0x4210, 0x7fff};
  GraphicsEditContext source;
  source.owner = data.get();
  source.targets.push_back(
      {.sheet_id = 0, .palette = gfx::SnesPalette(colors)});
  state_.source_context = std::move(source);
  GraphicsScratchView view(&state_, &history_, path_.string());
  ASSERT_TRUE(view.CaptureSheet().ok());
  ASSERT_EQ(view.library().assets.size(), 1);
  const auto& captured = view.library().assets.front();
  for (size_t i = 0; i < colors.size(); ++i)
    EXPECT_EQ(captured.palette[i], colors[i]);
  EXPECT_EQ(captured.pixels, std::vector<uint8_t>(4096, 1));
  EXPECT_NE(captured.palette[1], bitmap.palette()[1].snes());
  GraphicsScratchView reopened(&state_, &history_, path_.string());
  ASSERT_EQ(reopened.library().assets.size(), 1);
  EXPECT_EQ(reopened.library().assets.front().palette, captured.palette);
  EXPECT_TRUE(state_.modified_sheets.empty());
}

TEST_F(GraphicsScratchFileTest,
       RefusesReadOnlyAndReservedSheetsWithoutMutation) {
  auto data = std::make_unique<zelda3::GameData>();
  data->graphics_buffer.resize(223 * 4096, 0);
  data->sheet_store.MarkAllSheetsChanged();
  auto& arena = gfx::Arena::Get();
  const auto* old_owner = arena.gfx_sheets_owner();
  const absl::Cleanup cleanup = [&] {
    arena.set_gfx_sheets_owner(old_owner);
    arena.ClearTextureQueue();
  };
  arena.set_gfx_sheets_owner(data.get());
  AttachSheetStore(state_, data.get());
  GraphicsScratchView view(&state_, &history_, path_.string());
  ASSERT_TRUE(view.ImportBin(bin_.string(), 3, 0).ok());
  const auto pixels = data->graphics_buffer;
  const auto history_size = history_.UndoStackSize();
  const auto library = Read();
  state_.current_sheet_id = 113;  // Compressed 2bpp has no writable sheet path.
  EXPECT_EQ(view.ApplyToSheet().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(data->graphics_buffer, pixels);
  EXPECT_EQ(history_.UndoStackSize(), history_size);
  EXPECT_TRUE(state_.modified_sheets.empty());
  state_.current_sheet_id = 0;
  view.SetApplyValidator([](uint16_t) {
    return absl::FailedPreconditionError("Sheet reserved by project");
  });
  EXPECT_EQ(view.ApplyToSheet().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(data->graphics_buffer, pixels);
  EXPECT_EQ(history_.UndoStackSize(), history_size);
  EXPECT_TRUE(state_.modified_sheets.empty());
  EXPECT_EQ(Read(), library);
}

TEST_F(GraphicsScratchFileTest, RefusesFourBppColorsWithoutMutatingSession) {
  auto data = std::make_unique<zelda3::GameData>();
  data->graphics_buffer.resize(223 * 4096, 0);
  data->sheet_store.MarkAllSheetsChanged();
  auto& arena = gfx::Arena::Get();
  const auto* old_owner = arena.gfx_sheets_owner();
  const absl::Cleanup cleanup = [&] {
    arena.set_gfx_sheets_owner(old_owner);
    arena.ClearTextureQueue();
  };
  arena.set_gfx_sheets_owner(data.get());
  AttachSheetStore(state_, data.get());
  std::vector<uint8_t> bytes(2048, 0);
  bytes[17] = 0x80;  // Fourth SNES plane: raw index 8 at pixel (0, 0).
  {
    std::ofstream output(bin_, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    ASSERT_TRUE(output.good());
  }
  GraphicsScratchView view(&state_, &history_, path_.string());
  ASSERT_TRUE(view.ImportBin(bin_.string(), 4, 0).ok());
  ASSERT_EQ(view.library().assets.front().pixels[0], 8);
  const auto pixels = data->graphics_buffer;
  const auto history_size = history_.UndoStackSize();
  const auto revision = data->sheet_store.Revision(0);
  EXPECT_EQ(view.ApplyToSheet().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(data->graphics_buffer, pixels);
  EXPECT_EQ(data->sheet_store.Revision(0), revision);
  EXPECT_EQ(history_.UndoStackSize(), history_size);
  EXPECT_TRUE(state_.modified_sheets.empty());
  GraphicsScratchView reopened(&state_, &history_, path_.string());
  ASSERT_EQ(reopened.library().assets.size(), 1);
  EXPECT_EQ(reopened.library().assets.front().pixels[0], 8);
}

TEST_F(GraphicsScratchFileTest, ApplyUsesSessionStoreAndOneUndoStep) {
  auto data = std::make_unique<zelda3::GameData>();
  data->graphics_buffer.resize(223 * 4096, 0);
  data->sheet_store.MarkAllSheetsChanged();
  auto& arena = gfx::Arena::Get();
  const auto* old_owner = arena.gfx_sheets_owner();
  auto& bitmap = arena.mutable_gfx_sheets()->at(0);
  auto saved_bitmap = std::move(bitmap);
  const absl::Cleanup cleanup = [&] {
    bitmap = std::move(saved_bitmap);
    arena.set_gfx_sheets_owner(old_owner);
    arena.ClearTextureQueue();
  };
  bitmap.Create(128, 32, 8, std::vector<uint8_t>(4096, 0));
  arena.set_gfx_sheets_owner(data.get());
  AttachSheetStore(state_, data.get());
  GraphicsScratchView view(&state_, &history_, path_.string());
  ASSERT_TRUE(view.ImportBin(bin_.string(), 3, 0).ok());
  EXPECT_EQ(data->sheet_store.Sheet(0)[0], 0);
  EXPECT_TRUE(view.ApplyToSheet().ok());
  EXPECT_EQ(data->sheet_store.Sheet(0)[0], 1);
  EXPECT_TRUE(state_.modified_sheets.count(0));
  EXPECT_TRUE(history_.Undo().ok());
  EXPECT_EQ(data->sheet_store.Sheet(0)[0], 0);
}

TEST_F(GraphicsScratchFileTest,
       OpensCustomManifestPageAutoLoadsPaletteGuardsIndicesAndSyncs) {
  const std::string& python_exe = ResolvePythonCommandForChildShell();
  if (python_exe.empty()) {
    GTEST_SKIP() << "Working python3/python executable not found on child PATH";
  }
  const auto data_dir = folder_ / "Data/graphics/custom";
  ASSERT_TRUE(std::filesystem::create_directories(data_dir));

  // Two 4BPP pages (4096 bytes total). Page 0 starts with pixel 0 = index 9;
  // Page 1 (offset 2048) starts with pixel 0 = index 10.
  GraphicsScratchAsset page0_src;
  page0_src.name = "p0";
  page0_src.bpp = 4;
  page0_src.pixels[0] = 9;
  GraphicsScratchAsset page1_src;
  page1_src.name = "p1";
  page1_src.bpp = 4;
  page1_src.pixels[0] = 10;
  auto enc0 = EncodeScratchBin(page0_src);
  auto enc1 = EncodeScratchBin(page1_src);
  ASSERT_TRUE(enc0.ok());
  ASSERT_TRUE(enc1.ok());

  const auto custom_bin = data_dir / "sprite_yaze_4bpp.bin";
  {
    std::ofstream out(custom_bin, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(enc0->data()), enc0->size());
    out.write(reinterpret_cast<const char*>(enc1->data()), enc1->size());
    ASSERT_TRUE(out.good());
  }

  // Primary & companion 32-byte BGR555 .pal files.
  std::string primary_pal(32, '\0');
  primary_pal[18] = 0x1F;  // index 9 = $001F (red)
  std::string alt_pal(32, '\0');
  alt_pal[20] = static_cast<char>(0xE0);
  alt_pal[21] = 0x03;  // index 10 = $03E0 (green)
  alt_pal[24] = 0x00;
  alt_pal[25] = 0x7C;  // index 12 = $7C00 (blue)
  {
    std::ofstream p0(data_dir / "primary.pal", std::ios::binary);
    p0.write(primary_pal.data(), primary_pal.size());
    std::ofstream p1(data_dir / "alt.pal", std::ios::binary);
    p1.write(alt_pal.data(), alt_pal.size());
  }

  const std::string manifest_json = R"json({
    "schema_version": 2,
    "assets": [
      {
        "id": "demo_sprite",
        "label": "Demo Sprite",
        "category": "NPCs",
        "yaze_4bpp_bin": "Data/graphics/custom/sprite_yaze_4bpp.bin",
        "yaze_pal": "Data/graphics/custom/primary.pal",
        "companion_pals": {
          "alt": "Data/graphics/custom/alt.pal"
        },
        "tile_layout": {
          "sheet_width": 128,
          "sheet_height": 64,
          "pages": [
            {"offset": 0, "hex": "0x0000", "palette": "primary", "label": "Page 0"},
            {"offset": 2048, "hex": "0x0800", "palette": "alt", "label": "Page 1"}
          ]
        },
        "guardrails": {
          "allowed_indices": [0, 9, 10, 11, 12, 13, 14, 15]
        },
        "sync_command": "__PYTHON__ -c \"import pathlib; pathlib.Path('synced.txt').write_text('{id}')\""
      }
    ]
  })json";

  std::string bound_manifest = manifest_json;
  const auto placeholder = bound_manifest.find("__PYTHON__");
  ASSERT_NE(placeholder, std::string::npos);
  bound_manifest.replace(placeholder, std::string("__PYTHON__").size(),
                         python_exe);

  auto manifest = core::CustomGfxManifest::Parse(
      bound_manifest, folder_ / "Data/graphics/manifest.json", folder_);
  ASSERT_TRUE(manifest.ok()) << manifest.status();

  GraphicsScratchView view(&state_, &history_, path_.string());
  ASSERT_TRUE(view.OpenCustomSheetPage(*manifest, manifest->assets[0], 1).ok());
  ASSERT_EQ(view.library().assets.size(), 1u);
  const auto& opened = view.library().assets.front();
  EXPECT_EQ(opened.pixels[0], 10);
  EXPECT_EQ(opened.palette[10], 0x03E0u);
  EXPECT_EQ(opened.palette[12], 0x7C00u);

  // Forbidden index guard refuses painting and color-id swaps into locked IDs.
  EXPECT_TRUE(view.IsColorAllowedForSelected(0));
  EXPECT_TRUE(view.IsColorAllowedForSelected(12));
  EXPECT_FALSE(view.IsColorAllowedForSelected(3));
  EXPECT_FALSE(view.PaintSelectedPixel(0, 0, 3).ok());
  EXPECT_EQ(view.library().assets.front().pixels[0], 10);

  auto bad_swap = MakeColorIdSwap(4, 10, 4);
  ASSERT_TRUE(bad_swap.ok());
  EXPECT_FALSE(
      view.SwapColorIds(WholeScratchAssetSelection(opened.id), *bad_swap).ok());
  EXPECT_EQ(view.library().assets.front().pixels[0], 10);

  // Allowed pixel paint succeeds and persists via SaveAndSyncSelected.
  ASSERT_TRUE(view.PaintSelectedPixel(0, 0, 12).ok());
  EXPECT_EQ(view.library().assets.front().pixels[0], 12);

  // Scratch library v1 JSON remains strictly valid (no extra fields leaked).
  EXPECT_TRUE(GraphicsScratchLibrary::Parse(Read()).ok());

  ASSERT_TRUE(view.SaveAndSyncSelected().ok());
  ASSERT_TRUE(view.WaitForSync().ok());
  const auto snap = view.GetSyncSnapshot();
  EXPECT_TRUE(snap.finished);
  EXPECT_EQ(snap.exit_code, 0);

  // Verify page 1 updated in-place while page 0 stayed byte-exact.
  std::ifstream bin_in(custom_bin, std::ios::binary);
  std::vector<uint8_t> disk_bin((std::istreambuf_iterator<char>(bin_in)), {});
  ASSERT_EQ(disk_bin.size(), 4096u);
  EXPECT_TRUE(std::equal(enc0->begin(), enc0->end(), disk_bin.begin()));
  std::vector<uint8_t> page1_disk(disk_bin.begin() + 2048, disk_bin.end());
  auto decoded_p1 = DecodeScratchBin(page1_disk, 4, "check");
  ASSERT_TRUE(decoded_p1.ok());
  EXPECT_EQ(decoded_p1->pixels[0], 12);

  // Sync command ran in code_root with substituted asset id.
  std::ifstream marker(folder_ / "synced.txt");
  std::string marker_text((std::istreambuf_iterator<char>(marker)), {});
  EXPECT_EQ(marker_text, "demo_sprite");
}

TEST_F(GraphicsScratchFileTest,
       PerAssetDirtyDuplicateRenameAndUnified4BppPixelEditorTools) {
  GraphicsScratchView view(&state_, &history_, path_.string());
  std::array<uint16_t, 16> pal{};
  for (int i = 0; i < 16; ++i)
    pal[i] = static_cast<uint16_t>(i * 0x0421);

  ASSERT_TRUE(view.CreateBlankAsset("Hero Mask", 4, pal).ok());
  const uint64_t id1 = view.selected_id();
  EXPECT_FALSE(view.IsAssetDirty(id1));  // Flushed cleanly after Record.

  // Auto-named Duplicate generates unique copy names cleanly.
  ASSERT_TRUE(view.DuplicateSelected().ok());
  const uint64_t id2 = view.selected_id();
  ASSERT_NE(id1, id2);
  EXPECT_EQ(view.AssetById(id2)->name, "Hero Mask copy");

  ASSERT_TRUE(view.SelectAsset(id1));
  ASSERT_TRUE(view.DuplicateSelected().ok());
  const uint64_t id3 = view.selected_id();
  EXPECT_EQ(view.AssetById(id3)->name, "Hero Mask copy 2");

  ASSERT_TRUE(view.RenameSelected("Farore Side").ok());
  EXPECT_EQ(view.AssetById(id3)->name, "Farore Side");

  // Open asset 1 in unified PixelEditorPanel and verify 4BPP painting,
  // Mirror-X symmetry, Flip H, Rotate 90 CW, Nudge, per-asset dirty tracking,
  // and single-stroke Undo.
  PixelEditorPanel pixel(&state_, nullptr, &history_);
  pixel.SetScratchView(&view);
  state_.OpenScratchAssetInPixelEditor(id1);
  state_.current_color_index = 14;  // > 7 requires true 4bpp!
  state_.symmetry_mode = PixelSymmetryMode::kMirrorX;
  state_.symmetry_scope = PixelSymmetryScope::kTile8x8;

  PixelEditorPanelTestPeer::BeginStroke(pixel);
  PixelEditorPanelTestPeer::Pencil(pixel, 1, 2);
  EXPECT_TRUE(view.IsAssetDirty(id1));
  EXPECT_FALSE(view.IsAssetDirty(id2));
  PixelEditorPanelTestPeer::EndStroke(pixel);

  const auto* asset1 = view.AssetById(id1);
  ASSERT_NE(asset1, nullptr);
  EXPECT_EQ(asset1->pixels[2 * 128 + 1], 14);
  EXPECT_EQ(asset1->pixels[2 * 128 + 6], 14);  // Mirror X inside 8x8 tile.

  // Select top-left 8x8 tile, rotate 90° CW: (1,2) -> (5,1), (6,2) -> (5,6).
  state_.symmetry_mode = PixelSymmetryMode::kNone;
  state_.selection.x = 0;
  state_.selection.y = 0;
  state_.selection.width = 8;
  state_.selection.height = 8;
  state_.selection.is_active = true;
  state_.selection.is_floating = false;
  pixel.TransformRotate90CW();
  EXPECT_EQ(view.AssetById(id1)->pixels[1 * 128 + 5], 14);
  EXPECT_EQ(view.AssetById(id1)->pixels[6 * 128 + 5], 14);

  // Nudge right by 1px: (5,1) -> (6,1).
  pixel.TransformNudge(1, 0);
  EXPECT_EQ(view.AssetById(id1)->pixels[1 * 128 + 6], 14);

  // Undo nudge -> restores (5,1).
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_EQ(view.AssetById(id1)->pixels[1 * 128 + 5], 14);
  EXPECT_EQ(view.AssetById(id1)->pixels[1 * 128 + 6], 0);
}

TEST_F(GraphicsScratchFileTest,
       FailedProjectSaveRestoresBothCharacterPagesForRetry) {
  if (ResolvePythonCommandForChildShell().empty())
    GTEST_SKIP() << "Python is required for the fixture's source converter";
  auto fixture = BuildTwoPageCustomSheetFixture("python3 -c \"pass\"");
  const auto original = ReadBinaryFile(fixture.bin_path);
  GraphicsScratchView view(&state_, &history_, path_.string());
  std::array<uint64_t, 2> ids;
  for (size_t i = 0; i < ids.size(); ++i) {
    ASSERT_TRUE(view.OpenCustomSheetPage(fixture.manifest,
                                         fixture.manifest.assets[0], i)
                    .ok());
    ids[i] = view.selected_id();
    const int before = view.AssetById(ids[i])->pixels[0];
    ASSERT_TRUE(view.ApplyCharacterPixels(ids[i], {{0, 0, before, 12}}).ok());
  }
  auto saved = view.SaveProjectPages([&] {
    EXPECT_NE(ReadBinaryFile(fixture.bin_path), original);
    return absl::AbortedError("Project changed during Save");
  });
  EXPECT_EQ(saved.code(), absl::StatusCode::kAborted);
  EXPECT_EQ(ReadBinaryFile(fixture.bin_path), original);
  for (auto id : ids) {
    EXPECT_EQ(view.AssetById(id)->pixels[0], 12);
    EXPECT_TRUE(view.IsAssetDirty(id));
  }
  ASSERT_TRUE(view.SaveProjectPages().ok());
  EXPECT_NE(ReadBinaryFile(fixture.bin_path), original);
  for (auto id : ids)
    EXPECT_FALSE(view.IsAssetDirty(id));
}

TEST_F(GraphicsScratchFileTest,
       FailedSaveAndSyncRestoresPriorBinAndPreservesDirtyState) {
  if (ResolvePythonCommandForChildShell().empty()) {
    GTEST_SKIP() << "Working python3/python executable not found on child PATH";
  }
  auto fixture = BuildTwoPageCustomSheetFixture(
      "python3 -c \"import sys; print('sync rejected invalid tile'); "
      "sys.exit(2)\"");
  const auto initial_bin = ReadBinaryFile(fixture.bin_path);
  ASSERT_EQ(initial_bin.size(), 4096u);

  GraphicsScratchView view(&state_, &history_, path_.string());
  int callback_count = 0;
  view.SetCustomSheetSavedCallback(
      [&](const std::string&, size_t) { ++callback_count; });
  ASSERT_TRUE(
      view.OpenCustomSheetPage(fixture.manifest, fixture.manifest.assets[0], 1)
          .ok());
  const uint64_t asset_id = view.selected_id();
  EXPECT_FALSE(view.IsAssetDirty(asset_id));
  EXPECT_FALSE(view.HasPendingChanges());

  ASSERT_TRUE(view.PaintSelectedPixel(0, 0, 12).ok());
  EXPECT_TRUE(view.IsAssetDirty(asset_id));
  EXPECT_TRUE(view.HasPendingChanges());

  ASSERT_TRUE(view.SaveAndSyncSelected().ok());
  const auto sync_status = view.WaitForSync();
  EXPECT_FALSE(sync_status.ok());

  // Target BIN must be rolled back byte-for-byte on failure.
  EXPECT_EQ(ReadBinaryFile(fixture.bin_path), initial_bin);

  // Asset must remain marked dirty with unsaved baseline preserved, error
  // surfaced cleanly, and preview cache callback must NOT have fired.
  EXPECT_TRUE(view.IsAssetDirty(asset_id));
  EXPECT_TRUE(view.HasPendingChanges());
  EXPECT_EQ(callback_count, 0);
  EXPECT_NE(view.last_sync_error().find("sync rejected invalid tile"),
            std::string::npos);
  const auto* saved_asset = view.AssetById(asset_id);
  ASSERT_NE(saved_asset, nullptr);
  EXPECT_EQ(saved_asset->original_chunk, fixture.page1_bytes);
  EXPECT_EQ(saved_asset->pixels[0], 12);

  // Rebinding the asset to a fixed sync command retains the unsaved pixel edit
  // and lets a retry succeed cleanly against the rolled-back BIN.
  auto passing_fixture = BuildTwoPageCustomSheetFixture(
      "python3 -c \"import pathlib; "
      "pathlib.Path('retry_ok.txt').write_text('{id}')\"");
  ASSERT_TRUE(view.OpenCustomSheetPage(passing_fixture.manifest,
                                       passing_fixture.manifest.assets[0], 1)
                  .ok());
  EXPECT_EQ(view.selected_id(), asset_id);
  EXPECT_EQ(view.AssetById(asset_id)->pixels[0], 12);
  EXPECT_TRUE(view.IsAssetDirty(asset_id));

  ASSERT_TRUE(view.SaveAndSyncSelected().ok());
  ASSERT_TRUE(view.WaitForSync().ok());
  EXPECT_EQ(callback_count, 1);
  EXPECT_FALSE(view.IsAssetDirty(asset_id));
  EXPECT_FALSE(view.HasPendingChanges());
  EXPECT_TRUE(std::filesystem::exists(folder_ / "retry_ok.txt"));
}

TEST_F(GraphicsScratchFileTest,
       CanceledSaveAndSyncRestoresPriorBinAndPreservesDirtyState) {
  if (ResolvePythonCommandForChildShell().empty()) {
    GTEST_SKIP() << "Working python3/python executable not found on child PATH";
  }
  auto fixture = BuildTwoPageCustomSheetFixture(
      "python3 -c \"import pathlib, time; "
      "pathlib.Path('sync_started.txt').write_text('1'); time.sleep(5)\"");
  const auto initial_bin = ReadBinaryFile(fixture.bin_path);
  ASSERT_EQ(initial_bin.size(), 4096u);

  GraphicsScratchView view(&state_, &history_, path_.string());
  int callback_count = 0;
  view.SetCustomSheetSavedCallback(
      [&](const std::string&, size_t) { ++callback_count; });
  ASSERT_TRUE(
      view.OpenCustomSheetPage(fixture.manifest, fixture.manifest.assets[0], 1)
          .ok());
  const uint64_t asset_id = view.selected_id();
  ASSERT_TRUE(view.PaintSelectedPixel(0, 0, 13).ok());
  EXPECT_TRUE(view.IsAssetDirty(asset_id));

  ASSERT_TRUE(view.SaveAndSyncSelected().ok());
  const auto started_marker = folder_ / "sync_started.txt";
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!std::filesystem::exists(started_marker) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(std::filesystem::exists(started_marker));

  view.CancelSync();
  EXPECT_FALSE(view.WaitForSync().ok());

  EXPECT_EQ(ReadBinaryFile(fixture.bin_path), initial_bin);
  EXPECT_TRUE(view.IsAssetDirty(asset_id));
  EXPECT_TRUE(view.HasPendingChanges());
  EXPECT_EQ(callback_count, 0);
  EXPECT_FALSE(view.last_sync_error().empty());
  EXPECT_EQ(view.AssetById(asset_id)->original_chunk, fixture.page1_bytes);
}

TEST_F(
    GraphicsScratchFileTest,
    SuccessfulOnePageSaveAndSyncPreservesNeighboringPageAndFiresCallbackAfterExitZero) {
  if (ResolvePythonCommandForChildShell().empty()) {
    GTEST_SKIP() << "Working python3/python executable not found on child PATH";
  }
  auto fixture = BuildTwoPageCustomSheetFixture(
      "python3 -c \"import pathlib, time; time.sleep(0.08); "
      "pathlib.Path('synced_ok.txt').write_text('{id}')\"");

  GraphicsScratchView view(&state_, &history_, path_.string());
  std::vector<std::pair<std::string, size_t>> callback_events;
  view.SetCustomSheetSavedCallback(
      [&](const std::string& id, size_t page_index) {
        callback_events.emplace_back(id, page_index);
      });

  ASSERT_TRUE(
      view.OpenCustomSheetPage(fixture.manifest, fixture.manifest.assets[0], 1)
          .ok());
  const uint64_t asset_id = view.selected_id();
  EXPECT_FALSE(view.IsAssetDirty(asset_id));

  ASSERT_TRUE(view.PaintSelectedPixel(0, 0, 14).ok());
  EXPECT_TRUE(view.IsAssetDirty(asset_id));
  EXPECT_TRUE(view.HasPendingChanges());

  ASSERT_TRUE(view.SaveAndSyncSelected().ok());
  // Cache refresh callback must NOT fire before sync finishes with exit 0.
  EXPECT_TRUE(callback_events.empty());
  EXPECT_TRUE(view.IsAssetDirty(asset_id));

  ASSERT_TRUE(view.WaitForSync().ok());
  EXPECT_TRUE(view.last_sync_error().empty());
  EXPECT_FALSE(view.IsAssetDirty(asset_id));
  EXPECT_FALSE(view.HasPendingChanges());

  const auto updated_bin = ReadBinaryFile(fixture.bin_path);
  ASSERT_EQ(updated_bin.size(), 4096u);
  // Neighboring Page 0 stays byte-exact.
  EXPECT_TRUE(std::equal(fixture.page0_bytes.begin(), fixture.page0_bytes.end(),
                         updated_bin.begin()));
  // Page 1 baseline advanced to match encoded edited page.
  std::vector<uint8_t> page1_disk(updated_bin.begin() + 2048,
                                  updated_bin.end());
  auto decoded = DecodeScratchBin(page1_disk, 4, "verify");
  ASSERT_TRUE(decoded.ok());
  EXPECT_EQ(decoded->pixels[0], 14);
  EXPECT_EQ(view.AssetById(asset_id)->original_chunk, page1_disk);

  ASSERT_EQ(callback_events.size(), 1u);
  EXPECT_EQ(callback_events[0].first, "demo_sprite");
  EXPECT_EQ(callback_events[0].second, 1u);
}

}  // namespace
}  // namespace yaze::editor
