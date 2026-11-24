#include "app/editor/sprite/sprite_editor.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "app/editor/events/core_events.h"
#include "app/editor/registry/editor_context.h"
#include "app/editor/sprite/sprite_authoring.h"
#include "app/editor/sprite/sprite_graphics_source.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "core/sprite_asset_json.h"
#include "gtest/gtest.h"
#include "yaze_test_paths.h"

namespace yaze::editor {
namespace {
namespace fs = std::filesystem;

class SpriteCatalogSessionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::temp_directory_path() /
            ("yaze_sprite_session_" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root_ / "source/Sprites/NPCs");
    const auto fixture =
        fs::path(YAZE_TEST_FIXTURE_DIR).parent_path().parent_path() /
        "assets/sprite_catalogs/oracle_f0.json";
    ASSERT_TRUE(fs::is_regular_file(fixture)) << fixture;
    fs::copy_file(fixture, root_ / "catalog.json");
    std::ofstream(root_ / "source/Sprites/NPCs/maple.asm")
        << "; fixture\nMapleHandler:\nRTL\n";
    project_.filepath = (root_ / "project.yaze").string();
    project_.sprite_catalog_file = "catalog.json";
    project_.sprite_source_root = "source";
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }
  fs::path root_;
  project::YazeProject project_;
};

TEST_F(SpriteCatalogSessionTest,
       ImportedDrawCopySupportsClipboardUndoWithoutSourceWrites) {
  const std::string content =
      "Test_Draw:\n{\n.start_index\ndb 0\n.nbr_of_tiles\ndb 0\n"
      ".x_offsets\ndw -8\n.y_offsets\ndw -16\n.chr\ndb $10\n"
      ".properties\ndb $39\n.sizes\ndb 2\n}\n";
  const auto path = root_ / "source/Sprites/NPCs/mermaid.asm";
  std::ofstream(path) << content;
  EditorDependencies deps;
  deps.project = &project_;
  SpriteEditor editor;
  editor.SetDependencies(deps);
  ASSERT_TRUE(
      editor
          .ImportCatalogDraw({"draw", "Sprites/NPCs/mermaid.asm", "Test_Draw"})
          .ok());
  ASSERT_NE(editor.current_custom_sprite(), nullptr);
  EXPECT_EQ(editor.current_custom_sprite()->editor.Frames.size(), 1);
  ASSERT_TRUE(editor.Copy().ok());
  ASSERT_TRUE(editor.Paste().ok());
  EXPECT_EQ(editor.current_custom_sprite()->editor.Frames.size(), 2);
  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_EQ(editor.current_custom_sprite()->editor.Frames.size(), 1);
  ASSERT_TRUE(editor.Redo().ok());
  EXPECT_EQ(editor.current_custom_sprite()->editor.Frames.size(), 2);
  ASSERT_TRUE(editor.Cut().ok());
  EXPECT_EQ(editor.current_custom_sprite()->editor.Frames.size(), 1);
  EXPECT_FALSE(editor.Cut().ok());
  SpriteEditor independent;
  independent.SetDependencies(deps);
  EXPECT_FALSE(independent.Paste().ok());
  EXPECT_FALSE(
      editor.ImportCatalogDraw({"draw", "Sprites/NPCs/mermaid.asm", "Missing"})
          .ok());
  EXPECT_EQ(editor.current_custom_sprite()->editor.Frames.size(), 1);
  std::ifstream stream(path);
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(stream), {}), content);
}

