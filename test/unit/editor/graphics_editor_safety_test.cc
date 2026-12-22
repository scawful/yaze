#include "app/editor/graphics/graphics_editor.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "absl/status/status.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/link_sprite_panel.h"
#include "app/editor/graphics/pixel_editor_panel.h"
#include "app/editor/graphics/polyhedral_editor_panel.h"
#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"
#include "app/editor/registry/undo_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/util/compression.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gfx/util/zspr_loader.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/style.h"
#include "core/custom_gfx_manifest.h"
#include "core/gfx_sheet_source.h"
#include "core/palette_preset_library.h"
#include "core/project.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/graphics_sheet_store.h"

namespace yaze::editor {

class GraphicsEditorUnitTestPeer {
 public:
  static absl::Status DrawClipboardImport(GraphicsEditor& editor) {
    return editor.DrawClipboardImport();
  }
  static absl::Status DrawCgxImport(GraphicsEditor& editor) {
    return editor.DrawCgxImport();
  }
  static absl::Status DrawScrImport(GraphicsEditor& editor) {
    return editor.DrawScrImport();
  }
  static absl::Status DrawFileImport(GraphicsEditor& editor) {
    return editor.DrawFileImport();
  }
  static absl::Status DrawObjImport(GraphicsEditor& editor) {
    return editor.DrawObjImport();
  }
  static absl::Status DrawTilemapImport(GraphicsEditor& editor) {
    return editor.DrawTilemapImport();
  }
  static absl::Status DrawPaletteControls(GraphicsEditor& editor) {
    return editor.DrawPaletteControls();
  }
  static absl::Status DecompressImportData(GraphicsEditor& editor, int size) {
    return editor.DecompressImportData(size);
  }
  static absl::Status DecompressSuperDonkey(GraphicsEditor& editor) {
    return editor.DecompressSuperDonkey();
  }
  static absl::Status LoadTempRomData(GraphicsEditor& editor,
                                      const std::vector<uint8_t>& bytes) {
    return editor.temp_rom_.LoadFromData(bytes);
  }
  static const Rom& TempRom(const GraphicsEditor& editor) {
    return editor.temp_rom_;
  }
  static const absl::Status& Status(const GraphicsEditor& editor) {
    return editor.status_;
  }
  static void SetColPalette(GraphicsEditor& editor,
                            const gfx::PaletteGroup& group) {
    editor.col_file_ = true;
    editor.col_file_palette_group_ = group;
  }
  static void ClearColFile(GraphicsEditor& editor) {
    editor.col_file_ = false;
    editor.col_file_palette_group_.clear();
  }
  static void SetPaletteSelection(GraphicsEditor& editor, int group_idx,
                                  uint64_t color_idx) {
    editor.current_palette_ = group_idx;
    editor.current_palette_index_ = color_idx;
  }
  static absl::Status SaveRomData(GraphicsEditor& editor) {
    return editor.SaveRomData();
  }
  static UndoManager& PreviewHistory(GraphicsEditor& editor) {
    return editor.undo_manager_;
  }
  static GraphicsScratchView& InstallPreviewScratch(GraphicsEditor& editor,
                                                    const std::string& path) {
    editor.scratch_view_ = std::make_unique<GraphicsScratchView>(
        &editor.state_, &editor.undo_manager_, path);
    editor.scratch_view_->SetAssetMutatedCallback(
        [&editor](uint64_t id) { editor.HandleScratchAssetMutated(id); });
    return *editor.scratch_view_;
  }
  static GraphicsScratchView* ScratchView(GraphicsEditor& editor) {
    return editor.scratch_view_.get();
  }
  static LinkSpritePanel* LinkPanel(GraphicsEditor& editor) {
    return editor.link_sprite_panel_.get();
  }
  static PolyhedralEditorPanel* PolyPanel(GraphicsEditor& editor) {
    return editor.polyhedral_panel_.get();
  }
  static CustomGfxPreviewCache* CustomCache(GraphicsEditor& editor) {
    return editor.custom_preview_cache_.get();
  }
  static bool HasLastManifest(const GraphicsEditor& editor) {
    return editor.last_custom_manifest_.has_value();
  }
  static void SetLastManifest(GraphicsEditor& editor,
                              core::CustomGfxManifest manifest) {
    editor.last_custom_manifest_ = std::move(manifest);
  }
  static void ApplyZsprToPanel(LinkSpritePanel& panel, gfx::ZsprData zspr) {
    panel.loaded_zspr_ = std::move(zspr);
    panel.ApplyLoadedZspr();
  }
  static void ResetLinkToPreImport(LinkSpritePanel& panel) {
    panel.ResetToVanilla();
  }
  static void RefreshCustomForms(LinkSpritePanel& panel) {
    panel.RefreshCustomForms();
  }
  static void SelectFormIndex(LinkSpritePanel& panel, int idx) {
    panel.selected_form_index_ = idx;
  }
  static const core::CustomGfxManifest* CustomManifest(
      const LinkSpritePanel& panel) {
    return panel.custom_manifest_ ? &*panel.custom_manifest_ : nullptr;
  }
  static void SeedDummyLinkSheets(LinkSpritePanel& panel, size_t count) {
    panel.link_sheets_.clear();
    panel.link_sheets_.resize(count);
    panel.sheets_loaded_ = true;
    panel.selected_sheet_ = 0;
  }
};

class GfxSubsetDropTestPeer {
 public:
  static absl::Status ApplyDrop(PixelEditorPanel& panel,
                                const gui::GfxSubsetDragPayload& drop, int x,
                                int y) {
    return panel.ApplyGfxSubsetDropAt(drop, x, y);
  }
  static bool CaptureSelection(const PixelEditorPanel& panel,
                               int source_sheet_id, int bpp,
                               gui::GfxSubsetDragPayload* out) {
    return panel.CaptureSelectionSubsetPayload(source_sheet_id, bpp, out);
  }
  static ImVec2 PopoutCanvasZeroPoint(const PixelEditorPanel& panel,
                                      const std::string& key) {
    auto it = panel.popout_canvases_.find(key);
    if (it == panel.popout_canvases_.end() || it->second == nullptr) {
      return ImVec2(0.0f, 0.0f);
    }
    return it->second->zero_point();
  }
  static float PopoutCanvasZoom(const PixelEditorPanel& panel,
                                const std::string& key) {
    auto it = panel.popout_view_states_.find(key);
    return it != panel.popout_view_states_.end() ? it->second.zoom : 1.0f;
  }
};

namespace {

std::filesystem::path MakeTempDir(const std::string& prefix) {
  const auto unique =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() /
                   (prefix + std::to_string(unique));
  std::filesystem::create_directories(dir);
  return dir;
}

class GraphicsEditorSafetyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    gfx::Arena::Get().ClearTextureQueue();
    saved_owner_ = gfx::Arena::Get().gfx_sheets_owner();
    prev_imgui_ = ImGui::GetCurrentContext();
    imgui_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui_);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280, 800);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    clipboard_text_.clear();
    auto& platform_io = ImGui::GetPlatformIO();
    platform_io.Platform_ClipboardUserData = &clipboard_text_;
    platform_io.Platform_GetClipboardTextFn = [](ImGuiContext* ctx) {
      return static_cast<std::string*>(
                 ctx->PlatformIO.Platform_ClipboardUserData)
          ->c_str();
    };
    platform_io.Platform_SetClipboardTextFn = [](ImGuiContext* ctx,
                                                 const char* text) {
      *static_cast<std::string*>(ctx->PlatformIO.Platform_ClipboardUserData) =
          text != nullptr ? text : "";
    };
  }

  void TearDown() override {
    for (auto& [id, bmp] : saved_sheets_) {
      gfx::Arena::Get().mutable_gfx_sheets()->at(id) = std::move(bmp);
    }
    saved_sheets_.clear();
    gfx::Arena::Get().set_gfx_sheets_owner(saved_owner_);
    gfx::Arena::Get().ClearTextureQueue();
    for (auto* data : registered_game_data_) {
      gfx::PaletteManager::Get().ReleaseSession(data);
    }
    registered_game_data_.clear();
    ImGui::SetCurrentContext(prev_imgui_);
    if (imgui_ != nullptr) {
      ImGui::DestroyContext(imgui_);
      imgui_ = nullptr;
    }
    for (const auto& dir : temp_dirs_) {
      std::error_code ec;
      std::filesystem::remove_all(dir, ec);
    }
  }

  void BackupArenaSheet(uint16_t sheet_id) {
    if (saved_sheets_.count(sheet_id) == 0) {
      saved_sheets_[sheet_id] =
          std::move(gfx::Arena::Get().mutable_gfx_sheets()->at(sheet_id));
    }
  }

  std::unique_ptr<zelda3::GameData> MakeGameDataWithSheets(Rom* rom,
                                                           uint8_t fill_byte) {
    auto data = std::make_unique<zelda3::GameData>();
    data->set_rom(rom);
    data->graphics_buffer.assign(
        zelda3::kGfxSheetCount * zelda3::GraphicsSheetStore::kSheetBytes,
        fill_byte);
    data->sheet_store.MarkAllSheetsChanged();
    gfx::SnesPalette pal;
    for (int i = 0; i < 16; ++i) {
      pal.AddColor(gfx::SnesColor(static_cast<uint16_t>(i * 0x0421)));
    }
    data->palette_groups.overworld_animated.AddPalette(pal);
    data->palette_groups.overworld_main.AddPalette(pal);
    registered_game_data_.push_back(data.get());
    return data;
  }

  ImGuiContext* prev_imgui_ = nullptr;
  ImGuiContext* imgui_ = nullptr;
  std::string clipboard_text_;
  const void* saved_owner_ = nullptr;
  std::map<uint16_t, gfx::Bitmap> saved_sheets_;
  std::vector<zelda3::GameData*> registered_game_data_;
  std::vector<std::filesystem::path> temp_dirs_;
};

TEST_F(GraphicsEditorSafetyTest,
       ClipboardImportPasteUsesNonOwningImGuiStringSafely) {
  GraphicsEditor editor;
  ImGui::SetClipboardText("ABCD1234");
  ASSERT_STREQ(ImGui::GetClipboardText(), "ABCD1234");

  constexpr ImGuiWindowFlags kHostFlags = ImGuiWindowFlags_NoSavedSettings |
                                          ImGuiWindowFlags_NoMove |
                                          ImGuiWindowFlags_NoResize;
  auto probe = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(400, 300), ImGuiCond_Always);
    ImGui::Begin("ClipboardHost", nullptr, kHostFlags);
    gui::TextWithSeparators("Clipboard Import");
    ImGui::Button("Paste From Clipboard");
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    ImGui::End();
    ImGui::Render();
    return ImVec2((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
  };
  const ImVec2 click_pos = probe();

  auto draw_host = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(400, 300), ImGuiCond_Always);
    ImGui::Begin("ClipboardHost", nullptr, kHostFlags);
    EXPECT_TRUE(GraphicsEditorUnitTestPeer::DrawClipboardImport(editor).ok());
    ImGui::End();
    ImGui::Render();
  };

  auto& io = ImGui::GetIO();
  draw_host();
  io.AddMousePosEvent(click_pos.x, click_pos.y);
  draw_host();
  io.AddMouseButtonEvent(0, true);
  draw_host();
  io.AddMouseButtonEvent(0, false);
  draw_host();

  ASSERT_TRUE(GraphicsEditorUnitTestPeer::TempRom(editor).is_loaded())
      << "status=" << GraphicsEditorUnitTestPeer::Status(editor);
  EXPECT_EQ(GraphicsEditorUnitTestPeer::TempRom(editor).size(), 8u);
}

