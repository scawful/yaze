#include "app/editor/sprite/sprite_editor.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "absl/status/status.h"
#include "app/editor/sprite/sprite_directory_view.h"
#include "app/editor/sprite/sprite_drawer.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/automation/widget_id_registry.h"
#include "core/project.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/sprite/sprite_directory.h"

namespace yaze::editor {

class SpriteEditorUnitTestPeer {
 public:
  static void DrawBehaviorPanel(SpriteEditor& e) {
    e.DrawSpriteBehaviorPanel();
  }
  static void DrawAssetBindings(SpriteEditor& e) {
    e.DrawSpriteAssetBindings();
  }
  static void DrawUserRoutinesPanel(SpriteEditor& e) {
    e.DrawUserRoutinesPanel();
  }
  static void DrawSpriteCatalog(SpriteEditor& e) { e.DrawSpriteCatalog(); }
  static void SelectVanilla(SpriteEditor& e, int id) {
    e.SelectVanillaSprite(id);
  }
  static void SelectTileFromPicker(SpriteEditor& e, int tile_id, bool custom) {
    e.SelectSheetTileFromPicker(tile_id, custom);
  }
  static void CreateCustomSprite(SpriteEditor& e) { e.CreateNewZSprite(); }
  static std::vector<zsprite::ZSprite>& MutableCustomSprites(SpriteEditor& e) {
    return e.custom_sprites_;
  }
  static std::vector<project::SpriteAssetBinding>& CustomBindings(
      SpriteEditor& e) {
    return e.custom_sprite_bindings_;
  }
  static void SetCurrentCustomIndex(SpriteEditor& e, int idx) {
    e.current_custom_sprite_index_ = idx;
  }
  static int CurrentCustomIndex(const SpriteEditor& e) {
    return e.current_custom_sprite_index_;
  }
  static void SetSelectedCustomTileIndex(SpriteEditor& e, int idx) {
    e.selected_tile_index_ = idx;
  }
  static int SelectedRoutineIndex(const SpriteEditor& e) {
    return e.selected_routine_index_;
  }
  static void SetSelectedRoutineIndex(SpriteEditor& e, int idx) {
    e.selected_routine_index_ = idx;
  }
  static void SaveZsmFile(SpriteEditor& e, const std::string& path) {
    e.SaveZsmFile(path);
  }
  static void SetRawStatus(SpriteEditor& e, absl::Status status) {
    e.status_ = std::move(status);
  }
  static const absl::Status& Status(const SpriteEditor& e) { return e.status_; }
  static void SetAssetBindingStatus(SpriteEditor& e, absl::Status status) {
    e.asset_binding_status_ = std::move(status);
  }
  static const absl::Status& AssetBindingStatus(const SpriteEditor& e) {
    return e.asset_binding_status_;
  }
  static void SetVanillaSheet(SpriteEditor& e, int slot, uint8_t sheet_id) {
    e.vanilla_sheets_[slot] = sheet_id;
  }
  static void SetCustomSheet(SpriteEditor& e, int slot, uint8_t sheet_id) {
    e.current_sheets_[slot] = sheet_id;
  }
  static void RefreshPreview(SpriteEditor& e, bool custom, bool force) {
    e.RefreshSpritePreviewGraphics(custom, force);
  }
  static const gui::Canvas& VanillaCanvas(const SpriteEditor& e) {
    return e.vanilla_sprite_canvas_;
  }
  static const gui::Canvas& CustomCanvas(const SpriteEditor& e) {
    return e.sprite_canvas_;
  }
  static const gui::Canvas& VanillaSheetCanvas(const SpriteEditor& e) {
    return e.vanilla_sheet_canvas_;
  }
  static const gui::Canvas& CustomSheetCanvas(const SpriteEditor& e) {
    return e.graphics_sheet_canvas_;
  }
  static const std::vector<uint8_t>& VanillaBuffer(const SpriteEditor& e) {
    return e.vanilla_gfx_buffer_;
  }
  static const std::vector<uint8_t>& CustomBuffer(const SpriteEditor& e) {
    return e.sprite_gfx_buffer_;
  }
  static const gfx::PaletteGroup& VanillaPalettes(const SpriteEditor& e) {
    return e.vanilla_palettes_;
  }
  static const gfx::PaletteGroup& CustomPalettes(const SpriteEditor& e) {
    return e.sprite_palettes_;
  }
  static void BeginUndo(SpriteEditor& e) { e.BeginUndoTransaction(); }
  static void CommitUndo(SpriteEditor& e) { e.CommitUndoTransaction(); }
  static size_t UndoCount(const SpriteEditor& e) {
    return e.undo_manager_.UndoStackSize();
  }
  static void SeedUsageCaches(SpriteEditor& e) {
    e.usage_areas_.emplace();
    e.usage_rooms_.emplace();
    e.usage_rom_ = e.rom_;
    e.actor_review();
  }
  static bool HasUsageCaches(const SpriteEditor& e) {
    return e.usage_areas_.has_value() || e.usage_rooms_.has_value() ||
           e.usage_rom_ != nullptr;
  }
  static bool HasActorReview(const SpriteEditor& e) {
    return e.actor_review_ != nullptr;
  }
  static SpriteDirectoryView& DirectoryView(SpriteEditor& e) {
    return e.sprite_directory_;
  }
  static void MarkCustomDirty(SpriteEditor& e, int idx) {
    e.dirty_sprite_indices_.insert(idx);
    e.zsm_dirty_ = true;
  }
  static void SetShortcutFocus(SpriteEditor& e, SpriteEditor::SpriteMode mode) {
    if (mode == SpriteEditor::SpriteMode::kVanilla) {
      e.vanilla_shortcut_focus_ = true;
    } else {
      e.custom_shortcut_focus_ = true;
    }
  }
  static void HandleShortcuts(SpriteEditor& e) { e.HandleEditorShortcuts(); }
  static int CurrentFrame(const SpriteEditor& e) { return e.current_frame_; }
  static void SetCurrentFrame(SpriteEditor& e, int frame) {
    e.current_frame_ = frame;
  }
  static bool AnimationPlaying(const SpriteEditor& e) {
    return e.animation_playing_;
  }
  static int CurrentVanillaSpriteId(const SpriteEditor& e) {
    return e.current_sprite_id_;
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

class SpriteEditorSafetyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    gfx::Arena::Get().ClearTextureQueue();
    gui::WidgetIdRegistry::Instance().Clear();
    prev_imgui_ = ImGui::GetCurrentContext();
    imgui_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui_);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1400, 900);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }

  void TearDown() override {
    gfx::Arena::Get().ClearTextureQueue();
    gui::WidgetIdRegistry::Instance().Clear();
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

  std::unique_ptr<zelda3::GameData> MakeGameData(Rom* rom) {
    auto data = std::make_unique<zelda3::GameData>();
    data->set_rom(rom);
    data->graphics_buffer.assign(223 * 4096, 0);
    for (size_t sheet = 0; sheet < 223; ++sheet) {
      std::fill_n(data->graphics_buffer.begin() + sheet * 4096, 4096,
                  static_cast<uint8_t>((sheet % 15) + 1));
    }
    data->sheet_store.MarkAllSheetsChanged();
    for (int row = 0; row < 4; ++row) {
      gfx::SnesPalette pal;
      for (int c = 0; c < 16; ++c) {
        pal.AddColor(gfx::SnesColor(
            static_cast<uint16_t>((row + 1) * 0x0400 + c * 0x0021)));
      }
      data->palette_groups.global_sprites.AddPalette(pal);
    }
    for (int row = 0; row < 4; ++row) {
      gfx::SnesPalette pal;
      for (int c = 0; c < 16; ++c) {
        pal.AddColor(gfx::SnesColor(
            static_cast<uint16_t>(0x3000 + row * 0x0100 + c * 0x0010)));
      }
      data->palette_groups.sprites_aux1.AddPalette(pal);
    }
    registered_game_data_.push_back(data.get());
    return data;
  }

  ImGuiContext* prev_imgui_ = nullptr;
  ImGuiContext* imgui_ = nullptr;
  std::vector<zelda3::GameData*> registered_game_data_;
  std::vector<std::filesystem::path> temp_dirs_;
};