TEST_F(SpriteCatalogSessionTest,
       AssetBindingsSurviveProjectReopenAndDetectSourceDrift) {
  zsprite::ZSprite fixture;
  fixture.Reset();
  fixture.editor.Frames.resize(1);
  fixture.editor.Frames[0].Tiles.emplace_back(128, 112, false, false, 0x13, 4,
                                              true, 3);
  auto tables = sprite_authoring::ExportDrawTables(fixture);
  ASSERT_TRUE(tables.ok());
  const auto source_path = root_ / "source/Sprites/NPCs/mermaid.asm";
  const std::string source = "Test_Draw:\n{\n" + *tables + "}\n";
  std::ofstream(source_path, std::ios::binary) << source;
  EditorDependencies deps;
  deps.project = &project_;
  SpriteEditor editor;
  editor.SetDependencies(deps);
  ASSERT_TRUE(
      editor
          .ImportCatalogDraw({"draw", "Sprites/NPCs/mermaid.asm", "Test_Draw"},
                             "oracle.test")
          .ok());
  ASSERT_TRUE(editor.CheckCurrentSpriteSource().ok());
  const auto original_hash = core::ComputeSourceArtifactSha256(source);
  EXPECT_EQ(editor.current_sprite_binding()->source_sha256, original_hash);
  auto binding = *editor.current_sprite_binding();
  binding.sheets = {1, 2, 3, 4, 5, 6, 7, 8};
  binding.palette_rows[4] = {"sprites_aux2", 7};
  ASSERT_TRUE(
      editor.SetSpriteGraphics(binding.sheets, binding.palette_rows).ok());
  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_NE(editor.current_sprite_binding()->sheets, binding.sheets);
  ASSERT_TRUE(editor.Redo().ok());
  const auto asset_path = root_ / "test sprite.zsm";
  ASSERT_TRUE(editor.SaveSpriteAsset(asset_path.string()).ok());
  ASSERT_EQ(project_.sprite_assets.size(), 1);
  ASSERT_TRUE(project_.Save().ok());
  project::YazeProject reopened;
  ASSERT_TRUE(reopened.Open(project_.filepath).ok());
  ASSERT_EQ(reopened.sprite_assets.size(), 1);
  EXPECT_EQ(reopened.sprite_assets[0].zsm_path, asset_path.string());
  EXPECT_EQ(reopened.sprite_assets[0].catalog_key, "oracle.test");
  SpriteEditor next;
  deps.project = &reopened;
  next.SetDependencies(deps);
  ASSERT_TRUE(next.Load().ok());
  ASSERT_NE(next.current_custom_sprite(), nullptr);
  ASSERT_NE(next.current_sprite_binding(), nullptr);
  EXPECT_EQ(next.current_sprite_binding()->sheets, binding.sheets);
  EXPECT_EQ(next.current_sprite_binding()->palette_rows[4].group,
            "sprites_aux2");
  EXPECT_EQ(next.current_sprite_binding()->palette_rows[4].index, 7);
  ASSERT_TRUE(next.CheckCurrentSpriteSource().ok());
  EXPECT_TRUE(next.ExportCurrentSpriteDraw().ok());
  std::ofstream(source_path, std::ios::app) << "; source changed\n";
  EXPECT_FALSE(next.ExportCurrentSpriteDraw().ok());
  EXPECT_FALSE(next.CheckCurrentSpriteSource().ok());
  EXPECT_EQ(next.current_sprite_binding()->source_sha256, original_hash);
  EXPECT_EQ(next.current_custom_sprite()->editor.Frames[0].Tiles[0].id, 0x13);
  ASSERT_TRUE(next.SaveSpriteAsset(asset_path.string()).ok());
  EXPECT_EQ(reopened.sprite_assets[0].source_sha256, original_hash);
  fs::remove(source_path);
  EXPECT_FALSE(next.CheckCurrentSpriteSource().ok());
  SpriteEditor offline;
  offline.SetDependencies(deps);
  ASSERT_TRUE(offline.Load().ok());
  ASSERT_NE(offline.current_custom_sprite(), nullptr);
  EXPECT_EQ(offline.current_sprite_binding()->sheets, binding.sheets);
}

TEST_F(SpriteCatalogSessionTest,
       AssetBindingsSwitchWithDocumentsAndLegacyProjectClearsList) {
  zsprite::ZSprite fixture;
  fixture.Reset();
  fixture.editor.Frames.resize(1);
  fixture.animations.emplace_back(0, 0, 6, "Idle");
  const auto first = (root_ / "first.zsm").string();
  const auto second = (root_ / "second.zsm").string();
  ASSERT_TRUE(fixture.Save(first).ok());
  ASSERT_TRUE(fixture.Save(second).ok());
  project::SpriteAssetBinding a, b;
  a.zsm_path = first;
  a.sheets[0] = 10;
  b.zsm_path = second;
  b.sheets[0] = 40;
  project_.sprite_assets = {a, b};
  EditorDependencies deps;
  deps.project = &project_;
  SpriteEditor editor;
  editor.SetDependencies(deps);
  ASSERT_TRUE(editor.Load().ok());
  EXPECT_EQ(editor.current_sprite_binding()->sheets[0], 40);
  ASSERT_TRUE(editor.OpenSpriteAsset(first).ok());
  EXPECT_EQ(editor.current_sprite_binding()->sheets[0], 10);
  EXPECT_TRUE(
      project_.LoadFromString("[project]\nname=Legacy\n", project_.filepath)
          .ok());
  EXPECT_TRUE(project_.sprite_assets.empty());
}

TEST_F(SpriteCatalogSessionTest,
       InvalidAssetBindingsFailInsteadOfWrappingValues) {
  project::SpriteAssetBinding asset;
  asset.zsm_path = "actor.zsm";
  auto json = project::SpriteAssetToJson(asset);
  ASSERT_TRUE(project::SpriteAssetFromJson(json).ok());
  json["sheets"][0] = 256;
  EXPECT_FALSE(project::SpriteAssetFromJson(json).ok());
  json = project::SpriteAssetToJson(asset);
  json["palette_rows"][0]["index"] = -1;
  EXPECT_FALSE(project::SpriteAssetFromJson(json).ok());
  json = project::SpriteAssetToJson(asset);
  json["unexpected"] = "unsupported";
  EXPECT_FALSE(project::SpriteAssetFromJson(json).ok());
  asset.source_path = "Sprites/NPCs/mermaid.asm";
  EXPECT_FALSE(
      project::SpriteAssetFromJson(project::SpriteAssetToJson(asset)).ok());
  auto duplicate =
      project::SpriteAssetToJson(project::SpriteAssetBinding{}).dump();
  duplicate.insert(1, "\"version\":1,");
  EXPECT_FALSE(project::ParseSpriteAssetBinding(duplicate).ok());
}