TEST_F(GraphicsEditorSafetyTest,
       NullRomAndOutOfBoundsPaletteSelectionsFailCleanly) {
  GraphicsEditor editor(nullptr);
  EXPECT_TRUE(editor.Load().ok());

  ImGui::NewFrame();
  ImGui::Begin("PaletteControlsNullRom", nullptr,
               ImGuiWindowFlags_NoSavedSettings);
  EXPECT_TRUE(GraphicsEditorUnitTestPeer::DrawPaletteControls(editor).ok());
  ImGui::End();
  ImGui::Render();

  // Compressed LZ2 terminator byte 0xFF decodes cleanly to a 1536-byte 3bpp
  // buffer (64 tiles * 24 bytes), exercising DecompressImportData palette
  // guards with and without a ROM loaded.
  std::vector<uint8_t> minimal_lz2(0x100, 0xFF);
  ASSERT_TRUE(
      GraphicsEditorUnitTestPeer::LoadTempRomData(editor, minimal_lz2).ok());
  EXPECT_TRUE(
      GraphicsEditorUnitTestPeer::DecompressImportData(editor, 0x600).ok());

  // Without a ROM/col file loaded, DecompressSuperDonkey returns an error.
  GraphicsEditorUnitTestPeer::ClearColFile(editor);
  EXPECT_FALSE(GraphicsEditorUnitTestPeer::DecompressSuperDonkey(editor).ok());

  // COL palette index out of range returns OutOfRangeError cleanly.
  gfx::PaletteGroup col_group;
  gfx::SnesPalette pal;
  pal.AddColor(gfx::SnesColor(0x7FFF));
  col_group.AddPalette(pal);
  GraphicsEditorUnitTestPeer::SetColPalette(editor, col_group);
  GraphicsEditorUnitTestPeer::SetPaletteSelection(editor, 0, 5);
  const auto col_status =
      GraphicsEditorUnitTestPeer::DecompressSuperDonkey(editor);
  EXPECT_TRUE(absl::IsOutOfRange(col_status)) << col_status;

  // ROM palette group and palette index out-of-range checks.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x10000, 0)).ok());
  auto data = MakeGameDataWithSheets(&rom, 1);
  editor.set_rom(&rom);
  editor.SetGameData(data.get());
  GraphicsEditorUnitTestPeer::ClearColFile(editor);

  GraphicsEditorUnitTestPeer::SetPaletteSelection(editor, 999, 0);
  EXPECT_TRUE(
      GraphicsEditorUnitTestPeer::DecompressImportData(editor, 0x600).ok());
  const auto bad_group =
      GraphicsEditorUnitTestPeer::DecompressSuperDonkey(editor);
  EXPECT_TRUE(absl::IsOutOfRange(bad_group)) << bad_group;

  GraphicsEditorUnitTestPeer::SetPaletteSelection(editor, 0, 999);
  const auto bad_index =
      GraphicsEditorUnitTestPeer::DecompressSuperDonkey(editor);
  EXPECT_TRUE(absl::IsOutOfRange(bad_index)) << bad_index;
}

TEST_F(GraphicsEditorSafetyTest,
       PlanAndSaveReadCanonicalSheetStoreInsteadOfStaleArena) {
  constexpr uint16_t kSheetId = 0x20;
  BackupArenaSheet(kSheetId);

  auto fixture = test::BuildGfxSheetTestRom();
  std::fill(fixture.bytes.begin() + 0x7FC0, fixture.bytes.begin() + 0x7FD5,
            ' ');
  fixture.bytes[0x7FD9] = 0x01;  // US region

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  auto data = MakeGameDataWithSheets(&rom, 0);
  for (const auto& [id, bytes] : fixture.sheets) {
    if (id < zelda3::kGfxSheetCount &&
        bytes.size() == zelda3::GraphicsSheetStore::kSheetBytes) {
      std::copy(bytes.begin(), bytes.end(),
                data->graphics_buffer.begin() +
                    id * zelda3::GraphicsSheetStore::kSheetBytes);
    }
  }
  data->sheet_store.MarkAllSheetsChanged();

  // Put distinct pixels in canonical SheetStore vs stale pixels in Arena.
  const std::vector<uint8_t> canonical_pixels(
      zelda3::GraphicsSheetStore::kSheetBytes, 0x05);
  ASSERT_TRUE(data->sheet_store.WriteSheet(kSheetId, canonical_pixels).ok());

  std::vector<uint8_t> stale_arena_pixels(canonical_pixels.size(), 0x02);
  auto& arena_sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
  arena_sheet.Create(128, 32, 8, stale_arena_pixels);
  gfx::Arena::Get().set_gfx_sheets_owner(data.get());

  WorkspaceWindowManager windows;
  EditorDependencies deps;
  deps.rom = &rom;
  deps.game_data = data.get();
  deps.window_manager = &windows;

  GraphicsEditor editor(&rom);
  editor.SetDependencies(deps);
  editor.SetGameData(data.get());
  editor.Initialize();
  editor.mutable_state().MarkSheetModified(kSheetId);

  const auto plan = editor.PlanGraphicsSave();
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->size(), 1u);
  EXPECT_TRUE((*plan)[0].refusal.empty()) << (*plan)[0].refusal;

  // PlanGraphicsSave started with SyncArenaFromStore, syncing Arena to 0x05.
  EXPECT_EQ(arena_sheet.vector()[0], 0x05);

  // Re-poison Arena again before SaveRomData to prove SaveRomData re-syncs
  // from SheetStore and writes canonical SheetStore bytes to the ROM.
  arena_sheet.set_data(stale_arena_pixels);
  ASSERT_TRUE(GraphicsEditorUnitTestPeer::SaveRomData(editor).ok());
  EXPECT_EQ(arena_sheet.vector()[0], 0x05);

  const auto rom_sheet = zelda3::ReadGfxSheetData(rom, kSheetId);
  ASSERT_TRUE(rom_sheet.ok()) << rom_sheet.status();
  const auto decoded = gfx::SnesTo8bppSheet(*rom_sheet, /*bpp=*/3);
  ASSERT_FALSE(decoded.empty());
  EXPECT_EQ(decoded[0], 0x05);
}

TEST_F(GraphicsEditorSafetyTest, WorldPaintSwitchAndSavePreservesBothPlanes) {
  using World = zelda3::GfxSheetWindowWorld;
  constexpr uint16_t sheet = 0xDF;
  BackupArenaSheet(sheet);
  for (const bool paint_second_world : {false, true}) {
    SCOPED_TRACE(paint_second_world);
    auto fixture = test::BuildWindowGfxSheetTestRom();
    std::vector<uint8_t> lw(4096, 2), dg(4096, 3);
    // Give the original streams room for the constant-color edits; allocation
    // policy is covered by the writer tests, not this navigation regression.
    lw[7] = 4;
    dg[8] = 6;
    auto cursor = test::StoreWindowCompressedSheet(
        fixture.bytes, World::kLightWorld, sheet, 0x2F0000,
        gfx::IndexedToSnesSheet(lw, 3));
    test::StoreWindowCompressedSheet(fixture.bytes, World::kDungeon, sheet,
                                     cursor, gfx::IndexedToSnesSheet(dg, 3));
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
    auto data = MakeGameDataWithSheets(&rom, 0);
    data->graphics_buffer.resize(zelda3::kNumGfxSheets * 4096u);
    data->sheet_store.MarkAllSheetsChanged();
    const auto window = zelda3::ResolveGfxSheetWindowLayout(rom);
    ASSERT_TRUE(window.ok());
    data->gfx_sheet_window = *window;
    data->SetWindowSheetPixels(World::kLightWorld, sheet, lw);
    data->SetWindowSheetPixels(World::kDungeon, sheet, dg);
    const auto tables = test::OracleGfxSheetTables();
    data->gfx_sheet_table = {tables.bank,           tables.high, tables.low,
                             zelda3::kNumGfxSheets, false,       true};
    gfx::Arena::Get().set_gfx_sheets_owner(data.get());
    WorkspaceWindowManager windows;
    EditorDependencies deps;
    deps.rom = &rom;
    deps.game_data = data.get();
    deps.window_manager = &windows;
    GraphicsEditor editor(&rom);
    editor.SetDependencies(deps);
    editor.SetGameData(data.get());
    editor.Initialize();
    editor.SelectSheet(sheet);
    const std::vector<uint8_t> dg_edit(4096, 5), lw_edit(4096, 6);
    ASSERT_TRUE(CommitSheetPixels(editor.mutable_state(), sheet, dg_edit).ok());
    editor.SetOosgEditWorld(World::kLightWorld);
    editor.SelectSheet(sheet);
    if (paint_second_world)
      ASSERT_TRUE(
          CommitSheetPixels(editor.mutable_state(), sheet, lw_edit).ok());
    const auto plan = editor.PlanGraphicsSave();
    ASSERT_TRUE(plan.ok()) << plan.status();
    ASSERT_EQ(plan->size(), 1u);
    ASSERT_TRUE(plan->front().refusal.empty()) << plan->front().refusal;
    EXPECT_TRUE(editor.state().HasUnsavedChanges());
    ASSERT_TRUE(editor.BeginSaveTransaction().ok());
    const auto saved = GraphicsEditorUnitTestPeer::SaveRomData(editor);
    ASSERT_TRUE(saved.ok()) << saved;
    EXPECT_TRUE(editor.state().oosg_modified_worlds.empty());
    // A later participant failing normal Save must retain the world destinations.
    editor.RollbackSaveTransaction();
    EXPECT_EQ(editor.state().oosg_modified_worlds.at(sheet).size(),
              paint_second_world ? 2u : 1u);
    ASSERT_TRUE(GraphicsEditorUnitTestPeer::SaveRomData(editor).ok());
    for (const auto world : {World::kDungeon, World::kLightWorld}) {
      auto reopened = zelda3::ReadGfxSheetDataForWorld(rom, sheet, world);
      ASSERT_TRUE(reopened.ok()) << reopened.status();
      EXPECT_EQ(gfx::SnesTo8bppSheet(*reopened, 3),
                world == World::kDungeon ? dg_edit
                                         : (paint_second_world ? lw_edit : lw));
    }
    editor.SetOosgEditWorld(World::kDungeon);
    editor.SelectSheet(sheet);
    EXPECT_EQ(data->sheet_store.Sheet(sheet)[0], 5);
  }
}

