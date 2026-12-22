#include "app/editor/sprite/sprite_editor_internal.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/editor/sprite/sprite_authoring.h"
#include "app/editor/sprite/sprite_editor.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/project.h"
#include "framework/mock_renderer.h"
#include "gtest/gtest.h"
#include "imgui/imgui_internal.h"
#include "unit/zelda3/dungeon/room_census_test_rom.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/game_data.h"

namespace yaze::editor {

struct SpriteEditorPreviewTestPeer {
  static void SetOwnershipWorld(SpriteEditor& editor, int selected) {
    editor.ownership_world_ = selected;
  }

  static void Select(SpriteEditor& editor, int id) {
    editor.SelectVanillaSprite(id);
  }
  static int CurrentId(const SpriteEditor& editor) {
    return editor.current_sprite_id_;
  }
  static gfx::Bitmap& VanillaBitmap(SpriteEditor& editor) {
    return editor.vanilla_preview_bitmap_;
  }
  static gfx::Bitmap& CustomBitmap(SpriteEditor& editor) {
    return editor.sprite_preview_bitmap_;
  }
  static void SetSheet(SpriteEditor& editor, int slot, uint8_t id) {
    editor.vanilla_sheets_[slot] = id;
  }
  static uint8_t Sheet(const SpriteEditor& editor, int slot) {
    return editor.vanilla_sheets_[slot];
  }
  static const gfx::Bitmap& ExternalSheet(const SpriteEditor& editor,
                                          int slot) {
    return editor.external_sheet_previews_[slot];
  }
  static void CreateOracleFrame(SpriteEditor& editor) {
    editor.CreateNewZSprite();
    editor.custom_sprites_.back().editor.Frames[0] =
        sprite_authoring::CopyVanillaLayout(
            *zelda3::SpriteOamRegistry::GetPreviewOverride(
                0xB1, "Oracle of Secrets"));
  }
  static void SetRoomPalette(SpriteEditor& editor, uint16_t room,
                             bool enabled) {
    editor.preview_room_ = room;
    editor.preview_use_room_palette_ = enabled;
  }
  static bool PreviewNeedsUpdate(const SpriteEditor& editor) {
    return editor.preview_needs_update_;
  }
  static bool VanillaNeedsUpdate(const SpriteEditor& editor) {
    return editor.vanilla_preview_needs_update_;
  }
  static void DrawSpritesList(SpriteEditor& editor) {
    editor.DrawSpritesList();
  }
  static void DrawBehaviorPanel(SpriteEditor& editor) {
    editor.DrawSpriteBehaviorPanel();
  }
  static void AddInvalidBehaviorAction(SpriteEditor& editor) {
    editor.CreateNewZSprite();
    auto& binding =
        editor.custom_sprite_bindings_[editor.current_custom_sprite_index_];
    binding.behavior.profile = "oracle_actions_v1";
    binding.behavior.actions.emplace_back();
    binding.behavior.actions[0].animation = -1;
  }
};

namespace {

constexpr int kVanillaWidth = 128;
constexpr int kVanillaHeight = 128;
constexpr int kSpriteDepth = 8;

class SpriteEditorPreviewTest : public ::testing::Test {
 protected:
  void SetUp() override { gfx::Arena::Get().ClearTextureQueue(); }
  void TearDown() override { gfx::Arena::Get().ClearTextureQueue(); }
};

TEST_F(SpriteEditorPreviewTest, FirstCallCreatesActiveBitmapAndQueuesCreate) {
  gfx::Bitmap bmp;  // Default: surface=nullptr, texture=nullptr, !is_active().
  std::vector<uint8_t> buffer(kVanillaWidth * kVanillaHeight, 0);

  const size_t before = gfx::Arena::Get().texture_command_queue_size();
  internal::EnsureSpritePreviewBitmapReady(bmp, kVanillaWidth, kVanillaHeight,
                                           kSpriteDepth, buffer);
  const size_t after = gfx::Arena::Get().texture_command_queue_size();

  EXPECT_TRUE(bmp.is_active());
  EXPECT_NE(bmp.surface(), nullptr);
  EXPECT_EQ(after, before + 1)
      << "First call must queue exactly one CREATE for the texture; "
         "without this, canvas_rendering silently skips the draw.";
  EXPECT_EQ(bmp.metadata().purpose,
            gfx::Bitmap::BitmapPurpose::kCompositeOutput)
      << "Sprite preview bitmaps are post-render composites (pixels come "
         "from SpriteDrawer, not direct user paint). Stamping the purpose "
         "lets consumers tell composite outputs apart from editable "
         "scratchpads without consulting caller convention.";
}

TEST_F(SpriteEditorPreviewTest, CompositeStartsBlankAndPublishesChangedPixels) {
  gfx::Bitmap bmp;
  std::vector<uint8_t> graphics(kVanillaWidth * kVanillaHeight, 7);
  internal::EnsureSpritePreviewBitmapReady(bmp, kVanillaWidth, kVanillaHeight,
                                           kSpriteDepth, graphics);
  ASSERT_TRUE(bmp.is_active());
  EXPECT_EQ(bmp.data()[0], 0);
  EXPECT_EQ(static_cast<uint8_t*>(bmp.surface()->pixels)[0], 0);
  bmp.mutable_data()[0] = 3;
  internal::PublishSpritePreviewPixels(bmp);
  EXPECT_EQ(static_cast<uint8_t*>(bmp.surface()->pixels)[0], 3);
  bmp.mutable_data()[0] = 0;
  internal::PublishSpritePreviewPixels(bmp);
  EXPECT_EQ(static_cast<uint8_t*>(bmp.surface()->pixels)[0], 0);
}

TEST_F(SpriteEditorPreviewTest, RepeatedCallIsNoOpForActiveBitmap) {
  gfx::Bitmap bmp;
  std::vector<uint8_t> buffer(kVanillaWidth * kVanillaHeight, 0);
  internal::EnsureSpritePreviewBitmapReady(bmp, kVanillaWidth, kVanillaHeight,
                                           kSpriteDepth, buffer);
  const size_t after_first = gfx::Arena::Get().texture_command_queue_size();

  internal::EnsureSpritePreviewBitmapReady(bmp, kVanillaWidth, kVanillaHeight,
                                           kSpriteDepth, buffer);

  EXPECT_EQ(gfx::Arena::Get().texture_command_queue_size(), after_first)
      << "Subsequent calls on an already-active bitmap must short-circuit "
         "and not re-queue CREATE.";
  EXPECT_TRUE(bmp.is_active());
}

TEST_F(SpriteEditorPreviewTest, EmptyBufferLeavesBitmapInactive) {
  // Bitmap::Create with empty data sets active_=false and bails out.
  // The helper must not stamp purpose or queue CREATE when init failed.
  gfx::Bitmap bmp;
  std::vector<uint8_t> empty;

  const size_t before = gfx::Arena::Get().texture_command_queue_size();
  internal::EnsureSpritePreviewBitmapReady(bmp, kVanillaWidth, kVanillaHeight,
                                           kSpriteDepth, empty);

  EXPECT_FALSE(bmp.is_active());
  EXPECT_EQ(bmp.texture(), nullptr);
  EXPECT_EQ(gfx::Arena::Get().texture_command_queue_size(), before)
      << "An inactive bitmap (failed Create) must not queue CREATE; the "
         "Arena would otherwise process a CREATE for a bitmap with no "
         "surface and silently fail again later.";
}

// Exercise the WindowContent callbacks SpriteEditor::Initialize actually
// registers, without calling Update first or invoking render helpers directly.
class RegisteredSpritePreviewTest : public ::testing::Test {
 protected:
  void SetUp() override {
    gfx::Arena::Get().ClearTextureQueue();
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1600, 1000);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.AddMousePosEvent(-1000, -1000);
    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
    data_.set_rom(&rom_);
    FillGraphics(data_, 2);
    data_.spriteset_ids[0] = {0x1F, 0x20, 0x21, 0x22};
    deps_.rom = &rom_;
    deps_.game_data = &data_;
    deps_.window_manager = &windows_;
    editor_ = std::make_unique<SpriteEditor>(&rom_);
    editor_->SetDependencies(deps_);
    editor_->Initialize();
    ASSERT_TRUE(editor_->Load().ok());
  }