TEST_F(SpriteCatalogSessionTest,
       EveryVanillaIdCanCreateADetachedAuthoringAsset) {
  SpriteEditor editor;
  for (int id = 0; id < 256; ++id) {
    ASSERT_TRUE(editor.CreateSpriteAssetFromVanilla(id).ok()) << id;
    ASSERT_NE(editor.current_custom_sprite(), nullptr);
    EXPECT_EQ(editor.current_custom_sprite()->property_sprid.Text,
              std::to_string(id));
    EXPECT_EQ(editor.current_sprite_binding()->catalog_key,
              "vanilla." + std::to_string(id));
    ASSERT_EQ(editor.current_custom_sprite()->editor.Frames.size(), 1u);
    const auto* layout = zelda3::SpriteOamRegistry::GetLayout(id);
    EXPECT_EQ(editor.current_custom_sprite()->editor.Frames[0].Tiles.size(),
              layout ? layout->tiles.size() : 0u);
  }
  EXPECT_FALSE(editor.CreateSpriteAssetFromVanilla(-1).ok());
  EXPECT_FALSE(editor.CreateSpriteAssetFromVanilla(256).ok());
  EXPECT_TRUE(editor.HasPendingSpriteChanges());
}

TEST_F(SpriteCatalogSessionTest,
       BinGraphicsBindingSurvivesUndoAndProjectReopen) {
  std::vector<uint8_t> bytes(2048, 0);
  bytes[0] = 0x80;
  bytes[17] = 0x80;  // 4bpp high plane: first pixel = 9.
  const auto bin = root_ / "sprites.bin";
  std::ofstream output(bin, std::ios::binary);
  output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  output.close();
  EditorDependencies deps;
  deps.project = &project_;
  SpriteEditor editor;
  editor.SetDependencies(deps);
  ASSERT_TRUE(editor.CreateSpriteAssetFromVanilla(0xA7).ok());
  project::SpriteGraphicsSource source{"bin", "sprites.bin", 0, 4};
  ASSERT_TRUE(editor.SetSpriteGraphicsSource(4, source).ok());
  EXPECT_EQ(editor.current_sprite_binding()->graphics_sources[4].kind, "bin");
  EXPECT_EQ(editor.current_sprite_binding()->graphics_sources[4].path,
            bin.string());
  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_EQ(editor.current_sprite_binding()->graphics_sources[4].kind, "sheet");
  ASSERT_TRUE(editor.Redo().ok());
  ASSERT_TRUE(editor.SaveSpriteAsset((root_ / "stalfos.zsm").string()).ok());
  EXPECT_TRUE(editor.HasPendingSpriteChanges());
  ASSERT_TRUE(project_.Save().ok());
  editor.ProjectSaveCommitted();
  EXPECT_FALSE(editor.HasPendingSpriteChanges());

  const auto copied_directory = root_ / "copy";
  ASSERT_TRUE(fs::create_directory(copied_directory));
  const auto decoy_bin = copied_directory / "sprites.bin";
  std::vector<uint8_t> decoy_bytes(2048, 0);
  decoy_bytes[1] = 0x80;  // The destination-relative BIN decodes to pixel 2.
  {
    std::ofstream decoy(decoy_bin, std::ios::binary);
    ASSERT_TRUE(decoy.is_open());
    decoy.write(reinterpret_cast<const char*>(decoy_bytes.data()),
                decoy_bytes.size());
    ASSERT_TRUE(decoy.good());
  }
  ASSERT_TRUE(
      project_.SaveAs((copied_directory / "project.yaze").string()).ok());
  // History owns its binding snapshots independently of the project model.
  // Restoring one after Save As must retain the original BIN identity.
  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_EQ(editor.current_sprite_binding()->graphics_sources[4].kind, "sheet");
  ASSERT_TRUE(editor.Redo().ok());
  const auto& live_source =
      editor.current_sprite_binding()->graphics_sources[4];
  EXPECT_EQ(live_source.path, bin.string());
  auto live_pixels = sprite_graphics_source::Resolve(live_source, 0, nullptr,
                                                     nullptr, copied_directory);
  ASSERT_TRUE(live_pixels.ok()) << live_pixels.status();
  ASSERT_EQ(live_pixels->size(), 4096u);
  EXPECT_EQ((*live_pixels)[0], 9);
  EXPECT_EQ((*live_pixels)[1], 0);
  ASSERT_TRUE(editor.Save().ok());  // Saves the existing named ZSM asset.
  ASSERT_TRUE(project_.Save().ok());
  editor.ProjectSaveCommitted();
  EXPECT_FALSE(editor.HasPendingSpriteChanges());

  project::YazeProject reopened;
  ASSERT_TRUE(reopened.Open(project_.filepath).ok());
  ASSERT_EQ(reopened.sprite_assets.size(), 1u);
  EXPECT_EQ(reopened.sprite_assets[0].graphics_sources[4].path, bin.string());
  SpriteEditor next;
  deps.project = &reopened;
  next.SetDependencies(deps);
  ASSERT_TRUE(next.Load().ok());
  ASSERT_NE(next.current_sprite_binding(), nullptr);
  const auto& loaded = next.current_sprite_binding()->graphics_sources[4];
  EXPECT_EQ(loaded.kind, "bin");
  EXPECT_EQ(loaded.path, bin.string());
  EXPECT_EQ(loaded.bpp, 4);
  auto pixels = sprite_graphics_source::Resolve(loaded, 0, nullptr, nullptr,
                                                copied_directory);
  ASSERT_TRUE(pixels.ok()) << pixels.status();
  ASSERT_EQ(pixels->size(), 4096u);
  EXPECT_EQ((*pixels)[0], 9);
  EXPECT_EQ((*pixels)[1], 0);
  source.offset = 1;
  EXPECT_FALSE(next.SetSpriteGraphicsSource(4, source).ok());
  EXPECT_EQ(next.current_sprite_binding()->graphics_sources[4].offset, 0u);
  const auto read_bin = [](const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    EXPECT_TRUE(input.is_open());
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(input), {});
  };
  EXPECT_EQ(read_bin(bin), bytes);
  EXPECT_EQ(read_bin(decoy_bin), decoy_bytes);
}