TEST_F(GraphicsEditorSafetyTest, DetachedSpritePagesAreOneScratchEdit) {
  const auto root = MakeTempDir("yaze_scratch_sprite_");
  temp_dirs_.push_back(root);
  const auto path = (root / "scratch.json").string();
  Rom rom;
  auto data = MakeGameDataWithSheets(&rom, 0);
  GraphicsEditor editor(&rom);
  editor.SetGameData(data.get());
  auto& scratch =
      GraphicsEditorUnitTestPeer::InstallPreviewScratch(editor, path);
  auto& history = GraphicsEditorUnitTestPeer::PreviewHistory(editor);
  std::vector<GraphicsScratchAsset> pages(3);
  for (int i = 0; i < 3; ++i) {
    pages[i].name = "Study " + std::to_string(i + 1);
    pages[i].pixels[3] = i + 1;
    pages[i].palette[i + 1] = 0x7c00;
  }
  auto invalid = pages;
  invalid.back().pixels[3] = 16;
  EXPECT_FALSE(scratch.CreateDetachedDrafts(invalid, "test").ok());
  EXPECT_TRUE(scratch.library().assets.empty());
  EXPECT_FALSE(history.CanUndo());
  auto first = scratch.CreateDetachedDrafts(pages, "iPad test");
  ASSERT_TRUE(first.ok()) << first.status();
  ASSERT_EQ(scratch.library().assets.size(), 3u);
  EXPECT_EQ(scratch.selected_id(), *first);
  ASSERT_TRUE(history.Undo().ok());
  EXPECT_TRUE(scratch.library().assets.empty());
  ASSERT_TRUE(history.Redo().ok());
  GraphicsEditor reopened_editor(&rom);
  reopened_editor.SetGameData(data.get());
  auto& reopened =
      GraphicsEditorUnitTestPeer::InstallPreviewScratch(reopened_editor, path);
  const auto& saved = reopened.library();
  ASSERT_EQ(saved.assets.size(), 3u);
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(saved.assets[i].pixels[3], i + 1);
    EXPECT_EQ(saved.assets[i].palette[i + 1], 0x7c00);
    EXPECT_EQ(saved.assets[i].source, "iPad test");
  }
  std::vector<GraphicsScratchAsset> full(GraphicsScratchLibrary::kMaxAssets - 4,
                                         pages.front());
  ASSERT_TRUE(reopened.CreateDetachedDrafts(std::move(full), "Other").ok());
  const auto before = reopened.library().Serialize();
  EXPECT_FALSE(reopened.CreateDetachedDrafts(pages, "No space").ok());
  EXPECT_EQ(reopened.library().Serialize(), before);
}

TEST_F(GraphicsEditorSafetyTest, PreviewUndoStaysWithItsSourceAcrossAreas) {
  const auto root = MakeTempDir("yaze_preview_history_");
  temp_dirs_.push_back(root);
  Rom rom;
  auto data = MakeGameDataWithSheets(&rom, 0);
  std::array<uint8_t, 64> cove{}, other{};
  cove.fill(9);
  other.fill(12);
  GraphicsEditor editor(&rom);
  editor.SetGameData(data.get());
  auto& scratch = GraphicsEditorUnitTestPeer::InstallPreviewScratch(
      editor, (root / "scratch.json").string());
  GraphicsScratchAsset normal;
  normal.name = "Ordinary draft";
  const auto ordinary = scratch.CreateCharacterDraft(normal);
  ASSERT_TRUE(ordinary.ok());
  bool reject = false;
  uint16_t shade = 0;
  auto open = [&](int parent, std::array<uint8_t, 64>* pixels) {
    GraphicsEditContext ctx;
    ctx.owner = data.get();
    ctx.resolved.surface = "overworld_map";
    ctx.resolved.parent_id = parent;
    GraphicsEditTarget target;
    target.tile_index = 9;
    target.preview_character_id = 0x0C9;
    target.is_4bpp_preview = true;
    target.preview_pixels = *pixels;
    if (shade && parent == 0x81)
      target.preview_pixels[0] = 9;  // Stale palette-pass input.
    target.commit_preview_pixels = [pixels, &reject](const auto& updated) {
      if (reject)
        return absl::FailedPreconditionError("Preview unavailable");
      *pixels = updated;
      return absl::OkStatus();
    };
    for (int c = 0; c < 16; ++c)
      target.palette.AddColor(
          gfx::SnesColor(static_cast<uint16_t>(c * 0x421 + shade)));
    ctx.targets.push_back(std::move(target));
    return editor.OpenInContext(std::move(ctx));
  };
  ASSERT_TRUE(open(0x81, &cove).ok());
  const auto first = scratch.selected_id();
  ASSERT_NE(first, 0u);
  ASSERT_TRUE(scratch.PaintSelectedPixel(72, 0, 15).ok());
  ASSERT_EQ(cove[0], 15);
  shade = 1;
  ASSERT_TRUE(open(0x81, &cove).ok());
  ASSERT_EQ(scratch.selected_id(), first);
  EXPECT_EQ(scratch.AssetById(first)->pixels[72], 15);
  EXPECT_EQ(cove[0], 15);  // Navigation preserves the stroke.
  ASSERT_TRUE(scratch.IsAssetDirty(first));
  EXPECT_EQ(scratch.AssetById(first)->palette[1], 0x422);
  ASSERT_TRUE(open(0x38, &other).ok());
  const auto second = scratch.selected_id();
  EXPECT_NE(first, second);
  const auto expected = other;
  auto& history = GraphicsEditorUnitTestPeer::PreviewHistory(editor);
  reject = true;
  EXPECT_FALSE(history.Undo().ok());
  EXPECT_TRUE(history.CanUndo());
  EXPECT_EQ(scratch.AssetById(first)->pixels[72], 15);
  EXPECT_EQ(cove[0], 15);
  EXPECT_EQ(other, expected);
  reject = false;
  ASSERT_TRUE(history.Undo().ok());
  EXPECT_EQ(cove[0], 9);
  EXPECT_EQ(other, expected);
  ASSERT_NE(scratch.AssetById(second), nullptr);
  EXPECT_EQ(scratch.AssetById(second)->pixels[72], 12);
  EXPECT_EQ(scratch.AssetById(first)->palette[1], 0x422);
  ASSERT_TRUE(history.Undo().ok());
  ASSERT_EQ(scratch.AssetById(*ordinary), nullptr);
  ASSERT_NE(scratch.AssetById(first), nullptr);
  ASSERT_NE(scratch.AssetById(second), nullptr);
  ASSERT_TRUE(history.Redo().ok());
  ASSERT_TRUE(scratch.Flush().ok());
  EXPECT_TRUE(scratch.IsAssetDirty(first));
  const auto stored =
      graphics_scratch_storage::LoadLibrary((root / "scratch.json").string());
  ASSERT_TRUE(stored.ok());
  ASSERT_EQ(stored->library.assets.size(), 1u);
  EXPECT_EQ(stored->library.assets.front().id, *ordinary);
  ASSERT_TRUE(history.Redo().ok());
  EXPECT_EQ(cove[0], 15);
  EXPECT_EQ(other, expected);
  ASSERT_NE(scratch.AssetById(second), nullptr);
  EXPECT_EQ(scratch.AssetById(second)->pixels[72], 12);
  editor.SetGameData(nullptr);
  EXPECT_FALSE(history.Undo().ok());
  EXPECT_TRUE(history.CanUndo());
  EXPECT_EQ(cove[0], 15);
  EXPECT_EQ(other, expected);
  EXPECT_EQ(scratch.AssetById(first)->pixels[72], 15);
}

TEST_F(GraphicsEditorSafetyTest, MinishJumpRejectsAbsentOrTruncatedPlane) {
  using World = zelda3::GfxSheetWindowWorld;
  constexpr uint16_t sheet = 0xE2;
  BackupArenaSheet(sheet);
  Rom rom;
  auto data = MakeGameDataWithSheets(&rom, 0);
  data->graphics_buffer.resize(zelda3::kNumGfxSheets * 4096u, 2);
  data->sheet_store.MarkAllSheetsChanged();
  auto& rows = data->source_world_sheet_pixels;
  rows[static_cast<size_t>(World::kLightWorld)][sheet].assign(4096, 2);
  gfx::Arena::Get().set_gfx_sheets_owner(data.get());
  WorkspaceWindowManager windows;
  EditorDependencies deps;
  deps.rom = &rom;
  deps.game_data = data.get();
  deps.window_manager = &windows;
  GraphicsEditor editor(&rom);
  editor.SetDependencies(deps);
  editor.SetGameData(data.get());
  editor.Initialize();
  editor.SetOosgEditWorld(World::kLightWorld);
  editor.SelectSheet(sheet);
  GraphicsEditContext ctx;
  ctx.owner = data.get();
  GraphicsEditTarget target;
  target.sheet_id = sheet;
  for (int i = 0; i < 8; ++i)
    target.palette.AddColor(gfx::SnesColor(static_cast<uint16_t>(i * 0x421)));
  ctx.targets.push_back(target);
  const auto revision = editor.state().source_context_revision;
  auto& minish = rows[static_cast<size_t>(World::kMinish)];
  for (int size : {0, 4095, 4097}) {
    if (size)
      minish[sheet].assign(size, 5);
    EXPECT_FALSE(editor.OpenWorldContext(ctx, World::kMinish).ok());
    EXPECT_EQ(editor.oosg_edit_world(), World::kLightWorld);
    EXPECT_EQ(editor.state().source_context_revision, revision);
    EXPECT_EQ(data->sheet_store.Sheet(sheet)[0], 2);
  }
  minish[sheet].assign(4096, 5);
  editor.mutable_state().selection.is_floating = true;
  EXPECT_FALSE(editor.OpenWorldContext(ctx, World::kMinish).ok());
  EXPECT_TRUE(editor.state().selection.is_floating);
  EXPECT_EQ(editor.state().source_context_revision, revision);
  EXPECT_EQ(editor.oosg_edit_world(), World::kLightWorld);
  EXPECT_EQ(data->sheet_store.Sheet(sheet)[0], 2);
  editor.mutable_state().selection.is_floating = false;
  ASSERT_TRUE(editor.OpenWorldContext(ctx, World::kMinish).ok());
  EXPECT_EQ(editor.oosg_edit_world(), World::kMinish);
  ASSERT_TRUE(editor.state().source_context);
  EXPECT_TRUE(editor.state().source_context->plane_pinned);
  EXPECT_EQ(editor.state().source_context->bound_world, World::kMinish);
  EXPECT_EQ(data->sheet_store.Sheet(sheet)[0], 5);
  EXPECT_EQ(rows[static_cast<size_t>(World::kLightWorld)][sheet][0], 2);
}