TEST_F(SpriteEditorSafetyTest, DrawTile16x16WrapsRowColAndPreservesBank) {
  EXPECT_EQ(SpriteDrawer::ResolveTile16x16Subtiles(0x012),
            (std::array<uint16_t, 4>{0x012, 0x013, 0x022, 0x023}));
  // Column wrap at col == 0xF (stays on same row in bank 0)
  EXPECT_EQ(SpriteDrawer::ResolveTile16x16Subtiles(0x00F),
            (std::array<uint16_t, 4>{0x00F, 0x000, 0x01F, 0x010}));
  // Column wrap in bank 1
  EXPECT_EQ(SpriteDrawer::ResolveTile16x16Subtiles(0x12F),
            (std::array<uint16_t, 4>{0x12F, 0x120, 0x13F, 0x130}));
  // Row wrap at row == 0xF (wraps to row 0 in same bank, never bank+1)
  EXPECT_EQ(SpriteDrawer::ResolveTile16x16Subtiles(0x0F5),
            (std::array<uint16_t, 4>{0x0F5, 0x0F6, 0x005, 0x006}));
  EXPECT_EQ(SpriteDrawer::ResolveTile16x16Subtiles(0x1F5),
            (std::array<uint16_t, 4>{0x1F5, 0x1F6, 0x105, 0x106}));
  // Simultaneous row + col corner wrap inside bank 1 ($1FF)
  EXPECT_EQ(SpriteDrawer::ResolveTile16x16Subtiles(0x1FF),
            (std::array<uint16_t, 4>{0x1FF, 0x1F0, 0x10F, 0x100}));

  // Render pixel verification for tile $1FF (256..511 range) into a 32x32 bitmap
  std::vector<uint8_t> buffer(
      512 * 64, 0);  // 512 tiles * 64 bytes/tile (linear 128px row)
  buffer.assign(0x8000, 0);
  auto fill_tile = [&](uint16_t tile_id, uint8_t color) {
    const int row = tile_id / 16;
    const int col = tile_id % 16;
    const size_t base = static_cast<size_t>(row) * 1024 + col * 8;
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) {
        buffer[base + y * 128 + x] = color;
      }
    }
  };
  fill_tile(0x1FF, 1);  // TL
  fill_tile(0x1F0, 2);  // TR
  fill_tile(0x10F, 3);  // BL
  fill_tile(0x100, 4);  // BR

  gfx::PaletteGroup palettes;
  gfx::SnesPalette pal;
  for (int i = 0; i < 16; ++i) {
    pal.AddColor(gfx::SnesColor(static_cast<uint16_t>(i * 0x0421)));
  }
  palettes.AddPalette(pal);

  SpriteDrawer drawer;
  drawer.SetGraphicsBuffer(buffer.data(), buffer.size());
  drawer.SetPalettes(&palettes);

  gfx::Bitmap bmp;
  bmp.Create(32, 32, 8, std::vector<uint8_t>(32 * 32, 0));
  ASSERT_TRUE(bmp.is_active());
  drawer.DrawTile16x16(bmp, 0x1FF, 0, 0, false, false, 0);
  EXPECT_EQ(bmp.data()[0 * 32 + 0], 1);
  EXPECT_EQ(bmp.data()[0 * 32 + 8], 2);
  EXPECT_EQ(bmp.data()[8 * 32 + 0], 3);
  EXPECT_EQ(bmp.data()[8 * 32 + 8], 4);
}