TEST_F(SpriteCatalogSessionTest, GraphicsSourceSchemaRejectsMalformedRanges) {
  project::SpriteAssetBinding asset;
  asset.zsm_path = "actor.zsm";
  EXPECT_EQ(project::SpriteAssetToJson(asset)["version"], 1);
  asset.graphics_sources[0] = {"raw_rom", "", 0x300000, 4};
  const auto json = project::SpriteAssetToJson(asset);
  EXPECT_EQ(json["version"], 3);
  ASSERT_TRUE(project::SpriteAssetFromJson(json).ok());
  for (const auto& bad : {nlohmann::json(-1), nlohmann::json(0x100000000ULL)}) {
    auto invalid = json;
    invalid["graphics_sources"][0]["offset"] = bad;
    EXPECT_FALSE(project::SpriteAssetFromJson(invalid).ok());
  }
  auto invalid = json;
  invalid["graphics_sources"][0]["bpp"] = 8;
  EXPECT_FALSE(project::SpriteAssetFromJson(invalid).ok());
  invalid = json;
  invalid["graphics_sources"][0]["kind"] = "compressed_rom";
  EXPECT_FALSE(project::SpriteAssetFromJson(invalid).ok());
  invalid = json;
  invalid["graphics_sources"][0]["path"] = "ignored.bin";
  EXPECT_FALSE(project::SpriteAssetFromJson(invalid).ok());
  invalid = json;
  invalid["graphics_sources"].erase(0);
  EXPECT_FALSE(project::SpriteAssetFromJson(invalid).ok());
}

TEST_F(SpriteCatalogSessionTest, RawRomGraphicsUseBoundedHeaderlessPcOffsets) {
  std::vector<uint8_t> bytes(0x300800, 0);
  bytes[0x300000] = 0x80;
  bytes[0x300011] = 0x80;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  project::SpriteGraphicsSource source{"raw_rom", "", 0x300000, 4};
  auto pixels = sprite_graphics_source::Resolve(source, 0, nullptr, &rom, {});
  ASSERT_TRUE(pixels.ok()) << pixels.status();
  EXPECT_EQ((*pixels)[0], 9);
  source.offset++;
  EXPECT_FALSE(
      sprite_graphics_source::Resolve(source, 0, nullptr, &rom, {}).ok());
  EXPECT_EQ(rom.vector(), bytes);
}

TEST_F(SpriteCatalogSessionTest, ExactSlotDecoderPreservesAllBitDepths) {
  for (const int bpp : {2, 3, 4}) {
    snes_tile8 tile{};
    std::fill_n(tile.data, 64, (1 << bpp) - 1);
    const auto encoded = gfx::PackBppTile(tile, bpp);
    std::vector<uint8_t> bytes;
    for (int i = 0; i < 64; ++i)
      bytes.insert(bytes.end(), encoded.begin(), encoded.end());
    auto decoded = sprite_graphics_source::Decode(bytes, bpp);
    ASSERT_TRUE(decoded.ok()) << decoded.status();
    EXPECT_EQ(decoded->size(), 4096u);
    EXPECT_TRUE(
        std::all_of(decoded->begin(), decoded->end(),
                    [bpp](uint8_t pixel) { return pixel == (1 << bpp) - 1; }));
    bytes.pop_back();
    EXPECT_FALSE(sprite_graphics_source::Decode(bytes, bpp).ok());
  }
}