TEST_F(GraphicsEditorSafetyTest, OpenInContextLoadsSelectedOosgWorldPlane) {
  using World = zelda3::GfxSheetWindowWorld;
  constexpr uint16_t sheet = 0xDF;
  BackupArenaSheet(sheet);
  auto fixture = test::BuildWindowGfxSheetTestRom();
  std::vector<uint8_t> lw(4096, 2);
  std::vector<uint8_t> sp(4096, 4);
  auto cursor = test::StoreWindowCompressedSheet(
      fixture.bytes, World::kLightWorld, sheet, 0x2F0000,
      gfx::IndexedToSnesSheet(lw, 3));
  test::StoreWindowCompressedSheet(fixture.bytes, World::kSpecialWorld, sheet,
                                   cursor, gfx::IndexedToSnesSheet(sp, 3));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  auto data = MakeGameDataWithSheets(&rom, 0);
  data->graphics_buffer.resize(zelda3::kNumGfxSheets * 4096u);
  data->sheet_store.MarkAllSheetsChanged();
  const auto window = zelda3::ResolveGfxSheetWindowLayout(rom);
  ASSERT_TRUE(window.ok());
  data->gfx_sheet_window = *window;
  data->SetWindowSheetPixels(World::kLightWorld, sheet, lw);
  data->SetWindowSheetPixels(World::kSpecialWorld, sheet, sp);
  const auto tables = test::OracleGfxSheetTables();
  data->gfx_sheet_table = {tables.bank,           tables.high, tables.low,
                           zelda3::kNumGfxSheets, false,       true};
  gfx::Arena::Get().set_gfx_sheets_owner(data.get());

  WorkspaceWindowManager windows;
  EditorDependencies deps;
  deps.rom = &rom;
  deps.game_data = data.get();
  deps.window_manager = &windows;
  GraphicsEditor editor(&rom);
  editor.SetDependencies(deps);
  editor.SetGameData(data.get());
  editor.Initialize();

  // Start on Light World pixels (value 2).
  editor.SetOosgEditWorld(World::kLightWorld);
  editor.SelectSheet(sheet);
  ASSERT_EQ(data->sheet_store.Sheet(sheet)[0], 2);

  // Switch to Special World and open via OpenInContext (the overworld jump path).
  editor.SetOosgEditWorld(World::kSpecialWorld);
  GraphicsEditContext ctx;
  ctx.owner = data.get();
  ctx.label = "OW $90";
  GraphicsEditTarget target;
  target.sheet_id = sheet;
  target.label = "Sheet $DF";
  for (int c = 0; c < 8; ++c) {
    target.palette.AddColor(gfx::SnesColor(static_cast<uint16_t>(c * 0x0421)));
  }
  ctx.targets.push_back(std::move(target));
  const auto opened = editor.OpenInContext(ctx);
  ASSERT_TRUE(opened.ok()) << opened;
  EXPECT_EQ(data->sheet_store.Sheet(sheet)[0], 4);
}

TEST_F(GraphicsEditorSafetyTest,
       SourceWorldPaintSwitchPrepareAndCommitPreservesBothFiles) {
  using World = zelda3::GfxSheetWindowWorld;
  constexpr uint16_t sheet = 0xDF;
  BackupArenaSheet(sheet);
  const auto root =
      std::filesystem::temp_directory_path() /
      ("yaze-world-save-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(root / "Data/graphics");
  const auto write = [](const std::filesystem::path& path,
                        const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
  };
  const std::vector<uint8_t> lw(4096, 2), dg(4096, 3);
  write(root / "Data/graphics/lw.txt", core::GfxSheetSource::EncodeText(lw));
  write(root / "Data/graphics/dg.txt", core::GfxSheetSource::EncodeText(dg));
  const nlohmann::json spec = {
      {"schema_version", 2},
      {"start", "0x40D000"},
      {"capacity", "0x3000"},
      {"encoding", "lz2"},
      {"sheets",
       {{{"global_sheet", sheet},
         {"worlds", {0}},
         {"source", "lw.txt"},
         {"decoded_sha256", core::GfxSheetSource::DecodedSha256(lw)},
         {"why", "LW"}},
        {{"global_sheet", sheet},
         {"worlds", {3}},
         {"source", "dg.txt"},
         {"decoded_sha256", core::GfxSheetSource::DecodedSha256(dg)},
         {"why", "Dungeon"}}}}};
  const auto spec_text = spec.dump(2) + "\n";
  write(root / "Data/graphics/source_sprite_sheets.json", spec_text);
  project::YazeProject project;
  project.filepath = (root / "source.yaze").string();
  project.code_folder = root.string();
  project.name = "World save regression";
  project.graphics_sheets.source_spec =
      "Data/graphics/source_sprite_sheets.json";
  project.graphics_sheets.source_spec_sha1 =
      core::GfxSheetSource::SpecSha1(spec_text);
  ASSERT_TRUE(project.Save().ok());
  auto source = core::GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  auto fixture = test::BuildGfxSheetTestRom();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  auto data = MakeGameDataWithSheets(&rom, 0);
  data->graphics_buffer.resize(zelda3::kNumGfxSheets * 4096u);
  data->gfx_sheet_source = std::move(*source);
  data->source_world_sheet_pixels[0][sheet] = lw;
  data->source_world_sheet_pixels[3][sheet] = dg;
  gfx::Arena::Get().set_gfx_sheets_owner(data.get());
  WorkspaceWindowManager windows;
  EditorDependencies deps;
  deps.rom = &rom;
  deps.game_data = data.get();
  deps.project = &project;
  deps.window_manager = &windows;
  GraphicsEditor editor(&rom);
  editor.SetDependencies(deps);
  editor.SetGameData(data.get());
  editor.Initialize();
  editor.SelectSheet(sheet);
  const std::vector<uint8_t> dg_edit(4096, 5), lw_edit(4096, 6);
  ASSERT_TRUE(CommitSheetPixels(editor.mutable_state(), sheet, dg_edit).ok());
  editor.SetOosgEditWorld(World::kLightWorld);
  editor.SelectSheet(sheet);
  ASSERT_TRUE(CommitSheetPixels(editor.mutable_state(), sheet, lw_edit).ok());
  editor.SetOosgEditWorld(World::kDungeon);
  editor.SelectSheet(sheet);
  EXPECT_EQ(data->sheet_store.Sheet(sheet)[0], 5);
  write(root / "Data/graphics/lw.txt", "changed by another source editor");
  EXPECT_FALSE(editor.PrepareSourceProjectSave().ok());
  EXPECT_EQ(editor.state().oosg_modified_worlds.at(sheet).size(), 2u);
  write(root / "Data/graphics/lw.txt", core::GfxSheetSource::EncodeText(lw));
  auto plan = editor.PrepareSourceProjectSave();
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->world_sheets.at({0, sheet}).pixels, lw_edit);
  EXPECT_EQ(plan->world_sheets.at({3, sheet}).pixels, dg_edit);
  EXPECT_EQ(editor.state().oosg_modified_worlds.at(sheet).size(), 2u);
  for (const auto& update : plan->updates)
    write(update.target, update.after);
  project.graphics_sheets.source_spec_sha1 = plan->sha1;
  ASSERT_TRUE(project.Save().ok());
  auto reopened = core::GfxSheetSource::Load(project);
  ASSERT_TRUE(reopened.ok()) << reopened.status();
  EXPECT_EQ(reopened->FindSheet(sheet, 0)->pixels, lw_edit);
  EXPECT_EQ(reopened->FindSheet(sheet, 3)->pixels, dg_edit);
  editor.ProjectSourceSaveCommitted(std::move(*plan),
                                    "committed test descriptor");
  EXPECT_FALSE(editor.state().HasUnsavedChanges());
  EXPECT_TRUE(editor.state().oosg_modified_worlds.empty());
  std::filesystem::remove_all(root);
}

TEST_F(GraphicsEditorSafetyTest,
       LinkAndPolyhedralDirtyFlagsWireIntoPendingChangesAndRestoreBackup) {
  auto fixture = test::BuildGfxSheetTestRom();
  std::vector<uint8_t> rom_bytes = fixture.bytes;
  // Seed recognizable vanilla bytes at Link GFX ($80000) and palettes ($0DD308).
  constexpr uint32_t kLinkGfxBase = 0x80000;
  constexpr uint32_t kLinkPalBase = 0x0DD308;
  rom_bytes[kLinkGfxBase] = 0x42;
  rom_bytes[kLinkGfxBase + 1] = 0x24;
  rom_bytes[kLinkPalBase] = 0x11;
  rom_bytes[kLinkPalBase + 1] = 0x22;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());
  auto data = MakeGameDataWithSheets(&rom, 1);

  WorkspaceWindowManager windows;
  EditorDependencies deps;
  deps.rom = &rom;
  deps.game_data = data.get();
  deps.window_manager = &windows;

  GraphicsEditor editor(&rom);
  editor.SetDependencies(deps);
  editor.SetGameData(data.get());
  editor.Initialize();

  auto* link_panel = GraphicsEditorUnitTestPeer::LinkPanel(editor);
  auto* poly_panel = GraphicsEditorUnitTestPeer::PolyPanel(editor);
  ASSERT_NE(link_panel, nullptr);
  ASSERT_NE(poly_panel, nullptr);
  EXPECT_FALSE(editor.HasPendingGraphicsChanges());

  gfx::ZsprData zspr;
  zspr.metadata.display_name = "TestLink";
  zspr.metadata.sprite_type = gfx::ZsprLoader::kLinkSpriteType;
  zspr.sprite_data.assign(gfx::ZsprLoader::kExpectedSpriteDataSize, 0x99);
  zspr.palette_data.assign(gfx::ZsprLoader::kExpectedPaletteDataSize, 0x77);
  GraphicsEditorUnitTestPeer::ApplyZsprToPanel(*link_panel, zspr);

  EXPECT_TRUE(link_panel->HasUnsavedChanges());
  EXPECT_TRUE(link_panel->has_pre_import_backup());
  EXPECT_TRUE(editor.HasPendingGraphicsChanges());
  EXPECT_NE(rom.vector()[kLinkGfxBase], 0x42);

  auto snap = editor.BuildContextSnapshot();
  EXPECT_TRUE(snap.has_pending_changes);
  EXPECT_NE(snap.pending_label.find("Link ZSPR"), std::string::npos);

  GraphicsEditorUnitTestPeer::ResetLinkToPreImport(*link_panel);
  EXPECT_FALSE(link_panel->HasUnsavedChanges());
  EXPECT_FALSE(link_panel->has_pre_import_backup());
  EXPECT_EQ(rom.vector()[kLinkGfxBase], 0x42);
  EXPECT_EQ(rom.vector()[kLinkGfxBase + 1], 0x24);
  EXPECT_EQ(rom.vector()[kLinkPalBase], 0x11);

  poly_panel->SetDirty(true);
  EXPECT_TRUE(poly_panel->dirty());
  EXPECT_TRUE(editor.HasPendingGraphicsChanges());
  snap = editor.BuildContextSnapshot();
  EXPECT_NE(snap.pending_label.find("polyhedral 3D"), std::string::npos);
  poly_panel->SetDirty(false);
  EXPECT_FALSE(editor.HasPendingGraphicsChanges());
}