TEST_F(SpriteEditorSafetyTest, EmptyBehaviorActionsDoesNotCrashOnDraw) {
  SpriteEditor editor;
  SpriteEditorUnitTestPeer::CreateCustomSprite(editor);
  ASSERT_EQ(SpriteEditorUnitTestPeer::CurrentCustomIndex(editor), 0);
  SpriteEditorUnitTestPeer::CustomBindings(editor)[0].behavior.profile =
      "oracle_actions_v1";
  SpriteEditorUnitTestPeer::CustomBindings(editor)[0].behavior.actions.clear();

  ImGui::NewFrame();
  ImGui::Begin("EmptyBehaviorHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
  ImGui::LogToBuffer(4);
  SpriteEditorUnitTestPeer::DrawBehaviorPanel(editor);
  const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
  ImGui::LogFinish();
  ImGui::End();
  ImGui::Render();

  EXPECT_NE(text.find("No actions defined"), std::string::npos);
}

TEST_F(SpriteEditorSafetyTest,
       VanillaAndCustomUseSeparateCanvasesBuffersAndPalettes) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto data = MakeGameData(&rom);

  SpriteEditor editor(&rom);
  editor.SetGameData(data.get());
  ASSERT_TRUE(editor.Load().ok());

  SpriteEditorUnitTestPeer::SetVanillaSheet(editor, 0, 1);  // fill = 2
  SpriteEditorUnitTestPeer::CreateCustomSprite(editor);
  SpriteEditorUnitTestPeer::SetCustomSheet(editor, 0, 6);  // fill = 7
  auto custom_pal_rows =
      SpriteEditorUnitTestPeer::CustomBindings(editor)[0].palette_rows;
  custom_pal_rows[0] = {"sprites_aux1", 1};
  ASSERT_TRUE(
      editor
          .SetSpriteGraphics(
              SpriteEditorUnitTestPeer::CustomBindings(editor)[0].sheets,
              custom_pal_rows)
          .ok());
  // ApplyCurrentSpriteBinding overwrote sheets from binding; re-set slot 0 -> 6.
  SpriteEditorUnitTestPeer::SetCustomSheet(editor, 0, 6);

  SpriteEditorUnitTestPeer::RefreshPreview(editor, /*custom=*/false, true);
  SpriteEditorUnitTestPeer::RefreshPreview(editor, /*custom=*/true, true);

  EXPECT_NE(&SpriteEditorUnitTestPeer::VanillaCanvas(editor),
            &SpriteEditorUnitTestPeer::CustomCanvas(editor));
  EXPECT_NE(&SpriteEditorUnitTestPeer::VanillaSheetCanvas(editor),
            &SpriteEditorUnitTestPeer::CustomSheetCanvas(editor));
  EXPECT_EQ(SpriteEditorUnitTestPeer::VanillaBuffer(editor)[0], 2);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CustomBuffer(editor)[0], 7);
  EXPECT_NE(
      SpriteEditorUnitTestPeer::VanillaPalettes(editor).palette(0)[1].snes(),
      SpriteEditorUnitTestPeer::CustomPalettes(editor).palette(0)[1].snes());
}