TEST_F(SpriteCatalogSessionTest, SavingOneAssetPreservesOtherPendingDocuments) {
  SpriteEditor editor;
  ASSERT_TRUE(editor.CreateSpriteAssetFromVanilla(0).ok());
  ASSERT_TRUE(editor.CreateSpriteAssetFromVanilla(0xA7).ok());
  ASSERT_TRUE(editor.SaveSpriteAsset((root_ / "second.zsm").string()).ok());
  EXPECT_TRUE(editor.HasPendingSpriteChanges());
}

TEST_F(SpriteCatalogSessionTest,
       FailedSaveRestoresSelectedDocumentAndKeepsEdits) {
  SpriteEditor editor;
  const auto first = root_ / "first.zsm";
  const auto second = root_ / "second.zsm";
  ASSERT_TRUE(editor.CreateSpriteAssetFromVanilla(0).ok());
  ASSERT_TRUE(editor.SaveSpriteAsset(first.string()).ok());
  ASSERT_TRUE(editor.CreateSpriteAssetFromVanilla(0xA7).ok());
  ASSERT_TRUE(editor.SaveSpriteAsset(second.string()).ok());
  ASSERT_TRUE(editor.OpenSpriteAsset(first.string()).ok());
  auto binding = *editor.current_sprite_binding();
  binding.sheets[0] = 1;
  ASSERT_TRUE(
      editor.SetSpriteGraphics(binding.sheets, binding.palette_rows).ok());
  ASSERT_TRUE(editor.OpenSpriteAsset(second.string()).ok());
  const auto selected_name = editor.current_custom_sprite()->sprName;
  ASSERT_TRUE(std::filesystem::remove(first));
  ASSERT_TRUE(std::filesystem::create_directory(first));
  EXPECT_FALSE(editor.Save().ok());
  EXPECT_EQ(editor.current_custom_sprite()->sprName, selected_name);
  EXPECT_TRUE(editor.HasPendingSpriteChanges());
  EXPECT_TRUE(std::filesystem::is_directory(first));
  ASSERT_TRUE(editor.OpenSpriteAsset(first.string()).ok());
  EXPECT_EQ(editor.current_sprite_binding()->sheets[0], 1);
}

TEST_F(SpriteCatalogSessionTest,
       CorruptAssetDoesNotPreventOtherProjectAssetsOpening) {
  const auto corrupt = root_ / "corrupt.zsm";
  std::ofstream(corrupt, std::ios::binary) << "\xff\xff\xff\x7f";
  zsprite::ZSprite good;
  good.Reset();
  good.editor.Frames.resize(1);
  const auto valid = root_ / "valid.zsm";
  ASSERT_TRUE(good.Save(valid.string()).ok());
  project::SpriteAssetBinding a, b;
  a.zsm_path = corrupt.string();
  b.zsm_path = valid.string();
  project_.sprite_assets = {a, b};
  EditorDependencies deps;
  deps.project = &project_;
  SpriteEditor editor;
  editor.SetDependencies(deps);
  EXPECT_FALSE(editor.ReloadProjectSpriteAssets().ok());
  ASSERT_NE(editor.current_sprite_binding(), nullptr);
  EXPECT_EQ(editor.current_sprite_binding()->zsm_path, valid.string());
}

TEST_F(SpriteCatalogSessionTest, InvalidZsmSavePreservesExistingFile) {
  const auto path = root_ / "preserved.zsm";
  std::ofstream(path) << "original";
  zsprite::ZSprite sprite;
  sprite.Reset();
  sprite.editor.Frames.resize(257);
  EXPECT_FALSE(sprite.Save(path.string()).ok());
  sprite.editor.Frames.resize(1);
  sprite.property_health.Text = "invalid";
  EXPECT_FALSE(sprite.Save(path.string()).ok());
  std::ifstream input(path);
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(input), {}), "original");
}

TEST_F(SpriteCatalogSessionTest, SeparateEditorsDoNotLeakCatalogOrSource) {
  EditorDependencies deps;
  deps.project = &project_;
  deps.session_id = 1;
  SpriteEditor oracle;
  oracle.SetDependencies(deps);
  ASSERT_TRUE(oracle.sprite_catalog());
  auto maple = oracle.sprite_catalog()->Resolve(0xF0, 1);
  ASSERT_TRUE(oracle.OpenCatalogSource(maple.variant->sources[1]).ok());
  ASSERT_TRUE(oracle.catalog_source());
  EXPECT_EQ(oracle.catalog_source()->label_line, 2);

  project::YazeProject vanilla_project;
  deps.project = &vanilla_project;
  deps.session_id = 2;
  SpriteEditor vanilla;
  vanilla.SetDependencies(deps);
  EXPECT_FALSE(vanilla.sprite_catalog());
  EXPECT_FALSE(vanilla.catalog_source());
  ASSERT_TRUE(oracle.sprite_catalog());
  EXPECT_EQ(oracle.sprite_catalog()->Resolve(0xF0, 1).variant->name, "Maple");

  // Rebinding an editor must discard source text as well as catalog identity.
  oracle.SetDependencies(deps);
  EXPECT_FALSE(oracle.sprite_catalog());
  EXPECT_FALSE(oracle.catalog_source());
}