TEST_F(GraphicsEditorSafetyTest,
       InvalidateAndRefreshRomBackedStateClearCachesAndBumpSameRomGeneration) {
  auto fixture = test::BuildGfxSheetTestRom();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  auto data = MakeGameDataWithSheets(&rom, 3);

  WorkspaceWindowManager windows;
  EditorDependencies deps;
  deps.rom = &rom;
  deps.game_data = data.get();
  deps.window_manager = &windows;

  GraphicsEditor editor(&rom);
  editor.SetDependencies(deps);
  editor.SetGameData(data.get());
  editor.Initialize();

  auto* cache = GraphicsEditorUnitTestPeer::CustomCache(editor);
  auto* link_panel = GraphicsEditorUnitTestPeer::LinkPanel(editor);
  ASSERT_NE(cache, nullptr);
  ASSERT_NE(link_panel, nullptr);

  editor.mutable_state().open_sheets.insert(5);
  editor.mutable_state().selected_sheets.insert(5);
  editor.mutable_state().preview_palettes[5] = {"dungeon_main", 0, 0, 0};
  GraphicsEditContext ctx;
  ctx.owner = data.get();
  ctx.label = "Room 5";
  editor.mutable_state().source_context = ctx;

  core::CustomGfxManifest manifest;
  manifest.assets.push_back(core::CustomGfxAsset{});
  GraphicsEditorUnitTestPeer::SetLastManifest(editor, manifest);

  const uint64_t gen0 = editor.rom_reload_generation();
  // Calling set_rom with the exact same Rom* pointer must still invalidate.
  editor.set_rom(&rom);
  EXPECT_GT(editor.rom_reload_generation(), gen0);
  EXPECT_EQ(link_panel->rom_reload_generation(),
            editor.rom_reload_generation());
  EXPECT_FALSE(GraphicsEditorUnitTestPeer::HasLastManifest(editor));
  EXPECT_TRUE(editor.mutable_state().open_sheets.empty());
  EXPECT_TRUE(editor.mutable_state().selected_sheets.empty());
  EXPECT_FALSE(editor.mutable_state().source_context.has_value());
  EXPECT_TRUE(editor.mutable_state().preview_palettes.empty());

  const uint64_t gen1 = editor.rom_reload_generation();
  EXPECT_TRUE(editor.RefreshRomBackedState().ok());
  EXPECT_GT(editor.rom_reload_generation(), gen1);
}

TEST_F(GraphicsEditorSafetyTest,
       LazyOpenCustomSheetPageWiresScratchCallbacksAndSnapshotFields) {
  const auto root = MakeTempDir("yaze_gfx_safety_");
  temp_dirs_.push_back(root);
  const std::vector<uint8_t> raw_4bpp(2048, 0x11);
  {
    std::ofstream out(root / "owl_mask.bin", std::ios::binary);
    out.write(reinterpret_cast<const char*>(raw_4bpp.data()),
              static_cast<std::streamsize>(raw_4bpp.size()));
  }

  core::CustomGfxManifest manifest;
  manifest.code_root = root.string();
  core::CustomGfxAsset asset;
  asset.id = "owl_mask";
  asset.yaze_4bpp_bin = "owl_mask.bin";
  asset.bpp = 4;
  asset.pages.push_back(core::CustomGfxPage{0, "0", "primary", "Idle"});
  manifest.assets.push_back(asset);

  // Deliberately omit editor.Initialize() so scratch_view_ is constructed
  // lazily inside OpenCustomSheetPage via EnsureScratchView().
  GraphicsEditor editor;
  ASSERT_EQ(GraphicsEditorUnitTestPeer::ScratchView(editor), nullptr);
  const auto status = editor.OpenCustomSheetPage(manifest, asset, 0);
  ASSERT_TRUE(status.ok()) << status;

  auto* scratch = GraphicsEditorUnitTestPeer::ScratchView(editor);
  ASSERT_NE(scratch, nullptr);
  ASSERT_TRUE(editor.state().active_scratch_asset_id.has_value());

  editor.mutable_state().current_tool = PixelTool::kBrush;
  editor.mutable_state().current_color_index = 9;
  editor.mutable_state().selection.x = 8;
  editor.mutable_state().selection.y = 16;
  editor.mutable_state().selection.width = 16;
  editor.mutable_state().selection.height = 16;
  editor.mutable_state().selection.is_floating = true;

  EXPECT_TRUE(editor.HasPendingGraphicsChanges());
  const auto snapshot = editor.BuildContextSnapshot();
  EXPECT_TRUE(snapshot.has_pending_changes);
  EXPECT_NE(snapshot.pending_label.find("floating selection"),
            std::string::npos);

  auto find_meta = [&](const std::string& id) -> std::string {
    for (const auto& m : snapshot.metadata) {
      if (m.id == id)
        return m.value;
    }
    return "";
  };
  EXPECT_EQ(find_meta("gfx.current_color_index"), "9");
  EXPECT_FALSE(find_meta("gfx.current_tool").empty());
  EXPECT_NE(find_meta("gfx.selection").find("8,16 16x16 (floating)"),
            std::string::npos);
  EXPECT_FALSE(find_meta("gfx.active_scratch_asset_id").empty());
  EXPECT_EQ(find_meta("gfx.active_scratch_bpp"), "4");
  EXPECT_EQ(find_meta("gfx.custom_asset_id"), "owl_mask");
  EXPECT_EQ(find_meta("gfx.custom_page_index"), "0");
}

TEST_F(GraphicsEditorSafetyTest,
       GfxSubsetDropEnforces3bppBoundsOnRomAnd4bppIndicesOnScratch) {
  constexpr uint16_t kRomSheet = 0x21;
  constexpr size_t kSheetBytes = zelda3::GraphicsSheetStore::kSheetBytes;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto data = MakeGameDataWithSheets(&rom, 0x02);
  std::vector<uint8_t> rom_pixels(kSheetBytes, 2);
  ASSERT_TRUE(data->sheet_store.WriteSheet(kRomSheet, rom_pixels).ok());

  BackupArenaSheet(kRomSheet);
  gfx::Arena::Get().mutable_gfx_sheets()->at(kRomSheet).Create(128, 32, 8,
                                                               rom_pixels);
  gfx::Arena::Get().set_gfx_sheets_owner(data.get());

  const auto root = MakeTempDir("yaze_subset_drop_");
  temp_dirs_.push_back(root);
  const auto scratch_file = (root / "test_4bpp.bin").string();
  const auto library_file = (root / "library.json").string();
  std::vector<uint8_t> raw_4bpp(16 * 32, 0);
  // Seed tile 0 pixel (0,0)=5, (1,0)=9, (2,0)=15, and destination seed (8,0)=4.
  ASSERT_TRUE(util::WriteBinaryFile(scratch_file, raw_4bpp).ok());

  GraphicsEditorState state;
  AttachSheetStore(state, data.get());
  UndoManager undo;
  GraphicsScratchView scratch(&state, &undo, library_file);
  ASSERT_TRUE(scratch.OpenProjectSourcePage(scratch_file, 4, 0).ok());
  state.OpenScratchAssetInPixelEditor(scratch.selected_id());
  undo.Clear();

  auto* active_scratch = scratch.AssetById(scratch.selected_id());
  ASSERT_NE(active_scratch, nullptr);
  active_scratch->pixels[0] = 5;
  active_scratch->pixels[1] = 9;
  active_scratch->pixels[2] = 15;
  active_scratch->pixels[3] = 0;
  active_scratch->pixels[8] = 4;  // Must remain preserved when skip_zero=true
  active_scratch->pixels[11] = 3;

  PixelEditorPanel panel(&state, &rom, &undo);
  panel.SetScratchView(&scratch);

  state.selection.is_active = true;
  state.selection.x = 0;
  state.selection.y = 0;
  state.selection.width = 4;
  state.selection.height = 1;

  gui::GfxSubsetDragPayload drop4bpp;
  ASSERT_TRUE(GfxSubsetDropTestPeer::CaptureSelection(panel, -1, 4, &drop4bpp));
  EXPECT_EQ(drop4bpp.width, 4);
  EXPECT_EQ(drop4bpp.height, 1);
  EXPECT_EQ(drop4bpp.bpp, 4);
  EXPECT_EQ(drop4bpp.pixels[1], 9);
  EXPECT_EQ(drop4bpp.pixels[2], 15);

  const absl::Status ok_scratch =
      GfxSubsetDropTestPeer::ApplyDrop(panel, drop4bpp, 8, 0);
  ASSERT_TRUE(ok_scratch.ok()) << ok_scratch;
  EXPECT_EQ(active_scratch->pixels[8], 5);
  EXPECT_EQ(active_scratch->pixels[9], 9);
  EXPECT_EQ(active_scratch->pixels[10], 15);
  EXPECT_EQ(active_scratch->pixels[11], 3);  // skip_zero left existing index 3
  ASSERT_EQ(undo.UndoStackSize(), 1u);
  ASSERT_TRUE(undo.Undo().ok());
  EXPECT_EQ(active_scratch->pixels[8], 4);
  EXPECT_EQ(active_scratch->pixels[9], 0);
  EXPECT_EQ(active_scratch->pixels[10], 0);
  EXPECT_EQ(active_scratch->pixels[11], 3);
  undo.Clear();

  // Switch to a 3bpp ROM sheet: indices >= 8 must fail closed before mutating.
  state.active_scratch_asset_id.reset();
  state.current_sheet_id = kRomSheet;
  const auto before_rom =
      std::vector<uint8_t>(data->sheet_store.Sheet(kRomSheet).begin(),
                           data->sheet_store.Sheet(kRomSheet).end());
  const absl::Status reject_4bpp =
      GfxSubsetDropTestPeer::ApplyDrop(panel, drop4bpp, 0, 0);
  EXPECT_EQ(reject_4bpp.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(std::vector<uint8_t>(data->sheet_store.Sheet(kRomSheet).begin(),
                                 data->sheet_store.Sheet(kRomSheet).end()),
            before_rom);
  EXPECT_EQ(undo.UndoStackSize(), 0u);

  // Valid 3bpp subset (indices 0..7) writes to ROM sheet with single Undo step.
  gui::GfxSubsetDragPayload drop3bpp;
  drop3bpp.source_sheet_id = kRomSheet;
  drop3bpp.width = 2;
  drop3bpp.height = 1;
  drop3bpp.bpp = 3;
  drop3bpp.skip_zero = true;
  drop3bpp.pixels[0] = 0;
  drop3bpp.pixels[1] = 7;
  ASSERT_TRUE(GfxSubsetDropTestPeer::ApplyDrop(panel, drop3bpp, 4, 0).ok());
  EXPECT_EQ(data->sheet_store.Sheet(kRomSheet)[4], 2);
  EXPECT_EQ(data->sheet_store.Sheet(kRomSheet)[5], 7);
  EXPECT_TRUE(state.modified_sheets.contains(kRomSheet));
  ASSERT_EQ(undo.UndoStackSize(), 1u);
  ASSERT_TRUE(undo.Undo().ok());
  EXPECT_EQ(data->sheet_store.Sheet(kRomSheet)[5], 2);
}

TEST_F(GraphicsEditorSafetyTest,
       TransformPixelSelectionHandlesFlipsAndNonSquareRotations) {
  PixelSelection base;
  base.width = 16;
  base.height = 8;
  base.pixel_data.resize(16 * 8);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 16; ++x) {
      base.pixel_data[static_cast<size_t>(y) * 16 + x] =
          static_cast<uint8_t>(y * 16 + x);
    }
  }

  // Horizontal flip preserves 16x8 dimensions and mirrors columns.
  PixelSelection fh = base;
  TransformPixelSelection(fh, /*flip_h=*/true, /*flip_v=*/false, 0);
  EXPECT_EQ(fh.width, 16);
  EXPECT_EQ(fh.height, 8);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 16; ++x) {
      EXPECT_EQ(fh.pixel_data[static_cast<size_t>(y) * 16 + (15 - x)],
                base.pixel_data[static_cast<size_t>(y) * 16 + x]);
    }
  }

  // Vertical flip preserves 16x8 dimensions and mirrors rows.
  PixelSelection fv = base;
  TransformPixelSelection(fv, /*flip_h=*/false, /*flip_v=*/true, 0);
  EXPECT_EQ(fv.width, 16);
  EXPECT_EQ(fv.height, 8);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 16; ++x) {
      EXPECT_EQ(fv.pixel_data[static_cast<size_t>(7 - y) * 16 + x],
                base.pixel_data[static_cast<size_t>(y) * 16 + x]);
    }
  }

  // Non-square 90-degree CW rotation swaps 16x8 -> 8x16 and maps corners.
  PixelSelection rot = base;
  TransformPixelSelection(rot, false, false, 1);
  ASSERT_EQ(rot.width, 8);
  ASSERT_EQ(rot.height, 16);
  // Top-left (0,0)=0 -> top-right (7,0)
  EXPECT_EQ(rot.pixel_data[0 * 8 + 7], 0);
  // Top-right (15,0)=15 -> bottom-right (7,15)
  EXPECT_EQ(rot.pixel_data[15 * 8 + 7], 15);
  // Bottom-left (0,7)=112 -> top-left (0,0)
  EXPECT_EQ(rot.pixel_data[0 * 8 + 0], 7 * 16);
  // Bottom-right (15,7)=127 -> bottom-left (0,15)
  EXPECT_EQ(rot.pixel_data[15 * 8 + 0], 7 * 16 + 15);

  // 4 consecutive 90-degree CW rotations return the exact identity.
  TransformPixelSelection(rot, false, false, 1);
  EXPECT_EQ(rot.width, 16);
  EXPECT_EQ(rot.height, 8);
  TransformPixelSelection(rot, false, false, 1);
  EXPECT_EQ(rot.width, 8);
  EXPECT_EQ(rot.height, 16);
  TransformPixelSelection(rot, false, false, 1);
  EXPECT_EQ(rot.width, 16);
  EXPECT_EQ(rot.height, 8);
  EXPECT_EQ(rot.pixel_data, base.pixel_data);

  // Direct 4-step rotation is also an exact identity.
  PixelSelection rot4 = base;
  TransformPixelSelection(rot4, false, false, 4);
  EXPECT_EQ(rot4.width, 16);
  EXPECT_EQ(rot4.height, 8);
  EXPECT_EQ(rot4.pixel_data, base.pixel_data);
}