TEST_F(SpriteEditorSafetyTest,
       SheetTilePickerAssignsCustomTileAndSupportsUndo) {
  SpriteEditor editor;
  SpriteEditorUnitTestPeer::CreateCustomSprite(editor);
  auto& custom = SpriteEditorUnitTestPeer::MutableCustomSprites(editor)[0];
  custom.editor.Frames[0].Tiles.emplace_back();
  custom.editor.Frames[0].Tiles[0].id = 12;
  SpriteEditorUnitTestPeer::SetSelectedCustomTileIndex(editor, 0);

  SpriteEditorUnitTestPeer::SelectTileFromPicker(editor, 0x137,
                                                 /*custom=*/true);
  EXPECT_EQ(editor.selected_sheet_tile_id(true), 0x137);
  EXPECT_EQ(custom.editor.Frames[0].Tiles[0].id, 0x137);
  EXPECT_TRUE(editor.HasPendingSpriteChanges());

  // Vanilla picker stays separate and does not alter custom OAM tile.
  SpriteEditorUnitTestPeer::SelectTileFromPicker(editor, 0x024,
                                                 /*custom=*/false);
  EXPECT_EQ(editor.selected_sheet_tile_id(false), 0x024);
  EXPECT_EQ(custom.editor.Frames[0].Tiles[0].id, 0x137);

  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_EQ(custom.editor.Frames[0].Tiles[0].id, 12);
}

TEST_F(SpriteEditorSafetyTest,
       NestedBehaviorAndGraphicsMutationsAvoidFracturedUndoAndSurfaceErrors) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x4000, 0)).ok());
  SpriteEditor editor(&rom);
  SpriteEditorUnitTestPeer::CreateCustomSprite(editor);

  // Invalid palette binding error is captured and rendered in DrawSpriteAssetBindings.
  auto bad_rows =
      SpriteEditorUnitTestPeer::CustomBindings(editor)[0].palette_rows;
  bad_rows[0] = {"invalid_group", 0};
  const auto err = editor.SetSpriteGraphics(
      SpriteEditorUnitTestPeer::CustomBindings(editor)[0].sheets, bad_rows);
  EXPECT_FALSE(err.ok());
  SpriteEditorUnitTestPeer::SetAssetBindingStatus(editor, err);

  ImGui::NewFrame();
  ImGui::Begin("BindingsErrorHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
  ImGui::LogToBuffer(4);
  SpriteEditorUnitTestPeer::DrawAssetBindings(editor);
  const std::string log = ImGui::GetCurrentContext()->LogBuffer.c_str();
  ImGui::LogFinish();
  ImGui::End();
  ImGui::Render();
  EXPECT_FALSE(log.empty());

  // Outer BeginUndoTransaction + SetSpriteBehavior + SetSpriteGraphicsSource
  // must remain one atomic transaction until outer CommitUndoTransaction.
  const size_t before_undo = SpriteEditorUnitTestPeer::UndoCount(editor);
  SpriteEditorUnitTestPeer::BeginUndo(editor);
  project::SpriteBehavior behavior;
  behavior.profile = "oracle_actions_v1";
  behavior.source_sha256 = {std::string(64, 'a'), std::string(64, 'b'),
                            std::string(64, 'c')};
  behavior.actions.emplace_back();
  behavior.actions[0].name = "Idle";
  const auto behavior_status = editor.SetSpriteBehavior(behavior);
  ASSERT_TRUE(behavior_status.ok()) << behavior_status;
  project::SpriteGraphicsSource src;
  src.kind = "raw_rom";
  src.offset = 0x1000;
  src.bpp = 3;
  const auto src_status = editor.SetSpriteGraphicsSource(0, src);
  ASSERT_TRUE(src_status.ok()) << src_status;
  EXPECT_EQ(SpriteEditorUnitTestPeer::UndoCount(editor), before_undo);
  SpriteEditorUnitTestPeer::CommitUndo(editor);
  EXPECT_EQ(SpriteEditorUnitTestPeer::UndoCount(editor), before_undo + 1);
}

TEST_F(SpriteEditorSafetyTest,
       UpdateClearsTransientErrorAndSaveZsmClearsStaleErrorOnInvalidIndex) {
  SpriteEditor editor;
  SpriteEditorUnitTestPeer::SetRawStatus(editor,
                                         absl::InvalidArgumentError("stale"));
  const auto first_update = editor.Update();
  EXPECT_FALSE(first_update.ok());
  EXPECT_TRUE(editor.Update().ok());

  // SaveZsmFile without selection clears/replaces stale error with
  // FailedPreconditionError.
  SpriteEditorUnitTestPeer::SaveZsmFile(editor, "/nonexistent/ignored.zsm");
  EXPECT_TRUE(
      absl::IsFailedPrecondition(SpriteEditorUnitTestPeer::Status(editor)));
}