TEST_F(SpriteCatalogSessionTest, MissingSourceDoesNotBlockCatalogOrEditorLoad) {
  project_.sprite_source_root = "unavailable";
  EditorDependencies deps;
  deps.project = &project_;
  SpriteEditor editor;
  editor.SetDependencies(deps);
  ASSERT_TRUE(editor.Load().ok());
  ASSERT_TRUE(editor.sprite_catalog());
  auto maple = editor.sprite_catalog()->Resolve(0xF0, 1);
  EXPECT_FALSE(editor.OpenCatalogSource(maple.variant->sources[1]).ok());
  EXPECT_FALSE(editor.catalog_source());
  EXPECT_TRUE(editor.sprite_catalog());
}

TEST_F(SpriteCatalogSessionTest, FailedReloadClearsStaleCatalogAndSource) {
  EditorDependencies deps;
  deps.project = &project_;
  SpriteEditor editor;
  editor.SetDependencies(deps);
  ASSERT_TRUE(editor.sprite_catalog());
  ASSERT_TRUE(
      editor
          .OpenCatalogSource(
              editor.sprite_catalog()->Resolve(0xF0, 1).variant->sources[1])
          .ok());
  std::ofstream(root_ / "catalog.json")
      << R"({"schema_version":2,"profile":"oracle","families":[]})";
  EXPECT_FALSE(editor.ReloadSpriteCatalog().ok());
  EXPECT_FALSE(editor.sprite_catalog());
  EXPECT_FALSE(editor.catalog_source());
  EXPECT_TRUE(editor.Load().ok());
}

TEST_F(SpriteCatalogSessionTest, BrowseAndReloadDoNotModifyRomOrSource) {
  Rom rom;
  rom.Expand(0x100000);
  const auto before = rom.vector();
  EditorDependencies deps;
  deps.project = &project_;
  deps.rom = &rom;
  SpriteEditor editor(&rom);
  editor.SetDependencies(deps);
  ASSERT_TRUE(editor.ReloadSpriteCatalog().ok());
  ASSERT_TRUE(
      editor
          .OpenCatalogSource(
              editor.sprite_catalog()->Resolve(0xF0, 1).variant->sources[1])
          .ok());
  EXPECT_TRUE(editor.Save().ok());
  EXPECT_EQ(rom.vector(), before);
  std::ifstream stream(root_ / "source/Sprites/NPCs/maple.asm");
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(stream), {}),
            "; fixture\nMapleHandler:\nRTL\n");
}

TEST_F(SpriteCatalogSessionTest, ProjectPathsRoundTripAndAbsentSettingsReset) {
  ASSERT_TRUE(project_.Save().ok());
  // Close the read handle before `restored.Save()` writes the same path
  // below: on Windows an open handle without FILE_SHARE_DELETE blocks the
  // atomic replace that a later save to project_.filepath performs.
  std::string serialized;
  {
    std::ifstream original(project_.filepath);
    serialized.assign(std::istreambuf_iterator<char>(original), {});
  }
  project::YazeProject restored;
  ASSERT_TRUE(restored.LoadFromString(serialized, project_.filepath).ok());
  EXPECT_EQ(restored.sprite_catalog_file, (root_ / "catalog.json").string());
  EXPECT_EQ(restored.sprite_source_root, (root_ / "source").string());
  ASSERT_TRUE(restored.Save().ok());
  std::ifstream round_trip(restored.filepath);
  const std::string second(std::istreambuf_iterator<char>(round_trip), {});
  EXPECT_NE(second.find("sprite_catalog_file=catalog.json"), std::string::npos);
  EXPECT_NE(second.find("sprite_source_root=source"), std::string::npos);
  std::ofstream(root_ / "vanilla.yaze") << "[project]\nname=Vanilla\n";
  ASSERT_TRUE(restored.Open((root_ / "vanilla.yaze").string()).ok());
  EXPECT_TRUE(restored.sprite_catalog_file.empty());
  EXPECT_TRUE(restored.sprite_source_root.empty());
}