  void TearDown() override {
    gfx::Arena::Get().ClearTextureQueue();
    gui::WidgetIdRegistry::Instance().Clear();
    editor_.reset();
    gfx::PaletteManager::Get().ReleaseSession(&data_);
    ImGui::DestroyContext();
  }

  static void FillGraphics(zelda3::GameData& data, uint8_t index) {
    data.graphics_buffer.assign(223 * 4096, index);
    data.sheet_store.MarkAllSheetsChanged();
    for (int row = 0; row < 8; ++row) {
      gfx::SnesPalette palette;
      for (int color = 0; color < 16; ++color)
        palette.AddColor(gfx::SnesColor(color * 8, 128, row * 16));
      data.palette_groups.global_sprites.AddPalette(palette);
    }
  }

  void Draw(const char* panel_id = "sprite.vanilla_editor") {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1500, 950), ImGuiCond_Always);
    ImGui::Begin("RegisteredSpriteHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    ImGui::LogToBuffer();
    auto* panel = windows_.GetWindowContent(panel_id);
    EXPECT_NE(panel, nullptr);
    if (panel)
      panel->Draw(nullptr);
    log_ = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::End();
    ImGui::Render();
  }

  void Select(int id) {
    SpriteEditorPreviewTestPeer::Select(*editor_, id);
    Draw();
    Draw();
  }