TEST_F(SpriteEditorSafetyTest,
       DuplicateUserRoutinesAndCatalogBindingsHaveUniqueImGuiIds) {
  const auto root = MakeTempDir("yaze_sprite_ids_");
  temp_dirs_.push_back(root);
  std::filesystem::create_directories(root / "Data");
  {
    std::ofstream out(root / "Data" / "sprite_catalog.json", std::ios::binary);
    out << R"json({
      "schema_version": 1,
      "profile": "oracle",
      "families": [
        {
          "key": "multi_bind",
          "name": "Multi Bind Sprite",
          "main_id": 115,
          "selector": {"kind": "exact_with_fallback", "fallback_variant": "v1"},
          "sources": [
            {"role": "action", "path": "a.asm", "label": "ActA"},
            {"role": "draw", "path": "d1.asm", "label": "Draw1", "adapter": "literal_v1"}
          ],
          "variants": [
            {
              "key": "v1",
              "name": "Variant One",
              "authored_subtype": 0,
              "sources": [
                {"role": "action", "path": "b.asm", "label": "ActB"},
                {"role": "draw", "path": "d2.asm", "label": "Draw2", "adapter": "literal_v1"}
              ]
            }
          ]
        }
      ]
    })json";
  }

  project::YazeProject proj;
  proj.filepath = (root / "test.yaze").string();
  proj.code_folder = root.string();
  proj.sprite_catalog_file = (root / "Data" / "sprite_catalog.json").string();
  proj.sprite_source_root = root.string();

  EditorDependencies deps;
  deps.project = &proj;

  SpriteEditor editor;
  editor.SetDependencies(deps);
  SpriteEditorUnitTestPeer::CreateCustomSprite(editor);
  auto& custom = SpriteEditorUnitTestPeer::MutableCustomSprites(editor)[0];
  custom.userRoutines.emplace_back("New Routine", "; first");
  custom.userRoutines.emplace_back("New Routine", "; second");

  // Probe second routine item Y position and click it to verify distinct IDs.
  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(500, 600), ImGuiCond_Always);
  ImGui::Begin("RoutineProbe", nullptr, ImGuiWindowFlags_NoSavedSettings);
  const float win_x =
      ImGui::GetWindowPos().x + ImGui::GetStyle().WindowPadding.x + 20.0f;
  ImGui::Button("Add Routine");
  const float child_top =
      ImGui::GetCursorScreenPos().y + ImGui::GetStyle().WindowPadding.y;
  const float row_h = ImGui::GetTextLineHeightWithSpacing();
  ImGui::End();
  ImGui::Render();

  auto draw_routines = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(500, 600), ImGuiCond_Always);
    ImGui::Begin("RoutineHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    SpriteEditorUnitTestPeer::DrawUserRoutinesPanel(editor);
    ImGui::End();
    ImGui::Render();
  };

  auto& io = ImGui::GetIO();
  io.AddMousePosEvent(win_x, child_top + row_h + row_h * 0.5f);
  draw_routines();
  io.AddMouseButtonEvent(0, true);
  draw_routines();
  io.AddMouseButtonEvent(0, false);
  draw_routines();
  EXPECT_EQ(SpriteEditorUnitTestPeer::SelectedRoutineIndex(editor), 1);

  // DrawSpriteCatalog renders multiple same-role bindings without ImGui ID collisions.
  ImGui::NewFrame();
  ImGui::Begin("CatalogHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
  ImGui::LogToBuffer(4);
  SpriteEditorUnitTestPeer::DrawSpriteCatalog(editor);
  const std::string catalog_text =
      ImGui::GetCurrentContext()->LogBuffer.c_str();
  ImGui::LogFinish();
  ImGui::End();
  ImGui::Render();

  EXPECT_NE(catalog_text.find("ActA"), std::string::npos);
  EXPECT_NE(catalog_text.find("ActB"), std::string::npos);
  EXPECT_NE(catalog_text.find("Draw1"), std::string::npos);
  EXPECT_NE(catalog_text.find("Draw2"), std::string::npos);
}