TEST_F(GraphicsEditorSafetyTest,
       RemapSubsetDropToTargetPaletteRemaps4bppAndRespectsStrictDefault) {
  // 1. Palette-guided 4bpp -> 3bpp color remapping.
  gfx::SnesPalette src_pal;
  for (int i = 0; i < 16; ++i) {
    src_pal.AddColor(gfx::SnesColor(0, 0, 0));
  }
  src_pal[8] = gfx::SnesColor(248, 0, 0);       // Red
  src_pal[9] = gfx::SnesColor(0, 248, 0);       // Green
  src_pal[12] = gfx::SnesColor(0, 0, 248);      // Blue
  src_pal[15] = gfx::SnesColor(248, 248, 248);  // White

  gfx::SnesPalette dst_pal;
  dst_pal.AddColor(gfx::SnesColor(0, 0, 0));        // 0: transparent
  dst_pal.AddColor(gfx::SnesColor(248, 248, 248));  // 1: White
  dst_pal.AddColor(gfx::SnesColor(64, 64, 64));     // 2: Dark gray
  dst_pal.AddColor(gfx::SnesColor(0, 16, 240));     // 3: Blue
  dst_pal.AddColor(gfx::SnesColor(8, 240, 8));      // 4: Green
  dst_pal.AddColor(gfx::SnesColor(240, 8, 8));      // 5: Red
  dst_pal.AddColor(gfx::SnesColor(240, 240, 0));    // 6: Yellow
  dst_pal.AddColor(gfx::SnesColor(0, 240, 240));    // 7: Cyan

  gui::GfxSubsetDragPayload drop;
  drop.width = 6;
  drop.height = 1;
  drop.bpp = 4;
  drop.pixels[0] = 0;
  drop.pixels[1] = 5;
  drop.pixels[2] = 8;
  drop.pixels[3] = 9;
  drop.pixels[4] = 12;
  drop.pixels[5] = 15;

  const int remapped_count =
      RemapSubsetDropToTargetPalette(drop, 8, src_pal, dst_pal);
  EXPECT_EQ(remapped_count, 4);
  EXPECT_EQ(drop.pixels[0], 0);
  EXPECT_EQ(drop.pixels[1], 5);
  EXPECT_EQ(drop.pixels[2], 5);
  EXPECT_EQ(drop.pixels[3], 4);
  EXPECT_EQ(drop.pixels[4], 3);
  EXPECT_EQ(drop.pixels[5], 1);

  // 2. Empty palette fallback uses deterministic 1 + (idx % (max - 1)).
  gui::GfxSubsetDragPayload fallback_drop;
  fallback_drop.width = 4;
  fallback_drop.height = 1;
  fallback_drop.bpp = 4;
  fallback_drop.pixels[0] = 0;
  fallback_drop.pixels[1] = 3;
  fallback_drop.pixels[2] = 8;
  fallback_drop.pixels[3] = 15;
  EXPECT_EQ(RemapSubsetDropToTargetPalette(fallback_drop, 8, gfx::SnesPalette{},
                                           gfx::SnesPalette{}),
            2);
  EXPECT_EQ(fallback_drop.pixels[0], 0);
  EXPECT_EQ(fallback_drop.pixels[1], 3);
  EXPECT_EQ(fallback_drop.pixels[2], 1 + (8 % 7));
  EXPECT_EQ(fallback_drop.pixels[3], 1 + (15 % 7));

  // 3. Strict default guard on PixelEditorPanel vs opt-in auto-remap.
  constexpr uint16_t kRomSheet = 0x22;
  constexpr size_t kSheetBytes = zelda3::GraphicsSheetStore::kSheetBytes;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto data = MakeGameDataWithSheets(&rom, 0x02);
  std::vector<uint8_t> rom_pixels(kSheetBytes, 2);
  ASSERT_TRUE(data->sheet_store.WriteSheet(kRomSheet, rom_pixels).ok());

  BackupArenaSheet(kRomSheet);
  auto& arena_bmp = gfx::Arena::Get().mutable_gfx_sheets()->at(kRomSheet);
  arena_bmp.Create(128, 32, 8, rom_pixels);
  arena_bmp.SetPalette(dst_pal);
  gfx::Arena::Get().set_gfx_sheets_owner(data.get());

  GraphicsEditorState state;
  AttachSheetStore(state, data.get());
  state.current_sheet_id = kRomSheet;
  UndoManager undo;
  PixelEditorPanel panel(&state, &rom, &undo);

  // Default must remain strict (false).
  EXPECT_FALSE(panel.auto_remap_out_of_depth());

  gui::GfxSubsetDragPayload strict_drop;
  strict_drop.source_sheet_id = -1;
  strict_drop.width = 3;
  strict_drop.height = 1;
  strict_drop.bpp = 4;
  strict_drop.skip_zero = true;
  strict_drop.pixels[0] = 0;
  strict_drop.pixels[1] = 6;
  strict_drop.pixels[2] = 15;

  const absl::Status strict_res =
      GfxSubsetDropTestPeer::ApplyDrop(panel, strict_drop, 0, 0);
  EXPECT_EQ(strict_res.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(data->sheet_store.Sheet(kRomSheet)[2], 2);
  EXPECT_EQ(undo.UndoStackSize(), 0u);

  // Opt-in auto-remap allows the 4bpp subset to stamp cleanly onto 3bpp.
  panel.set_auto_remap_out_of_depth(true);
  const absl::Status remapped_res =
      GfxSubsetDropTestPeer::ApplyDrop(panel, strict_drop, 0, 0);
  ASSERT_TRUE(remapped_res.ok()) << remapped_res;
  EXPECT_EQ(data->sheet_store.Sheet(kRomSheet)[0], 2);  // skip_zero preserved
  EXPECT_EQ(data->sheet_store.Sheet(kRomSheet)[1], 6);  // in-range preserved
  EXPECT_GE(data->sheet_store.Sheet(kRomSheet)[2], 1);
  EXPECT_LE(data->sheet_store.Sheet(kRomSheet)[2], 7);
  ASSERT_EQ(undo.UndoStackSize(), 1u);
  ASSERT_TRUE(undo.Undo().ok());
  EXPECT_EQ(data->sheet_store.Sheet(kRomSheet)[2], 2);
}

TEST_F(GraphicsEditorSafetyTest,
       PoppedOutCanvasesEyedropperAndSideBySideSubsetDropsStayIsolated) {
  constexpr uint16_t kMainSheet = 0x20;
  constexpr uint16_t kPopA = 0x21;
  constexpr uint16_t kPopB = 0x22;
  constexpr size_t kSheetBytes = zelda3::GraphicsSheetStore::kSheetBytes;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto data = MakeGameDataWithSheets(&rom, 0x01);

  gfx::SnesPalette pal;
  for (int i = 0; i < 8; ++i) {
    pal.AddColor(gfx::SnesColor(static_cast<uint16_t>(i * 0x0842)));
  }

  std::vector<uint8_t> main_pixels(kSheetBytes, 1);
  std::vector<uint8_t> pop_a_pixels(kSheetBytes, 2);
  pop_a_pixels[2 * 128 + 2] = 6;  // Sample target for Eyedropper
  std::vector<uint8_t> pop_b_pixels(kSheetBytes, 3);
  ASSERT_TRUE(data->sheet_store.WriteSheet(kMainSheet, main_pixels).ok());
  ASSERT_TRUE(data->sheet_store.WriteSheet(kPopA, pop_a_pixels).ok());
  ASSERT_TRUE(data->sheet_store.WriteSheet(kPopB, pop_b_pixels).ok());

  for (uint16_t id : {kMainSheet, kPopA, kPopB}) {
    BackupArenaSheet(id);
    auto& bmp = gfx::Arena::Get().mutable_gfx_sheets()->at(id);
    bmp.Create(128, 32, 8,
               std::vector<uint8_t>(data->sheet_store.Sheet(id).begin(),
                                    data->sheet_store.Sheet(id).end()));
    bmp.SetPalette(pal);
  }
  gfx::Arena::Get().set_gfx_sheets_owner(data.get());

  GraphicsEditorState state;
  AttachSheetStore(state, data.get());
  state.open_sheets = {kMainSheet, kPopA, kPopB};
  state.current_color_index = 4;

  UndoManager undo;
  PixelEditorPanel panel(&state, &rom, &undo);

  state.current_sheet_id = kPopA;
  panel.PopOutActiveCanvas();
  state.current_sheet_id = kPopB;
  panel.PopOutActiveCanvas();
  state.current_sheet_id = kMainSheet;

  gui::GfxSubsetDragPayload drag_payload;
  drag_payload.source_sheet_id = kPopA;
  drag_payload.width = 2;
  drag_payload.height = 1;
  drag_payload.bpp = 3;
  drag_payload.skip_zero = true;
  drag_payload.pixels[0] = 5;
  drag_payload.pixels[1] = 7;
  bool emit_drag_source = false;
  ImVec2 drag_btn_center(0.0f, 0.0f);

  constexpr ImGuiWindowFlags kHostFlags = ImGuiWindowFlags_NoSavedSettings |
                                          ImGuiWindowFlags_NoMove |
                                          ImGuiWindowFlags_NoResize;
  auto draw_frame = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(32, 420), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(500, 350), ImGuiCond_Always);
    ImGui::Begin("PixelHost", nullptr, kHostFlags);
    EXPECT_TRUE(panel.Update().ok());
    ImGui::End();

    if (emit_drag_source) {
      ImGui::SetNextWindowPos(ImVec2(568, 420), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(240, 120), ImGuiCond_Always);
      ImGui::Begin("DragSourceHost", nullptr, kHostFlags);
      ImGui::Button("SubsetDragSource", ImVec2(120, 32));
      drag_btn_center = ImVec2(
          (ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
          (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
      if (gui::BeginGfxSubsetDragSource(drag_payload,
                                        ImGuiDragDropFlags_SourceAllowNullID)) {
        ImGui::EndDragDropSource();
      }
      ImGui::End();
    }
    ImGui::Render();
  };

  // Render initial frames so side-by-side popouts establish geometry.
  draw_frame();
  draw_frame();
  EXPECT_EQ(state.current_sheet_id, kMainSheet);
  EXPECT_EQ(state.current_color_index, 4);

  const ImVec2 zero_a =
      GfxSubsetDropTestPeer::PopoutCanvasZeroPoint(panel, "sheet_21");
  const float zoom_a =
      GfxSubsetDropTestPeer::PopoutCanvasZoom(panel, "sheet_21");
  const ImVec2 zero_b =
      GfxSubsetDropTestPeer::PopoutCanvasZeroPoint(panel, "sheet_22");
  const float zoom_b =
      GfxSubsetDropTestPeer::PopoutCanvasZoom(panel, "sheet_22");

  // Right-click Eyedropper on popped-out sheet A at (2, 2) -> color 6.
  auto& io = ImGui::GetIO();
  io.AddMousePosEvent(zero_a.x + 2.5f * zoom_a, zero_a.y + 2.5f * zoom_a);
  draw_frame();
  io.AddMouseButtonEvent(1, true);
  draw_frame();
  io.AddMouseButtonEvent(1, false);
  draw_frame();
  EXPECT_EQ(state.current_color_index, 6);
  EXPECT_EQ(state.current_sheet_id, kMainSheet);

  // Move pointer away and verify neither color index nor sheet ID clobbers.
  io.AddMousePosEvent(10.0f, 10.0f);
  draw_frame();
  EXPECT_EQ(state.current_color_index, 6);
  EXPECT_EQ(state.current_sheet_id, kMainSheet);

  // Drag a YAZE_GFX_SUBSET payload onto popped-out sheet B at (8, 8).
  emit_drag_source = true;
  draw_frame();
  io.AddMousePosEvent(drag_btn_center.x, drag_btn_center.y);
  draw_frame();
  io.AddMouseButtonEvent(0, true);
  draw_frame();
  io.AddMousePosEvent(drag_btn_center.x + 16.0f, drag_btn_center.y);
  draw_frame();
  const ImVec2 drop_b(zero_b.x + 8.5f * zoom_b, zero_b.y + 8.5f * zoom_b);
  io.AddMousePosEvent(drop_b.x, drop_b.y);
  draw_frame();
  draw_frame();
  io.AddMouseButtonEvent(0, false);
  draw_frame();

  EXPECT_EQ(data->sheet_store.Sheet(kPopB)[8 * 128 + 8], 5);
  EXPECT_EQ(data->sheet_store.Sheet(kPopB)[8 * 128 + 9], 7);
  EXPECT_EQ(data->sheet_store.Sheet(kPopA)[8 * 128 + 8], 2);
  EXPECT_EQ(data->sheet_store.Sheet(kMainSheet)[8 * 128 + 8], 1);
  EXPECT_EQ(state.current_sheet_id, kMainSheet);
  EXPECT_EQ(state.current_color_index, 6);
  ASSERT_EQ(undo.UndoStackSize(), 1u);
}

TEST(LinkSpriteStudioTest,
     DiscoversAllCategoriesAndRoundTripsZsprImportExport) {
  namespace fs = std::filesystem;
  const fs::path temp_root =
      fs::temp_directory_path() / "yaze_link_studio_roundtrip_test";
  std::error_code ec;
  fs::remove_all(temp_root, ec);
  fs::create_directories(temp_root / "Data/graphics/custom", ec);
  fs::create_directories(temp_root / "zspr_lib", ec);

  auto write_bin = [&](const std::string& rel, size_t bytes, uint8_t fill) {
    std::ofstream out(temp_root / rel, std::ios::binary | std::ios::trunc);
    std::vector<uint8_t> buf(bytes, fill);
    out.write(reinterpret_cast<const char*>(buf.data()),
              static_cast<std::streamsize>(buf.size()));
  };
  write_bin("Data/graphics/custom/mask_a.bin", 2048, 0x11);
  write_bin("Data/graphics/custom/wardrobe_b.bin",
            gfx::ZsprLoader::kExpectedSpriteDataSize, 0x22);
  write_bin("Data/graphics/custom/player_c.bin",
            gfx::ZsprLoader::kExpectedSpriteDataSize, 0x33);
  write_bin("Data/graphics/custom/layout14_d.bin",
            gfx::ZsprLoader::kExpectedSpriteDataSize, 0x44);
  write_bin("Data/graphics/custom/nonform_e.bin", 2048, 0x55);

  // Seed empty .pal files for wardrobe companion palettes.
  ASSERT_TRUE(core::WriteBgr555PalFile(
                  temp_root / "Data/graphics/custom/wardrobe_green.pal",
                  std::vector<uint16_t>(16, 0x001F))
                  .ok());
  ASSERT_TRUE(core::WriteBgr555PalFile(
                  temp_root / "Data/graphics/custom/wardrobe_blue.pal",
                  std::vector<uint16_t>(16, 0x03E0))
                  .ok());
  ASSERT_TRUE(core::WriteBgr555PalFile(
                  temp_root / "Data/graphics/custom/wardrobe_red.pal",
                  std::vector<uint16_t>(16, 0x7C00))
                  .ok());
  ASSERT_TRUE(core::WriteBgr555PalFile(
                  temp_root / "Data/graphics/custom/wardrobe_bunny.pal",
                  std::vector<uint16_t>(16, 0x7FFF))
                  .ok());

  const std::string manifest_json = R"json({
    "schema_version": 2,
    "assets": [
      {
        "id": "mask_a",
        "label": "Mask A",
        "category": "masks",
        "bpp": 4,
        "yaze_4bpp_bin": "Data/graphics/custom/mask_a.bin",
        "tile_layout": {"pages": [{"offset": 0, "hex": "00", "label": "P0"}]}
      },
      {
        "id": "wardrobe_b",
        "label": "Wardrobe B",
        "category": "wardrobe",
        "bpp": 4,
        "yaze_4bpp_bin": "Data/graphics/custom/wardrobe_b.bin",
        "yaze_pal": "Data/graphics/custom/wardrobe_green.pal",
        "companion_pals": {
          "blue": "Data/graphics/custom/wardrobe_blue.pal",
          "red": "Data/graphics/custom/wardrobe_red.pal",
          "bunny": "Data/graphics/custom/wardrobe_bunny.pal"
        },
        "guardrails": {"max_bytes": 28672},
        "tile_layout": {"sheet_width": 128, "sheet_height": 448, "pages": []}
      },
      {
        "id": "player_c",
        "label": "Player C",
        "category": "player",
        "bpp": 4,
        "yaze_4bpp_bin": "Data/graphics/custom/player_c.bin",
        "guardrails": {"max_bytes": 28672},
        "tile_layout": {"sheet_width": 128, "sheet_height": 448, "pages": []}
      },
      {
        "id": "layout14_d",
        "label": "14-Page Sheet",
        "category": "dungeon",
        "bpp": 4,
        "yaze_4bpp_bin": "Data/graphics/custom/layout14_d.bin",
        "guardrails": {"max_bytes": 28672},
        "tile_layout": {"sheet_width": 128, "sheet_height": 448, "pages": []}
      },
      {
        "id": "nonform_e",
        "label": "Dungeon Block",
        "category": "dungeon",
        "bpp": 4,
        "yaze_4bpp_bin": "Data/graphics/custom/nonform_e.bin",
        "tile_layout": {"pages": [{"offset": 0, "hex": "00", "label": "P0"}]}
      }
    ]
  })json";
  {
    std::ofstream mf(temp_root / core::CustomGfxManifest::kDefaultRelativePath);
    mf << manifest_json;
  }

  project::YazeProject proj;
  proj.filepath = (temp_root / "project.yaze").string();
  proj.code_folder = temp_root.string();
  proj.name = "Link Studio Test";
  ASSERT_TRUE(proj.Save().ok());

  GraphicsEditorState state;
  Rom rom;
  LinkSpritePanel panel(&state, &rom);
  panel.SetProjectGetter([&]() { return &proj; });
  GraphicsEditorUnitTestPeer::RefreshCustomForms(panel);

  EXPECT_EQ(panel.custom_form_count(), 4u);
  EXPECT_EQ(panel.selected_form().id, "rom_link");
  EXPECT_EQ(panel.selected_form().label, "ROM Link");
  EXPECT_EQ(panel.selected_form().category, "rom_link");
  EXPECT_TRUE(panel.SelectForm(1).ok());
  EXPECT_EQ(panel.selected_form_index(), 1);
  EXPECT_EQ(panel.selected_form().id, "mask_a");
  EXPECT_EQ(panel.selected_form().label, "Mask A");
  EXPECT_EQ(panel.selected_form().category, "masks");
  EXPECT_FALSE(panel.sheets_loaded());
  EXPECT_TRUE(absl::IsOutOfRange(panel.SelectForm(5)));
  EXPECT_EQ(panel.selected_form_index(), 1);
  EXPECT_TRUE(panel.SelectForm(1).ok());
  EXPECT_EQ(panel.selected_form_index(), 1);
  panel.set_form_category_filter(LinkSpritePanel::FormCategoryFilter::kAll);
  EXPECT_EQ(panel.VisibleCustomFormIndices().size(), 4u);
  panel.set_form_category_filter(LinkSpritePanel::FormCategoryFilter::kMasks);
  EXPECT_EQ(panel.VisibleCustomFormIndices().size(), 1u);
  panel.set_form_category_filter(
      LinkSpritePanel::FormCategoryFilter::kWardrobe);
  EXPECT_EQ(panel.VisibleCustomFormIndices().size(), 1u);
  panel.set_form_category_filter(LinkSpritePanel::FormCategoryFilter::kPlayer);
  EXPECT_EQ(panel.VisibleCustomFormIndices().size(), 1u);

  gfx::ZsprData zspr;
  zspr.metadata.display_name = "Studio Hero";
  zspr.metadata.author = "Unit Test";
  zspr.metadata.sprite_type = gfx::ZsprLoader::kLinkSpriteType;
  zspr.sprite_data.resize(gfx::ZsprLoader::kExpectedSpriteDataSize);
  for (size_t i = 0; i < zspr.sprite_data.size(); ++i) {
    zspr.sprite_data[i] = static_cast<uint8_t>((i * 19u + 5u) & 0xFFu);
  }
  zspr.palette_data.resize(gfx::ZsprLoader::kExpectedPaletteDataSize, 0);
  // Seed Blue Mail (row 1, byte offset 30) color 1 = 0x2468.
  zspr.palette_data[30] = 0x68;
  zspr.palette_data[31] = 0x24;
  zspr.glove_colors = {0x52F6u, 0x0376u};

  const fs::path zspr_path = temp_root / "zspr_lib" / "hero.zspr";
  ASSERT_TRUE(gfx::ZsprLoader::SaveToFile(zspr_path.string(), zspr).ok());

  panel.ScanZsprLibrary((temp_root / "zspr_lib").string());
  ASSERT_EQ(panel.zspr_entries().size(), 1u);
  EXPECT_TRUE(panel.zspr_entries()[0].valid);
  EXPECT_EQ(panel.zspr_entries()[0].display_name, "Studio Hero");

  ASSERT_TRUE(panel.SelectZsprPreviewFile(panel.zspr_entries()[0].path).ok());
  ASSERT_TRUE(panel.preview_zspr().has_value());
  EXPECT_EQ(panel.preview_zspr()->sprite_data, zspr.sprite_data);

  const auto* manifest = GraphicsEditorUnitTestPeer::CustomManifest(panel);
  ASSERT_NE(manifest, nullptr);
  ASSERT_GE(manifest->assets.size(), 2u);
  ASSERT_TRUE(panel
                  .ImportZsprIntoCustomForm(zspr, manifest->assets[1],
                                            /*mail_row=*/1,
                                            /*update_palette=*/true)
                  .ok());

  // Form index 2 corresponds to wardrobe_b (1-based after 0 = ROM Link).
  GraphicsEditorUnitTestPeer::SelectFormIndex(panel, 2);
  gfx::ZsprMetadata export_meta;
  export_meta.display_name = "Exported Wardrobe";
  export_meta.author = "Studio";
  const fs::path exported_path = temp_root / "exported_wardrobe.zspr";
  ASSERT_TRUE(
      panel.ExportActiveFormToZsprFile(exported_path.string(), export_meta)
          .ok());

  auto reloaded = gfx::ZsprLoader::LoadFromFile(exported_path.string());
  fs::remove_all(temp_root, ec);

  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  EXPECT_EQ(reloaded->metadata.display_name, "Exported Wardrobe");
  EXPECT_EQ(reloaded->sprite_data, zspr.sprite_data);
  EXPECT_EQ(reloaded->palette_data[0], 0x68);
  EXPECT_EQ(reloaded->palette_data[1], 0x24);
  // Blue companion palette (row 1 = byte offset 30) reads wardrobe_blue.pal (0x03E0).
  EXPECT_EQ(reloaded->palette_data[30], 0xE0);
  EXPECT_EQ(reloaded->palette_data[31], 0x03);
}