  static bool HasPixel(const gfx::Bitmap& bitmap, uint8_t color) {
    return std::any_of(
        bitmap.vector().begin(), bitmap.vector().end(),
        [color](uint8_t pixel) { return (pixel & 15) == color; });
  }

  static std::optional<gui::WidgetIdRegistry::WidgetInfo> Widget(
      const char* label) {
    const auto normalized = gui::WidgetIdRegistry::NormalizeLabel(label);
    for (const auto& [path, widget] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (widget.label == normalized)
        return widget;
    }
    return std::nullopt;
  }

  void ClickWidget(const char* label) {
    const auto item = Widget(label);
    ASSERT_TRUE(item.has_value());
    ASSERT_TRUE(item->visible);
    ASSERT_TRUE(item->enabled);
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent((item->bounds.min_x + item->bounds.max_x) / 2,
                        (item->bounds.min_y + item->bounds.max_y) / 2);
    Draw();
    io.AddMouseButtonEvent(0, true);
    Draw();
    io.AddMouseButtonEvent(0, false);
    Draw();
    Draw();
  }

  Rom rom_;
  zelda3::GameData data_;
  project::YazeProject project_;
  WorkspaceWindowManager windows_;
  EditorDependencies deps_;
  std::unique_ptr<SpriteEditor> editor_;
  std::string log_;
};

TEST_F(RegisteredSpritePreviewTest, FrameOwnershipUsesSelectedEntryWorld) {
  ASSERT_TRUE(rom_.LoadFromData(zelda3::test::BuildRoomCensusTestRom()).ok());
  ASSERT_TRUE(editor_->Load().ok());
  Draw();
  Draw();
  if (!Widget("sprite_entry_world")) {
    ASSERT_NO_FATAL_FAILURE(ClickWidget("sprite_frame_ownership"));
  }
  ASSERT_TRUE(Widget("sprite_entry_world"));
  EXPECT_FALSE(Widget("sprite_frame_report"));
  SpriteEditorPreviewTestPeer::SetOwnershipWorld(*editor_, 2);
  ASSERT_NO_FATAL_FAILURE(ClickWidget("sprite_inspect_frame"));
  auto report = Widget("sprite_frame_report");
  ASSERT_TRUE(report);
  EXPECT_NE(report->description.find("World of entry $40"), std::string::npos)
      << report->description;
  SpriteEditorPreviewTestPeer::SetOwnershipWorld(*editor_, 1);
  ASSERT_NO_FATAL_FAILURE(ClickWidget("sprite_inspect_frame"));
  report = Widget("sprite_frame_report");
  ASSERT_TRUE(report);
  EXPECT_NE(report->description.find("World of entry $00"), std::string::npos)
      << report->description;
  ASSERT_TRUE(editor_->Load().ok());
  Draw();
  EXPECT_FALSE(Widget("sprite_frame_report"));
}