TEST_F(SpriteEditorSafetyTest,
       InvalidateAndRefreshReloadZsmCatalogManifestDirectoryAndSnapshot) {
  const auto root = MakeTempDir("yaze_sprite_reload_");
  temp_dirs_.push_back(root);
  std::filesystem::create_directories(root / "Data" / "npcs");

  const auto zsm_clean = root / "clean.zsm";
  const auto zsm_dirty = root / "dirty.zsm";
  {
    zsprite::ZSprite s;
    s.Reset();
    s.sprName = "CleanV1";
    s.editor.Frames.resize(1);
    ASSERT_TRUE(s.Save(zsm_clean.string()).ok());
    s.sprName = "DirtyOrig";
    ASSERT_TRUE(s.Save(zsm_dirty.string()).ok());
  }
  {
    std::ofstream out(root / zelda3::kProjectSpriteCatalogPath,
                      std::ios::binary);
    out << R"json({"schema_version":1,"profile":"oracle","families":[{"key":"f1","name":"V1","main_id":115,"selector":{"kind":"exact_with_fallback","fallback_variant":"v1"},"sources":[{"role":"action","path":"a.asm","label":"ActV1"}],"variants":[{"key":"v1","name":"Var1","authored_subtype":0,"sources":[{"role":"draw","path":"d.asm","label":"DrawV1","adapter":"literal_v1"}]}]}]})json";
  }
  {
    std::ofstream out(root / zelda3::kProjectNpcRosterPath, std::ios::binary);
    out << R"json({"format":"oracle_npc_roster_v1","schema_version":1,"npcs":[{"npc_id":"n1","label":"NpcV1","sprite_id":"$73"}]})json";
  }

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto data = MakeGameData(&rom);

  project::YazeProject proj;
  proj.filepath = (root / "test.yaze").string();
  proj.code_folder = root.string();
  proj.sprite_catalog_file =
      (root / zelda3::kProjectSpriteCatalogPath).string();
  proj.sprite_source_root = root.string();
  project::SpriteAssetBinding b_clean, b_dirty;
  b_clean.zsm_path = zsm_clean.string();
  b_dirty.zsm_path = zsm_dirty.string();
  proj.sprite_assets = {b_clean, b_dirty};

  EditorDependencies deps;
  deps.rom = &rom;
  deps.game_data = data.get();
  deps.project = &proj;

  SpriteEditor editor(&rom);
  editor.SetDependencies(deps);
  editor.SetGameData(data.get());
  ASSERT_TRUE(editor.Load().ok());

  SpriteEditorUnitTestPeer::SeedUsageCaches(editor);
  ASSERT_TRUE(SpriteEditorUnitTestPeer::HasUsageCaches(editor));
  ASSERT_TRUE(SpriteEditorUnitTestPeer::HasActorReview(editor));

  SpriteEditorUnitTestPeer::DirectoryView(editor).ScanPlacements(
      {&rom, data.get(), &proj, 0, nullptr, {}});
  EXPECT_TRUE(
      SpriteEditorUnitTestPeer::DirectoryView(editor).placements_scanned());
  EXPECT_EQ(SpriteEditorUnitTestPeer::DirectoryView(editor)
                .npc_roster()
                .npcs[0]
                .label,
            "NpcV1");

  // Mutate the second loaded ZSM in memory and mark it dirty so reload keeps it.
  ASSERT_EQ(SpriteEditorUnitTestPeer::MutableCustomSprites(editor).size(), 2u);
  SpriteEditorUnitTestPeer::MutableCustomSprites(editor)[1].sprName =
      "InMemoryDirty";
  SpriteEditorUnitTestPeer::MarkCustomDirty(editor, 1);

  // Overwrite clean.zsm, dirty.zsm, catalog, and npc_roster on disk.
  {
    zsprite::ZSprite s;
    s.Reset();
    s.sprName = "CleanV2";
    s.editor.Frames.resize(2);
    ASSERT_TRUE(s.Save(zsm_clean.string()).ok());
    s.sprName = "DiskShouldNotOverwriteDirty";
    ASSERT_TRUE(s.Save(zsm_dirty.string()).ok());
  }
  {
    std::ofstream out(root / zelda3::kProjectSpriteCatalogPath,
                      std::ios::binary | std::ios::trunc);
    out << R"json({"schema_version":1,"profile":"oracle","families":[{"key":"f1","name":"V2Updated","main_id":115,"selector":{"kind":"exact_with_fallback","fallback_variant":"v1"},"sources":[{"role":"action","path":"a.asm","label":"ActV2"}],"variants":[{"key":"v1","name":"Var1","authored_subtype":0,"sources":[{"role":"draw","path":"d.asm","label":"DrawV2","adapter":"literal_v1"}]}]}]})json";
  }
  {
    std::ofstream out(root / zelda3::kProjectNpcRosterPath,
                      std::ios::binary | std::ios::trunc);
    out << R"json({"format":"oracle_npc_roster_v1","schema_version":1,"npcs":[{"npc_id":"n1","label":"NpcV2Reloaded","sprite_id":"$73"}]})json";
  }

  const uint64_t gen_before = editor.rom_reload_generation();
  ASSERT_TRUE(editor.RefreshRomBackedState().ok());
  EXPECT_GT(editor.rom_reload_generation(), gen_before);

  EXPECT_FALSE(SpriteEditorUnitTestPeer::HasUsageCaches(editor));
  EXPECT_FALSE(SpriteEditorUnitTestPeer::HasActorReview(editor));
  EXPECT_FALSE(
      SpriteEditorUnitTestPeer::DirectoryView(editor).placements_scanned());
  EXPECT_EQ(SpriteEditorUnitTestPeer::DirectoryView(editor)
                .npc_roster()
                .npcs[0]
                .label,
            "NpcV2Reloaded");
  ASSERT_TRUE(editor.sprite_catalog().has_value());
  EXPECT_EQ(editor.sprite_catalog()->families()[0].name, "V2Updated");

  EXPECT_EQ(SpriteEditorUnitTestPeer::MutableCustomSprites(editor)[0].sprName,
            "CleanV2");
  EXPECT_EQ(SpriteEditorUnitTestPeer::MutableCustomSprites(editor)[0]
                .editor.Frames.size(),
            2u);
  EXPECT_EQ(SpriteEditorUnitTestPeer::MutableCustomSprites(editor)[1].sprName,
            "InMemoryDirty");

  // Verify BuildContextSnapshot in custom mode vs vanilla mode.
  SpriteEditorUnitTestPeer::SetCurrentCustomIndex(editor, 0);
  ASSERT_TRUE(editor.OpenSpriteAsset(zsm_clean.string()).ok());
  editor.SelectDirectorySprite(0x73);
  auto custom_snap = editor.BuildContextSnapshot();
  EXPECT_EQ(custom_snap.category, "Sprite");
  EXPECT_TRUE(custom_snap.has_pending_changes);
  auto find_meta = [](const EditorContextSnapshot& s,
                      const std::string& id) -> std::string {
    for (const auto& m : s.metadata) {
      if (m.id == id)
        return m.value;
    }
    return "";
  };
  auto find_count = [](const EditorContextSnapshot& s,
                       const std::string& id) -> std::string {
    for (const auto& c : s.counts) {
      if (c.id == id)
        return c.value;
    }
    return "";
  };
  EXPECT_EQ(find_meta(custom_snap, "sprite.active_mode"), "custom");
  EXPECT_EQ(find_meta(custom_snap, "sprite.directory_selected"), "0x73");
  EXPECT_EQ(find_meta(custom_snap, "sprite.custom_index"), "0");
  EXPECT_EQ(find_meta(custom_snap, "sprite.custom_dirty"), "false");
  EXPECT_EQ(find_count(custom_snap, "sprite.custom_count"), "2");
  EXPECT_EQ(find_count(custom_snap, "sprite.frame_count"), "2");

  SpriteEditorUnitTestPeer::SelectVanilla(editor, 0x0B);
  auto vanilla_snap = editor.BuildContextSnapshot();
  EXPECT_EQ(find_meta(vanilla_snap, "sprite.active_mode"), "vanilla");
  EXPECT_EQ(find_meta(vanilla_snap, "sprite.vanilla_id"), "0x0B");
  EXPECT_FALSE(find_meta(vanilla_snap, "sprite.sheet_slots").empty());
}