TEST_F(SpriteCatalogSessionTest, RegisteredPanelsDrawWithSessionLocalContent) {
  auto* context = ImGui::CreateContext();
  struct Cleanup {
    ImGuiContext* context;
    ~Cleanup() { ImGui::DestroyContext(context); }
  } cleanup{context};
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1200, 1000);
  io.DeltaTime = 1.0f / 60;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  WorkspaceWindowManager manager;
  manager.RegisterSession(0);
  manager.SetActiveSession(0);
  EditorDependencies deps;
  deps.project = &project_;
  deps.window_manager = &manager;
  SpriteEditor oracle;
  oracle.SetDependencies(deps);
  oracle.Initialize();
  auto* oracle_panel = manager.GetWindowContent(0, "sprite.catalog");
  ASSERT_NE(oracle_panel, nullptr);
  ASSERT_TRUE(
      oracle
          .OpenCatalogSource(
              oracle.sprite_catalog()->Resolve(0xF0, 1).variant->sources[1])
          .ok());

  manager.RegisterSession(1);
  manager.SetActiveSession(1);
  project::YazeProject vanilla_project;
  deps.project = &vanilla_project;
  deps.session_id = 1;
  SpriteEditor vanilla;
  vanilla.SetDependencies(deps);
  vanilla.Initialize();
  auto* vanilla_panel = manager.GetWindowContent(1, "sprite.catalog");
  ASSERT_NE(vanilla_panel, nullptr);
  EXPECT_NE(oracle_panel, vanilla_panel);
  EXPECT_EQ(oracle_panel, manager.GetWindowContent(0, "sprite.catalog"));

  auto draw_and_read = [&](WindowContent* panel, const std::string& name) {
    const auto log = root_ / (name + ".txt");
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(1100, 950));
    ImGui::Begin(name.c_str());
    ImGui::LogToFile(-1, log.string().c_str());
    bool open = true;
    panel->Draw(&open);
    ImGui::LogFinish();
    ImGui::End();
    ImGui::Render();
    std::ifstream stream(log);
    return std::string(std::istreambuf_iterator<char>(stream), {});
  };
  const auto oracle_text = draw_and_read(oracle_panel, "oracle_catalog");
  EXPECT_NE(oracle_text.find("Mermaid / Maple / Librarian"), std::string::npos);
  EXPECT_NE(oracle_text.find("Preview unavailable"), std::string::npos);
  EXPECT_NE(oracle_text.find("MapleHandler"), std::string::npos);
  const auto vanilla_text = draw_and_read(vanilla_panel, "vanilla_catalog");
  EXPECT_NE(vanilla_text.find("Choose a sprite catalog"), std::string::npos);
  EXPECT_EQ(vanilla_text.find("Librarian"), std::string::npos);
}