TEST_F(RegisteredSpritePreviewTest, DefaultPanelExplainsMissingLayout) {
  // The Octorok's rock is one of the few sprites without a layout.
  SpriteEditorPreviewTestPeer::Select(*editor_, 0x0C);
  Draw();
  Draw();
  EXPECT_NE(log_.find("Experimental static preview"), std::string::npos);
  EXPECT_NE(log_.find("No static OAM layout for sprite $0C"),
            std::string::npos);
  EXPECT_EQ(log_.find("Graphics sheet"), std::string::npos);
}

TEST_F(RegisteredSpritePreviewTest,
       GameplayChecksRunExplicitlyAndResetOnReload) {
  namespace fs = std::filesystem;
  using Clock = std::chrono::steady_clock;
  const auto root = fs::temp_directory_path() /
                    ("yaze_gameplay_" +
                     std::to_string(Clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directory(root));
  absl::Cleanup cleanup = [&] {
    std::error_code ec;
    fs::remove_all(root, ec);
  };
  const auto suite = root / ".workspace/yaze/gameplay-checks.json";
  ASSERT_TRUE(fs::create_directories(suite.parent_path()));
  std::ofstream(suite) << "{bad json";
  project_.filepath = (root / "project.yaze").string();
  deps_.project = &project_;
  editor_->SetDependencies(deps_);
  Draw();
  Draw();
  ASSERT_NO_FATAL_FAILURE(ClickWidget("sprite_gameplay_checks"));
  ASSERT_TRUE(Widget("gameplay_suite_path"));
  ASSERT_TRUE(Widget("run_gameplay_checks"));
  EXPECT_TRUE(Widget("run_gameplay_checks")->enabled);
  EXPECT_FALSE(Widget("gameplay_check_error"));

  auto wait_for = [this](const char* label) {
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    while (!Widget(label) && Clock::now() < deadline) {
      std::this_thread::yield();
      Draw();
    }
    return Widget(label).has_value();
  };
  ASSERT_NO_FATAL_FAILURE(ClickWidget("run_gameplay_checks"));
  ASSERT_TRUE(wait_for("gameplay_check_error"));
  std::ofstream(suite) << R"({
    "schema":"yaze.gameplay-checks.v1",
    "recordings":{"run1":{
      "path":"no-such-subfolder",
      "sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
    }},
    "checks":[{"name":"Missing visit","kind":"pose","run":"run1",
      "area":118,"frame":79526,"slot":12,"actor":26,"state":2,
      "pieces":[{"index":14,"tile":268,"palette":6,"large":true}]}]
  })";
  ASSERT_NO_FATAL_FAILURE(ClickWidget("run_gameplay_checks"));
  ASSERT_TRUE(wait_for("gameplay_check_0"));
  EXPECT_EQ(Widget("gameplay_check_0")->description,
            "Missing visit · incomplete");
  EXPECT_FALSE(Widget("gameplay_check_error"));

  project_.filepath = (root / "other/project.yaze").string();
  ASSERT_TRUE(editor_->Load().ok());
  Draw();
  Draw();
  EXPECT_FALSE(Widget("gameplay_check_0"));
  ASSERT_TRUE(Widget("run_gameplay_checks"));
  EXPECT_FALSE(Widget("run_gameplay_checks")->enabled);
  EXPECT_FALSE(editor_->HasPendingSpriteChanges());
}

