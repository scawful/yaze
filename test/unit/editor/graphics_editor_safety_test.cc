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
#include "core/project.h"
#include "imgui.h"
#include "imgui_internal.h"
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
  zspr.metadata.sprite_type = 0;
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

}  // namespace
}  // namespace yaze::editor