TEST_F(SpriteEditorSafetyTest, ShortcutsBlockedWhenUnfocusedOrTextInputActive) {
  SpriteEditor editor;
  SpriteEditorUnitTestPeer::CreateCustomSprite(editor);
  auto& custom = SpriteEditorUnitTestPeer::MutableCustomSprites(editor)[0];
  custom.editor.Frames.resize(3);
  SpriteEditorUnitTestPeer::SetCurrentFrame(editor, 1);
  SpriteEditorUnitTestPeer::SelectVanilla(editor, 5);

  auto run_shortcut_frame = [&](bool focus_custom, bool focus_vanilla,
                                bool want_text_input, ImGuiKey key,
                                bool ctrl = false) {
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, ctrl);
    io.AddKeyEvent(key, true);
    ImGui::NewFrame();
    io.WantTextInput = want_text_input;
    if (focus_custom) {
      SpriteEditorUnitTestPeer::SetShortcutFocus(
          editor, SpriteEditor::SpriteMode::kCustom);
    }
    if (focus_vanilla) {
      SpriteEditorUnitTestPeer::SetShortcutFocus(
          editor, SpriteEditor::SpriteMode::kVanilla);
    }
    SpriteEditorUnitTestPeer::HandleShortcuts(editor);
    ImGui::EndFrame();
    io.AddKeyEvent(key, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    ImGui::NewFrame();
    ImGui::EndFrame();
  };

  // Unfocused: neither custom frame keys nor vanilla navigation should fire.
  run_shortcut_frame(false, false, false, ImGuiKey_RightBracket);
  run_shortcut_frame(false, false, false, ImGuiKey_Space);
  run_shortcut_frame(false, false, false, ImGuiKey_DownArrow, /*ctrl=*/true);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentFrame(editor), 1);
  EXPECT_FALSE(SpriteEditorUnitTestPeer::AnimationPlaying(editor));
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentVanillaSpriteId(editor), 5);

  // Focused, but typing in a text field (e.g., Routine ASM box): blocked.
  run_shortcut_frame(true, false, true, ImGuiKey_RightBracket);
  run_shortcut_frame(true, false, true, ImGuiKey_LeftBracket);
  run_shortcut_frame(true, false, true, ImGuiKey_Space);
  run_shortcut_frame(false, true, true, ImGuiKey_DownArrow, /*ctrl=*/true);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentFrame(editor), 1);
  EXPECT_FALSE(SpriteEditorUnitTestPeer::AnimationPlaying(editor));
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentVanillaSpriteId(editor), 5);
}