TEST_F(RegisteredSpritePreviewTest,
       VanillaPanelPublishesPixelsWithoutUpdateOrdering) {
  Select(0xA7);
  auto& bitmap = SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_);
  ASSERT_TRUE(bitmap.is_active());
  EXPECT_TRUE(HasPixel(bitmap, 2));
  EXPECT_TRUE(std::equal(bitmap.vector().begin(), bitmap.vector().end(),
                         static_cast<uint8_t*>(bitmap.surface()->pixels)));
  EXPECT_NE(log_.find("Stalfos"), std::string::npos);
  testing::NiceMock<test::MockRenderer> renderer;
  EXPECT_CALL(renderer, CreateTexture(128, 128)).Times(1);
  gfx::Arena::Get().ProcessTextureQueue(&renderer);
  ASSERT_NE(bitmap.texture(), nullptr);
  Draw();
  bool submitted = false;
  const auto* draw_data = ImGui::GetDrawData();
  for (int list = 0; list < draw_data->CmdLists.Size; ++list) {
    for (const auto& command : draw_data->CmdLists[list]->CmdBuffer) {
      // Font atlas commands may not have a backend texture in headless ImGui.
      if (command.TexRef._TexData &&
          command.TexRef._TexData->GetTexID() == ImTextureID_Invalid)
        continue;
      if (command.ElemCount &&
          command.GetTexID() == (ImTextureID)(intptr_t)bitmap.texture())
        submitted = true;
    }
  }
  EXPECT_TRUE(submitted);
}

TEST_F(RegisteredSpritePreviewTest,
       TabClickRendersItsOwnSpriteAndReselectsOpenTab) {
  Select(0xA7);
  Select(0x0B);
  EXPECT_EQ(SpriteEditorPreviewTestPeer::CurrentId(*editor_), 0x0B);
  ClickWidget("SpriteTabA7");
  EXPECT_EQ(SpriteEditorPreviewTestPeer::CurrentId(*editor_), 0xA7);
  EXPECT_NE(log_.find("Sprite: Stalfos (0xA7)"), std::string::npos);
  Select(0x0B);
  EXPECT_EQ(SpriteEditorPreviewTestPeer::CurrentId(*editor_), 0x0B);
  EXPECT_NE(log_.find("Sprite: Cucco (0x0B)"), std::string::npos);
}

TEST_F(RegisteredSpritePreviewTest,
       SelectedSheetsAndLiveSessionEditsRefreshPreview) {
  Select(0xA7);
  ASSERT_TRUE(
      data_.sheet_store.WriteSheet(0x95, std::vector<uint8_t>(4096, 4)).ok());
  SpriteEditorPreviewTestPeer::SetSheet(*editor_, 4, 0x95);
  Draw();
  EXPECT_EQ(SpriteEditorPreviewTestPeer::Sheet(*editor_, 4), 0x95);
  EXPECT_TRUE(
      HasPixel(SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_), 4));
  ASSERT_TRUE(
      data_.sheet_store.WriteSheet(0x95, std::vector<uint8_t>(4096, 5)).ok());
  Draw();
  EXPECT_TRUE(
      HasPixel(SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_), 5));
  EXPECT_FALSE(
      HasPixel(SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_), 4));
  zelda3::GameData second;
  FillGraphics(second, 6);
  editor_->SetGameData(&second);
  Draw();
  EXPECT_TRUE(
      HasPixel(SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_), 6));
  editor_->SetGameData(&data_);
}

TEST_F(RegisteredSpritePreviewTest,
       PaletteOnlyEditsRefreshPreviewWithoutSheetChanges) {
  auto& palettes = gfx::PaletteManager::Get();
  palettes.Initialize(&data_);
  Select(0xA7);
  auto& bitmap = SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_);
  const auto sheet_revision = data_.sheet_store.Revision(0x92);
  const auto pixels = bitmap.vector();
  ASSERT_GT(bitmap.palette().size(), 18u);
  const auto before = bitmap.palette()[18].snes();
  ASSERT_TRUE(
      palettes
          .SetColor("global_sprites", 1, 2, gfx::SnesColor(uint16_t{0x001F}))
          .ok());
  Draw();
  EXPECT_EQ(bitmap.vector(), pixels);
  EXPECT_EQ(data_.sheet_store.Revision(0x92), sheet_revision);
  EXPECT_NE(bitmap.palette()[18].snes(), before);
  EXPECT_EQ(bitmap.palette()[18].snes(), 0x001F);
  SpriteEditorPreviewTestPeer::CreateOracleFrame(*editor_);
  Draw("sprite.custom_editor");
  ASSERT_TRUE(
      palettes
          .SetColor("global_sprites", 1, 2, gfx::SnesColor(uint16_t{0x03E0}))
          .ok());
  Draw("sprite.custom_editor");
  EXPECT_EQ(
      SpriteEditorPreviewTestPeer::CustomBitmap(*editor_).palette()[18].snes(),
      0x03E0);
}