TEST(LinkSpriteStudioTest,
     PlaybackShortcutsRequireFocusNoTextInputNoPopupAndNoModifiers) {
  EXPECT_TRUE(LinkSpritePanel::CanHandlePlaybackShortcuts(
      /*window_focused=*/true, /*want_text_input=*/false,
      /*any_popup_open=*/false, /*has_modifier=*/false));
  EXPECT_FALSE(LinkSpritePanel::CanHandlePlaybackShortcuts(
      /*window_focused=*/false, /*want_text_input=*/false,
      /*any_popup_open=*/false, /*has_modifier=*/false));
  EXPECT_FALSE(LinkSpritePanel::CanHandlePlaybackShortcuts(
      /*window_focused=*/true, /*want_text_input=*/true,
      /*any_popup_open=*/false, /*has_modifier=*/false));
  EXPECT_FALSE(LinkSpritePanel::CanHandlePlaybackShortcuts(
      /*window_focused=*/true, /*want_text_input=*/false,
      /*any_popup_open=*/true, /*has_modifier=*/false));
  EXPECT_FALSE(LinkSpritePanel::CanHandlePlaybackShortcuts(
      /*window_focused=*/true, /*want_text_input=*/false,
      /*any_popup_open=*/false, /*has_modifier=*/true));
}