TEST_F(SpriteEditorSafetyTest, FrameAdvanceShortcutsClampToValidBounds) {
  SpriteEditor editor;
  SpriteEditorUnitTestPeer::CreateCustomSprite(editor);
  auto& custom = SpriteEditorUnitTestPeer::MutableCustomSprites(editor)[0];
  custom.editor.Frames.resize(3);
  SpriteEditorUnitTestPeer::SetCurrentFrame(editor, 0);

  auto press_custom_key = [&](ImGuiKey key) {
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(key, true);
    ImGui::NewFrame();
    io.WantTextInput = false;
    SpriteEditorUnitTestPeer::SetShortcutFocus(
        editor, SpriteEditor::SpriteMode::kCustom);
    SpriteEditorUnitTestPeer::HandleShortcuts(editor);
    ImGui::EndFrame();
    io.AddKeyEvent(key, false);
    ImGui::NewFrame();
    ImGui::EndFrame();
  };

  // ']' advances up to last valid frame (2) and clamps there.
  press_custom_key(ImGuiKey_RightBracket);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentFrame(editor), 1);
  press_custom_key(ImGuiKey_RightBracket);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentFrame(editor), 2);
  press_custom_key(ImGuiKey_RightBracket);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentFrame(editor), 2);

  // '[' steps down to 0 and clamps there.
  press_custom_key(ImGuiKey_LeftBracket);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentFrame(editor), 1);
  press_custom_key(ImGuiKey_LeftBracket);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentFrame(editor), 0);
  press_custom_key(ImGuiKey_LeftBracket);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentFrame(editor), 0);

  // Empty frame list stays unchanged without incrementing out of bounds.
  custom.editor.Frames.clear();
  press_custom_key(ImGuiKey_RightBracket);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentFrame(editor), 0);
}

TEST_F(SpriteEditorSafetyTest,
       ShortcutsEnforceModeIsolationAndModifierExclusivity) {
  SpriteEditor editor;
  SpriteEditorUnitTestPeer::CreateCustomSprite(editor);
  auto& custom = SpriteEditorUnitTestPeer::MutableCustomSprites(editor)[0];
  custom.editor.Frames.resize(3);
  SpriteEditorUnitTestPeer::SetCurrentFrame(editor, 1);
  SpriteEditorUnitTestPeer::SelectVanilla(editor, 10);

  auto press = [&](SpriteEditor::SpriteMode focus_mode, ImGuiKey key,
                   bool ctrl = false, bool alt = false, bool shift = false) {
    auto& io = ImGui::GetIO();
    // ImGui maps the platform's primary shortcut key to logical Ctrl.
    const auto primary =
        io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    io.AddKeyEvent(primary, ctrl);
    io.AddKeyEvent(ImGuiMod_Alt, alt);
    io.AddKeyEvent(ImGuiMod_Shift, shift);
    io.AddKeyEvent(key, true);
    ImGui::NewFrame();
    io.WantTextInput = false;
    SpriteEditorUnitTestPeer::SetShortcutFocus(editor, focus_mode);
    SpriteEditorUnitTestPeer::HandleShortcuts(editor);
    ImGui::EndFrame();
    io.AddKeyEvent(key, false);
    io.AddKeyEvent(primary, false);
    io.AddKeyEvent(ImGuiMod_Alt, false);
    io.AddKeyEvent(ImGuiMod_Shift, false);
    ImGui::NewFrame();
    ImGui::EndFrame();
  };

  // Vanilla focus: custom frame & playback keys must NOT leak; Ctrl+Down works.
  press(SpriteEditor::SpriteMode::kVanilla, ImGuiKey_RightBracket);
  press(SpriteEditor::SpriteMode::kVanilla, ImGuiKey_Space);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentFrame(editor), 1);
  EXPECT_FALSE(SpriteEditorUnitTestPeer::AnimationPlaying(editor));

  press(SpriteEditor::SpriteMode::kVanilla, ImGuiKey_DownArrow, /*ctrl=*/true);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentVanillaSpriteId(editor), 11);
  // Extra modifiers (Ctrl+Shift+Down / Ctrl+Alt+Down) do not fire vanilla nav.
  press(SpriteEditor::SpriteMode::kVanilla, ImGuiKey_DownArrow, /*ctrl=*/true,
        /*alt=*/false, /*shift=*/true);
  press(SpriteEditor::SpriteMode::kVanilla, ImGuiKey_DownArrow, /*ctrl=*/true,
        /*alt=*/true, /*shift=*/false);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentVanillaSpriteId(editor), 11);

  // Custom focus: Ctrl+Down must NOT steal vanilla sprite selection; Ctrl+Space
  // must NOT toggle playback; bare Space toggles playback.
  press(SpriteEditor::SpriteMode::kCustom, ImGuiKey_DownArrow, /*ctrl=*/true);
  EXPECT_EQ(SpriteEditorUnitTestPeer::CurrentVanillaSpriteId(editor), 11);
  press(SpriteEditor::SpriteMode::kCustom, ImGuiKey_Space, /*ctrl=*/true);
  EXPECT_FALSE(SpriteEditorUnitTestPeer::AnimationPlaying(editor));
  press(SpriteEditor::SpriteMode::kCustom, ImGuiKey_Space);
  EXPECT_TRUE(SpriteEditorUnitTestPeer::AnimationPlaying(editor));
}

}  // namespace
}  // namespace yaze::editor