TEST_F(RegisteredSpritePreviewTest,
       UnavailableGraphicsAndBlankArtHaveDistinctStatus) {
  Select(0xA7);
  data_.sheet_store.Clear();
  Draw();
  EXPECT_NE(log_.find("Preview unavailable: Graphics sheet"),
            std::string::npos);
  EXPECT_EQ(log_.find("No static OAM layout"), std::string::npos);
  EXPECT_FALSE(
      HasPixel(SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_), 2));
  data_.graphics_buffer.assign(223 * 4096, 0);
  data_.sheet_store.MarkAllSheetsChanged();
  Draw();
  EXPECT_NE(log_.find("no visible pixels for this layout"), std::string::npos);
  EXPECT_EQ(log_.find("Preview unavailable"), std::string::npos);
}

TEST_F(RegisteredSpritePreviewTest,
       OracleOverridesStayProjectLocalAndExternalArtIsExplicit) {
  ASSERT_TRUE(
      project_.hack_manifest
          .LoadFromString(
              R"({"manifest_version":2,"hack_name":"Oracle of Secrets"})")
          .ok());
  deps_.project = &project_;
  editor_->SetDependencies(deps_);
  Select(0xB1);
  EXPECT_NE(log_.find("requires external graphics "
                      "(Data/graphics/enemies/puffstool_4bpp.4bpp)"),
            std::string::npos);
  Select(0x71);
  EXPECT_NE(log_.find("Sprite: Leever (0x71)"), std::string::npos);
  EXPECT_TRUE(
      HasPixel(SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_), 2));
  Select(0x88);
  EXPECT_NE(log_.find("requires external graphics (Bosses/manhandla.bin)"),
            std::string::npos);
  EXPECT_EQ(log_.find("Sprite: Uncle"), std::string::npos);
  deps_.project = nullptr;
  editor_->SetDependencies(deps_);
  Select(0xB1);
  EXPECT_NE(log_.find("No static OAM layout for sprite $B1"),
            std::string::npos);
  EXPECT_EQ(log_.find("Puffstool"), std::string::npos);
}

TEST_F(RegisteredSpritePreviewTest,
       CustomOracleFrameUsesRegisteredCanvasWithoutBlanketWarning) {
  SpriteEditorPreviewTestPeer::CreateOracleFrame(*editor_);
  Draw("sprite.custom_editor");
  Draw("sprite.custom_editor");
  EXPECT_TRUE(HasPixel(SpriteEditorPreviewTestPeer::CustomBitmap(*editor_), 2));
  EXPECT_EQ(log_.find("Experimental static preview"), std::string::npos);
  EXPECT_EQ(log_.find("Preview unavailable"), std::string::npos);
}