TEST(LinkSpriteStudioTest, PlaybackStepWrapsAndAdvancesByFrameRate) {
  GraphicsEditorState state;
  Rom rom;
  LinkSpritePanel panel(&state, &rom);
  GraphicsEditorUnitTestPeer::SeedDummyLinkSheets(panel, 14);

  EXPECT_EQ(panel.selected_sheet(), 0);
  EXPECT_FALSE(panel.is_playing());

  // Stepping backwards from sheet 0 wraps to sheet 13; forwards wraps to 0.
  panel.StepSheet(-1);
  EXPECT_EQ(panel.selected_sheet(), 13);
  panel.StepSheet(1);
  EXPECT_EQ(panel.selected_sheet(), 0);

  // Playback at 4 fps advances 1 sheet per 0.25s.
  panel.set_playback_fps(4.0f);
  panel.TogglePlayback();
  EXPECT_TRUE(panel.is_playing());
  panel.AdvancePlayback(0.25f);
  EXPECT_EQ(panel.selected_sheet(), 1);
  panel.AdvancePlayback(0.25f);
  EXPECT_EQ(panel.selected_sheet(), 2);

  // Manual stepping pauses active playback.
  panel.StepSheet(1);
  EXPECT_FALSE(panel.is_playing());
  EXPECT_EQ(panel.selected_sheet(), 3);
}

TEST(LinkSpriteStudioTest, ResetToPreImportRequiresTwoStepConfirmation) {
  constexpr uint32_t kLinkGfxBase = gfx::ZsprLoader::kLinkGfxBaseUS;
  constexpr uint32_t kLinkPalBase = gfx::ZsprLoader::kLinkPaletteBaseUS;
  constexpr uint32_t kLinkGloveBase = gfx::ZsprLoader::kLinkGloveColorsOffsetUS;

  Rom rom;
  std::vector<uint8_t> rom_bytes(0x100000, 0x00);
  rom_bytes[kLinkGfxBase] = 0x5A;
  rom_bytes[kLinkPalBase] = 0x33;
  rom_bytes[kLinkGloveBase] = 0x12;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  GraphicsEditorState state;
  LinkSpritePanel panel(&state, &rom);

  // Requesting confirmation with no backup is a no-op.
  panel.RequestResetConfirmation();
  EXPECT_FALSE(panel.is_reset_confirmation_pending());

  gfx::ZsprData zspr;
  zspr.metadata.display_name = "ConfirmHero";
  zspr.metadata.sprite_type = gfx::ZsprLoader::kLinkSpriteType;
  zspr.sprite_data.assign(gfx::ZsprLoader::kExpectedSpriteDataSize, 0xAB);
  zspr.palette_data.assign(gfx::ZsprLoader::kExpectedPaletteDataSize, 0xCD);
  zspr.glove_colors = {0x1111, 0x2222};
  GraphicsEditorUnitTestPeer::ApplyZsprToPanel(panel, zspr);

  ASSERT_TRUE(panel.has_pre_import_backup());
  ASSERT_EQ(rom.vector()[kLinkGfxBase], 0xAB);

  // Step 1: arming confirmation must NOT mutate ROM bytes yet.
  panel.RequestResetConfirmation();
  EXPECT_TRUE(panel.is_reset_confirmation_pending());
  EXPECT_EQ(rom.vector()[kLinkGfxBase], 0xAB);

  // Cancelling disarms without modifying ROM bytes.
  panel.CancelResetConfirmation();
  EXPECT_FALSE(panel.is_reset_confirmation_pending());
  EXPECT_EQ(rom.vector()[kLinkGfxBase], 0xAB);

  // Confirming while disarmed is a no-op.
  panel.ConfirmResetToPreImport();
  EXPECT_EQ(rom.vector()[kLinkGfxBase], 0xAB);

  // Step 2: arm then confirm restores exact pre-import bytes.
  panel.RequestResetConfirmation();
  panel.ConfirmResetToPreImport();
  EXPECT_FALSE(panel.is_reset_confirmation_pending());
  EXPECT_FALSE(panel.has_pre_import_backup());
  EXPECT_FALSE(panel.HasUnsavedChanges());
  EXPECT_EQ(rom.vector()[kLinkGfxBase], 0x5A);
  EXPECT_EQ(rom.vector()[kLinkPalBase], 0x33);
  EXPECT_EQ(rom.vector()[kLinkGloveBase], 0x12);
}

TEST(LinkSpriteStudioTest, EmptyFileDialogPathsReturnCleanlyWithoutMutation) {
  GraphicsEditorState state;
  Rom rom;
  LinkSpritePanel panel(&state, &rom);

  panel.ScanZsprLibrary("");
  EXPECT_TRUE(panel.zspr_entries().empty());
  EXPECT_FALSE(panel.action_status_is_error());

  EXPECT_TRUE(absl::IsCancelled(panel.SelectZsprPreviewFile("")));
  EXPECT_FALSE(panel.preview_zspr().has_value());

  gfx::ZsprMetadata meta;
  EXPECT_TRUE(absl::IsCancelled(panel.ExportActiveFormToZsprFile("", meta)));
}

TEST_F(GraphicsEditorSafetyTest,
       PrototypeImportPanelsRenderDisabledGuardsWhenPathsEmpty) {
  GraphicsEditor editor;
  ImGui::NewFrame();
  ASSERT_TRUE(ImGui::Begin("PrototypeImportHost"));
  EXPECT_TRUE(GraphicsEditorUnitTestPeer::DrawCgxImport(editor).ok());
  EXPECT_TRUE(GraphicsEditorUnitTestPeer::DrawScrImport(editor).ok());
  EXPECT_TRUE(GraphicsEditorUnitTestPeer::DrawPaletteControls(editor).ok());
  EXPECT_TRUE(GraphicsEditorUnitTestPeer::DrawObjImport(editor).ok());
  EXPECT_TRUE(GraphicsEditorUnitTestPeer::DrawTilemapImport(editor).ok());
  EXPECT_TRUE(GraphicsEditorUnitTestPeer::DrawFileImport(editor).ok());
  ImGui::End();
  ImGui::EndFrame();
}

}  // namespace
}  // namespace yaze::editor