TEST_F(SpriteCatalogSessionTest,
       CatalogAndKeyResolveManifestAssetsAndJumpToCustomSheet) {
  fs::create_directories(root_ / "Data/graphics/custom");
  {
    std::ofstream bin_file(root_ / "Data/graphics/custom/maple_npc.bin",
                           std::ios::binary);
    std::vector<uint8_t> zeros(4096, 0);
    bin_file.write(reinterpret_cast<const char*>(zeros.data()), zeros.size());
  }

  // Augment catalog copy so one variant explicitly names a manifest asset id
  // while another falls back to key/name matching.
  {
    std::ifstream in(root_ / "catalog.json");
    std::string json_str((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
    const std::string needle = R"("key": "oracle.librarian",)";
    const auto pos = json_str.find(needle);
    ASSERT_NE(pos, std::string::npos);
    json_str.insert(pos + needle.size(),
                    R"( "custom_gfx": "explicit_override_sheet",)");
    std::ofstream out(root_ / "catalog.json");
    out << json_str;
  }

  const std::string manifest_json = R"json({
    "schema_version": 2,
    "assets": [
      {
        "id": "dungeon_wall_kit",
        "label": "Dungeon Wall Maple Kit",
        "category": "dungeon_kits",
        "bpp": 4,
        "yaze_4bpp_bin": "Data/graphics/custom/maple_npc.bin",
        "tile_layout": {"pages": [{"offset": 0, "hex": "00", "label": "Kit"}]}
      },
      {
        "id": "maple_npc",
        "label": "Maple NPC",
        "category": "npcs",
        "bpp": 4,
        "yaze_4bpp_bin": "Data/graphics/custom/maple_npc.bin",
        "tile_layout": {"pages": [
          {"offset": 0, "hex": "00", "label": "Pg 0"},
          {"offset": 4096, "hex": "01", "label": "Pg 1"}
        ]}
      },
      {
        "id": "explicit_override_sheet",
        "label": "Explicit Sprite Sheet",
        "category": "npcs",
        "bpp": 4,
        "yaze_4bpp_bin": "Data/graphics/custom/maple_npc.bin",
        "tile_layout": {"pages": [{"offset": 0, "hex": "00", "label": "Pg 0"}]}
      }
    ]
  })json";
  {
    std::ofstream mf(root_ / core::CustomGfxManifest::kDefaultRelativePath);
    mf << manifest_json;
  }
  project_.code_folder = root_.string();

  EventBus bus;
  GlobalEditorContext global_ctx(bus);
  EditorDependencies deps;
  deps.project = &project_;
  deps.global_context = &global_ctx;
  deps.session_id = 7;

  SpriteEditor editor;
  editor.SetDependencies(deps);
  ASSERT_TRUE(editor.ReloadSpriteCatalog().ok());
  editor.RefreshCustomGfxManifestIfChanged();
  ASSERT_TRUE(editor.custom_gfx_manifest().has_value());

  const auto& catalog = editor.sprite_catalog();
  ASSERT_TRUE(catalog.has_value());
  const auto* family = catalog->FindFamily(0xF0);
  ASSERT_NE(family, nullptr);

  // Explicit custom_gfx wins cleanly.
  const auto librarian = catalog->Resolve(0xF0, 2);
  const auto lib_matches =
      editor.FindMatchingCustomGfxAssets(*family, librarian.variant);
  ASSERT_EQ(lib_matches.size(), 1u);
  EXPECT_EQ(lib_matches.front()->id, "explicit_override_sheet");

  // Name/key matching finds maple_npc and ignores dungeon_kits assets.
  const auto maple = catalog->Resolve(0xF0, 1);
  const auto maple_matches =
      editor.FindMatchingCustomGfxAssets(*family, maple.variant);
  ASSERT_FALSE(maple_matches.empty());
  EXPECT_EQ(maple_matches.front()->id, "maple_npc");
  for (const auto* m : maple_matches) {
    EXPECT_NE(m->category, "dungeon_kits");
  }

  // Key/name helper resolves through catalog's explicit custom_gfx too.
  const auto by_key =
      editor.FindMatchingCustomGfxAssetsForKeyOrName("oracle.librarian", "");
  ASSERT_EQ(by_key.size(), 1u);
  EXPECT_EQ(by_key.front()->id, "explicit_override_sheet");

  // JumpToCustomSheet validates asset & page bounds and publishes event.
  EXPECT_EQ(editor.JumpToCustomSheet("").code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(editor.JumpToCustomSheet("nonexistent_sheet").code(),
            absl::StatusCode::kNotFound);
  EXPECT_EQ(editor.JumpToCustomSheet("maple_npc", size_t{99}).code(),
            absl::StatusCode::kOutOfRange);

  std::optional<JumpToCustomSheetRequestEvent> received;
  bus.Subscribe<JumpToCustomSheetRequestEvent>(
      [&](const JumpToCustomSheetRequestEvent& e) { received = e; });
  ASSERT_TRUE(editor.JumpToCustomSheet("maple_npc", size_t{1}, true).ok());
  ASSERT_TRUE(received.has_value());
  EXPECT_EQ(received->asset_id, "maple_npc");
  ASSERT_TRUE(received->page_index.has_value());
  EXPECT_EQ(*received->page_index, 1u);
  EXPECT_TRUE(received->open_pixel_editor);
  EXPECT_EQ(received->session_id, 7u);

  // Override callback suppresses event bus dispatch and forwards args.
  std::string cb_asset;
  std::optional<size_t> cb_page;
  bool cb_pixel = false;
  editor.SetJumpToCustomSheetCallback(
      [&](const std::string& id, std::optional<size_t> page, bool pixel) {
        cb_asset = id;
        cb_page = page;
        cb_pixel = pixel;
      });
  received.reset();
  ASSERT_TRUE(
      editor.JumpToCustomSheet("explicit_override_sheet", std::nullopt, false)
          .ok());
  EXPECT_FALSE(received.has_value());
  EXPECT_EQ(cb_asset, "explicit_override_sheet");
  EXPECT_FALSE(cb_page.has_value());
  EXPECT_FALSE(cb_pixel);
}

TEST_F(SpriteCatalogSessionTest,
       MissingManifestOrDifferentSessionClearsCustomGfxManifest) {
  fs::create_directories(root_ / "Data/graphics");
  const std::string manifest_json = R"json({
    "schema_version": 2,
    "assets": [{
      "id": "boss_solo",
      "label": "Boss Solo",
      "category": "bosses",
      "bpp": 4,
      "yaze_4bpp_bin": "Data/graphics/boss_solo.bin",
      "tile_layout": {"pages": [{"offset": 0, "hex": "00", "label": "P0"}]}
    }]
  })json";
  {
    std::ofstream mf(root_ / core::CustomGfxManifest::kDefaultRelativePath);
    mf << manifest_json;
  }
  project_.code_folder = root_.string();

  SpriteEditor editor;
  EditorDependencies deps;
  deps.project = &project_;
  deps.session_id = 1;
  editor.SetDependencies(deps);
  editor.RefreshCustomGfxManifestIfChanged();
  ASSERT_TRUE(editor.custom_gfx_manifest().has_value());

  // Switching to a project without a manifest must clear stale cached state.
  project::YazeProject vanilla_proj;
  vanilla_proj.filepath = (root_ / "vanilla.yaze").string();
  deps.project = &vanilla_proj;
  deps.session_id = 2;
  editor.SetDependencies(deps);
  editor.RefreshCustomGfxManifestIfChanged();
  EXPECT_FALSE(editor.custom_gfx_manifest().has_value());
  EXPECT_FALSE(editor.JumpToCustomSheet("boss_solo").ok());
}

TEST_F(SpriteCatalogSessionTest,
       OpenEmptyAssetPathFailsAndDependencyRomPropagates) {
  SpriteEditor editor;
  EXPECT_FALSE(editor.OpenSpriteAsset("").ok());
  EXPECT_EQ(editor.rom(), nullptr);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  EditorDependencies deps;
  deps.rom = &rom;
  deps.project = &project_;
  editor.SetDependencies(deps);
  EXPECT_EQ(editor.rom(), &rom);
  EXPECT_TRUE(editor.sprite_catalog().has_value());
}
}  // namespace
}  // namespace yaze::editor