TEST_F(RegisteredSpritePreviewTest,
       BoundRawRom4bppPixelsRenderThroughTheRegisteredCustomCanvas) {
  snes_tile8 tile{};
  std::fill_n(tile.data, 64, 9);
  const auto encoded = gfx::PackBppTile(tile, 4);
  std::vector<uint8_t> raw;
  for (int i = 0; i < 64; ++i)
    raw.insert(raw.end(), encoded.begin(), encoded.end());
  ASSERT_TRUE(rom_.WriteVector(0x1F0000, raw).ok());
  ASSERT_TRUE(editor_->CreateSpriteAssetFromVanilla(0xA7).ok());
  ASSERT_TRUE(
      editor_->SetSpriteGraphicsSource(4, {"raw_rom", "", 0x1F0000, 4}).ok());
  Draw("sprite.custom_editor");
  Draw("sprite.custom_editor");
  EXPECT_TRUE(HasPixel(SpriteEditorPreviewTestPeer::CustomBitmap(*editor_), 9));
  EXPECT_FALSE(
      HasPixel(SpriteEditorPreviewTestPeer::CustomBitmap(*editor_), 2));
  const auto before = SpriteEditorPreviewTestPeer::ExternalSheet(*editor_, 4)
                          .palette()[9]
                          .snes();
  auto binding = *editor_->current_sprite_binding();
  binding.palette_rows[0] = {"global_sprites", 3};
  ASSERT_TRUE(
      editor_->SetSpriteGraphics(binding.sheets, binding.palette_rows).ok());
  Draw("sprite.custom_editor");
  EXPECT_NE(SpriteEditorPreviewTestPeer::ExternalSheet(*editor_, 4)
                .palette()[9]
                .snes(),
            before);
  EXPECT_EQ(SpriteEditorPreviewTestPeer::ExternalSheet(*editor_, 4)
                .palette()[9]
                .snes(),
            data_.palette_groups.global_sprites.palette_ref(3)[9].snes());
  ASSERT_TRUE(editor_->Undo().ok());  // Palette binding.
  ASSERT_TRUE(editor_->Undo().ok());
  Draw("sprite.custom_editor");
  EXPECT_TRUE(HasPixel(SpriteEditorPreviewTestPeer::CustomBitmap(*editor_), 2));
  EXPECT_FALSE(
      HasPixel(SpriteEditorPreviewTestPeer::CustomBitmap(*editor_), 9));
  ASSERT_TRUE(editor_->Redo().ok());
  Draw("sprite.custom_editor");
  EXPECT_TRUE(HasPixel(SpriteEditorPreviewTestPeer::CustomBitmap(*editor_), 9));
  // The same frame slots still refer to ordinary sheets in the vanilla view.
  Select(0xA7);
  EXPECT_TRUE(
      HasPixel(SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_), 2));
  EXPECT_FALSE(
      HasPixel(SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_), 9));
  EXPECT_EQ(SpriteEditorPreviewTestPeer::Sheet(*editor_, 4), 0x92);
}

TEST(SpriteFrameStepTest, ClampsToLastFrame) {
  EXPECT_EQ(internal::StepFrameIndex(0, 1, 3), 1);
  EXPECT_EQ(internal::StepFrameIndex(1, 1, 3), 2);
  EXPECT_EQ(internal::StepFrameIndex(2, 1, 3), 2);
  EXPECT_EQ(internal::StepFrameIndex(0, 1, 1), 0);
}

TEST(SpriteFrameStepTest, ClampsToFirstFrame) {
  EXPECT_EQ(internal::StepFrameIndex(1, -1, 3), 0);
  EXPECT_EQ(internal::StepFrameIndex(0, -1, 3), 0);
  // A stale -1 (sprite without frames earlier) lands on the first frame.
  EXPECT_EQ(internal::StepFrameIndex(-1, 1, 3), 0);
}

TEST(SpriteFrameStepTest, NoFramesLeavesIndexAlone) {
  EXPECT_EQ(internal::StepFrameIndex(0, 1, 0), 0);
  EXPECT_EQ(internal::StepFrameIndex(-1, 1, 0), -1);
}

TEST_F(RegisteredSpritePreviewTest,
       HoverDetailsDefaultOffAndRoomPaletteChangeRefreshesBothPreviews) {
  EXPECT_FALSE(editor_->show_hover_details());
  EXPECT_FALSE(gui::TileSelectorWidget::ShouldShowHoverTooltip(
      editor_->show_hover_details(), /*alt_held=*/false));
  EXPECT_TRUE(gui::TileSelectorWidget::ShouldShowHoverTooltip(
      editor_->show_hover_details(), /*alt_held=*/true));

  // Configure room 0 (palette 0 -> red) and room 1 (palette 1 -> green).
  std::vector<uint8_t> rom_bytes = rom_.vector();
  rom_bytes[zelda3::kRoomHeaderPointer] = 0x00;
  rom_bytes[zelda3::kRoomHeaderPointer + 1] = 0x80;
  rom_bytes[zelda3::kRoomHeaderPointer + 2] = 0x02;
  rom_bytes[zelda3::kRoomHeaderPointerBank] = 0x02;
  // Room header table at PC 0x10000 ($02:8000): room 0 -> $9000, room 1 -> $9020.
  rom_bytes[0x10000] = 0x00;
  rom_bytes[0x10001] = 0x90;
  rom_bytes[0x10002] = 0x20;
  rom_bytes[0x10003] = 0x90;
  rom_bytes[0x11001] = 0x00;  // Room 0 palette set 0
  rom_bytes[0x11021] = 0x01;  // Room 1 palette set 1
  ASSERT_TRUE(rom_.LoadFromData(rom_bytes).ok());

  gfx::SnesPalette red_pal, green_pal;
  for (int i = 0; i < 16; ++i) {
    red_pal.AddColor(gfx::SnesColor(uint16_t{0x001F}));
    green_pal.AddColor(gfx::SnesColor(uint16_t{0x03E0}));
  }
  data_.palette_groups.sprites_aux1.clear();
  data_.palette_groups.sprites_aux1.AddPalette(red_pal);
  data_.palette_groups.sprites_aux1.AddPalette(green_pal);
  data_.paletteset_ids[0] = {0, 0, 0, 0};
  data_.paletteset_ids[1] = {0, 1, 0, 0};

  Select(0xA7);
  SpriteEditorPreviewTestPeer::SetRoomPalette(*editor_, 0, true);
  Draw();
  ASSERT_GT(
      SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_).palette().size(),
      2u);
  EXPECT_EQ(
      SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_).palette()[2].snes(),
      0x001F);

  // Switching room while room palette is enabled must refresh the preview
  // palette immediately without needing any sheet edits.
  SpriteEditorPreviewTestPeer::SetRoomPalette(*editor_, 1, true);
  Draw();
  EXPECT_EQ(
      SpriteEditorPreviewTestPeer::VanillaBitmap(*editor_).palette()[2].snes(),
      0x03E0);
  EXPECT_FALSE(SpriteEditorPreviewTestPeer::VanillaNeedsUpdate(*editor_));

  // Drawing both Vanilla and Custom in the same loop must keep both synced
  // without infinite needs_update ping-pong.
  SpriteEditorPreviewTestPeer::CreateOracleFrame(*editor_);
  Draw("sprite.custom_editor");
  EXPECT_FALSE(SpriteEditorPreviewTestPeer::PreviewNeedsUpdate(*editor_));
  Draw("sprite.vanilla_editor");
  EXPECT_FALSE(SpriteEditorPreviewTestPeer::VanillaNeedsUpdate(*editor_));
  Draw("sprite.custom_editor");
  EXPECT_FALSE(SpriteEditorPreviewTestPeer::PreviewNeedsUpdate(*editor_));
  EXPECT_NE(log_.find("Hover Details"), std::string::npos);
}

TEST(SpriteEditorNullSafetyTest,
     HandlesNullRomBehaviorAnimationNegOneAndExternalGraphicReset) {
  auto* prev_ctx = ImGui::GetCurrentContext();
  auto* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1200, 900);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  WorkspaceWindowManager windows;
  EditorDependencies deps;
  deps.window_manager = &windows;
  SpriteEditor editor;  // Rom* is nullptr, GameData* is nullptr.
  editor.SetDependencies(deps);
  editor.Initialize();

  SpriteEditorPreviewTestPeer::AddInvalidBehaviorAction(editor);

  ImGui::NewFrame();
  ImGui::SetNextWindowSize(ImVec2(1000, 800));
  ImGui::Begin("NullSafetyHost");
  SpriteEditorPreviewTestPeer::DrawSpritesList(editor);
  SpriteEditorPreviewTestPeer::DrawBehaviorPanel(editor);
  if (auto* custom_panel = windows.GetWindowContent("sprite.custom_editor")) {
    custom_panel->Draw(nullptr);
  }
  if (auto* vanilla_panel = windows.GetWindowContent("sprite.vanilla_editor")) {
    vanilla_panel->Draw(nullptr);
  }
  ImGui::End();
  ImGui::Render();

  EXPECT_EQ(editor.rom(), nullptr);
  ImGui::DestroyContext(ctx);
  ImGui::SetCurrentContext(prev_ctx);
}

}  // namespace
}  // namespace yaze::editor
