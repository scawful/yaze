#ifndef YAZE_TEST_UNIT_EDITOR_AUTHORING_SAVE_WORKFLOW_TEST_SUPPORT_H_
#define YAZE_TEST_UNIT_EDITOR_AUTHORING_SAVE_WORKFLOW_TEST_SUPPORT_H_

// Product save/reopen for a disposable Oracle ROM and project.
//
// SaveAsPopupTest drives the Save As popup with subsystem serialization turned
// off. That proves destination and session handling. The cases here leave the
// project save flags in place, edit through the editor undo stack, and commit
// with EditorManager::SaveRom / SaveRomAs.

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/minecart_track_source.h"
#include "app/editor/dungeon/ui/window/minecart_track_editor_panel.h"
#include "app/editor/dungeon/ui/window/object_tile_editor_panel.h"
#include "app/editor/dungeon/ui/window/room_tag_editor_panel.h"
#include "app/editor/editor_manager.h"
#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/palette_pixel_command.h"
#include "app/editor/graphics/pixel_clipboard.h"
#include "app/editor/graphics/screen_editor.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/editor/message/message_editor.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/overworld_graphics_context.h"
#include "app/editor/overworld/ui/navigation/overworld_sidebar.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/overworld/ui/tiles/overworld_sheet_preview.h"
#include "app/editor/shell/feedback/popup_manager.h"
#include "app/editor/sprite/sprite_editor.h"
#include "app/gfx/backend/null_renderer.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/background_renderer.h"
#include "core/features.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/gfx_sheet_source.h"
#include "core/hack_manifest.h"
#include "editor_test_support.h"
#include "framework/rom_save_fault.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "nlohmann/json.hpp"
#include "oracle_rom_fixture.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/snes.h"
#include "test_utils.h"
#include "testing.h"
#include "unique_temp_path.h"
#include "util/indexed_png.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/graphics/resolved_graphics_context.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/resource_labels.h"
#include "zelda3/zelda3_labels.h"

namespace yaze::editor {

class AuthoringSaveWorkflowTestPeer {
 public:
  static const std::vector<MessageData>& ExpandedMessages(
      const MessageEditor& editor) {
    return editor.expanded_messages_;
  }

  static RoomTagEditorPanel* RoomTags(DungeonEditorV2& editor) {
    return editor.room_tag_editor_panel_;
  }
  static ObjectTileEditorPanel* OpenObjectTiles(DungeonEditorV2& editor,
                                                int room_id, int id) {
    zelda3::RoomObject object(id, 0, 0, 0, 0);
    const auto status = editor.OpenObjectTileEditorForObject(room_id, object);
    EXPECT_TRUE(status.ok()) << status;
    return status.ok() ? editor.object_tile_editor_panel_ : nullptr;
  }
  static void PublishFirstWallTile(ObjectTileEditorPanel& panel) {
    auto& cell = panel.current_layout_.cells.front();
    cell.tile_info.id_ ^= 0x10;
    cell.modified = true;
    panel.ApplyChanges();
    if (panel.pending_shared_confirmation_)
      panel.ApplyChanges(false);
    EXPECT_FALSE(panel.HasUnappliedChanges()) << panel.action_status_message_;
  }

  static void SelectMapFloor(ScreenEditor& editor, int dungeon, int floor) {
    editor.selected_dungeon = dungeon;
    editor.floor_number = floor;
    editor.select_floor_tab_ = true;
  }
  static void DrawMapTabs(ScreenEditor& editor) {
    editor.DrawDungeonMapsTabs();
  }
  static ScreenSnapshot MapSnapshot(const ScreenEditor& editor) {
    return editor.CaptureDungeonMapSnapshot();
  }

  static absl::Status OpenScreenGraphics(ScreenEditor& editor) {
    editor.selected_tile8_ = 64;
    return editor.OpenDungeonMapTileGraphics();
  }
  static absl::Status OpenSpriteGraphics(SpriteEditor& editor) {
    editor.current_frame_ = 0;
    editor.selected_tile_index_ = 0;
    return editor.OpenSelectedOamGraphics();
  }
  static void OpenObjectGraphics(DungeonEditorV2& editor, int room_id,
                                 const zelda3::RoomObject& object) {
    editor.OpenGraphicsEditorForObject(room_id, object);
  }

  static absl::Status LoadDungeonRoom(DungeonEditorV2& editor, int room_id) {
    return editor.room_loader_.LoadRoom(room_id, editor.rooms_[room_id]);
  }

  static void SynchronizePatternAssets(DungeonEditorV2& editor) {
    editor.SynchronizeCustomObjectAssets();
  }

  static GfxGroupEditor& MainGroups(GraphicsEditor& editor) {
    return *editor.gfx_group_panel_;
  }
  static GfxGroupEditor& MainGroups(OverworldEditor& editor) {
    return editor.gfx_group_editor_;
  }
  static void DrawRoomUsage(GraphicsEditor& editor) {
    editor.usage_preview_view_->Draw();
  }
  static std::array<uint8_t, 16> RoomUsageBlocks(GraphicsEditor& editor,
                                                 int room_id) {
    return editor.usage_preview_view_->room_blocks_.at(room_id);
  }

  static usage_preview::PreviewImage RoomUsageImage(GraphicsEditor& editor) {
    return editor.usage_preview_view_->room_preview_.Snapshot();
  }
  static std::vector<usage_preview::RoomTileReference> RoomUsageReferences(
      GraphicsEditor& editor) {
    return editor.usage_preview_view_->room_preview_.tile_references();
  }
  static std::string RoomUsageContextLabel(GraphicsEditor& editor, int room) {
    const auto& contexts = editor.usage_preview_view_->live_rooms_;
    const auto found = contexts.find(room);
    return usage_preview::RoomContextLabel(
        found == contexts.end() ? nullptr : &found->second);
  }

  static void ChooseRoomUsage(GraphicsEditor& editor, int room_id) {
    auto& view = *editor.usage_preview_view_;
    const auto found = std::find(view.rooms_for_sheet_.begin(),
                                 view.rooms_for_sheet_.end(), room_id);
    ASSERT_NE(found, view.rooms_for_sheet_.end());
    view.room_choice_ = static_cast<int>(found - view.rooms_for_sheet_.begin());
    view.dirty_ = true;
  }

  static void MarkPendingOverworldScratch(OverworldEditor& editor,
                                          const std::filesystem::path& path) {
    editor.scratch_path_ = path;
    editor.scratch_space_dirty_ = true;
  }
  static GraphicsEditorState& GraphicsState(GraphicsEditor& editor) {
    return editor.state_;
  }
  static absl::Status ApplyCatalogArt(GraphicsEditor& editor,
                                      CatalogTileBrowserState& browser) {
    return ApplyCatalogArtToObject(browser, editor.state_,
                                   editor.undo_manager_);
  }

  static void PaintGraphicsPixel(GraphicsEditor& editor, int x, int y,
                                 uint8_t color, bool finish = true) {
    editor.state_.current_color_index = color;
    auto& panel = *editor.pixel_editor_panel_;
    panel.BeginStroke();
    panel.ApplyPencil(x, y);
    if (finish)
      panel.EndStroke();
  }

  static void EndGraphicsStroke(GraphicsEditor& editor) {
    editor.pixel_editor_panel_->EndStroke();
  }

  static void DrawGraphics(GraphicsEditor& editor) {
    EXPECT_OK(editor.pixel_editor_panel_->Update());
  }
  static bool HasActiveGraphicsStroke(const GraphicsEditor& editor) {
    return editor.pixel_editor_panel_->HasActiveStroke();
  }

  static ImVec2 GraphicsCanvasOrigin(const GraphicsEditor& editor) {
    return editor.pixel_editor_panel_->canvas_.zero_point();
  }

  static SheetColors GraphicsSheetColors(const GraphicsEditor& editor) {
    return editor.pixel_editor_panel_->CurrentSheetColors();
  }

  static void DrawGraphicsPalette(GraphicsEditor& editor) {
    editor.pixel_editor_panel_->DrawColorPicker();
  }

  static gfx::Bitmap& GraphicsDisplay(GraphicsEditor& editor) {
    return editor.pixel_editor_panel_->DisplaySheet();
  }

  static void DrawUsage(GraphicsEditor& editor) {
    editor.usage_preview_view_->Draw();
  }

  static absl::StatusOr<MinecartTrackEditorPanel*> MinecartPanel(
      DungeonEditorV2& editor) {
    const auto status = editor.EnsureMinecartTrackEditorPanel();
    if (!status.ok())
      return status;
    return editor.minecart_track_editor_panel_;
  }

  static DungeonCanvasViewer* Viewer(DungeonEditorV2& editor, int room_id) {
    return editor.GetViewerForRoom(room_id);
  }

  static void ActivateDungeonRoom(DungeonEditorV2& editor, int room) {
    editor.current_room_id_ = room;
    editor.SyncPanelsToRoom(room);
  }

  static void SelectDungeonRoom(DungeonEditorV2& editor, int room) {
    editor.OnRoomSelected(room);
  }

  static void SelectDungeonEntrance(DungeonEditorV2& editor, int slot) {
    editor.OnEntranceSelected(slot);
  }
  static void PreviewDungeonEntrance(DungeonEditorV2& editor, int slot) {
    editor.SetGraphicsPreviewEntrance(slot);
  }

  static absl::Status EditAreaGraphics(OverworldEditor& editor, int map_id,
                                       int group) {
    return editor.ApplyOverworldPropertyEdit(
        {map_id, OverworldPropertyField::kAreaGraphics, 0, group});
  }

  static EditingMode EditingModeOf(OverworldEditor& editor) {
    return editor.current_mode;
  }

  static void DrawToolbar(OverworldEditor& editor) {
    editor.toolbar_->Draw(
        editor.current_world_, editor.current_map_, editor.current_map_lock_,
        editor.current_mode, editor.entity_edit_mode_,
        editor.dependencies_.window_manager, editor.rom_, &editor.overworld_,
        editor.dependencies_.project, editor.game_state_, [&]() {
          editor.sidebar_->DrawQuickProperties(
              editor.current_map_, editor.current_map_lock_,
              editor.dependencies_.project, true);
        });
  }

  static OverworldToolbar& ToolbarOf(OverworldEditor& editor) {
    return *editor.toolbar_;
  }

  static void DrawAnnotationControls(OverworldEditor& editor) {
    editor.canvas_renderer_->annotation_tool().DrawControls(
        /*interactive=*/true, /*include_toggles=*/false);
  }

  static void DrawOverworldCanvas(OverworldEditor& editor) {
    editor.DrawOverworldCanvas();
  }

  static absl::Status DrawAreaGraphics(OverworldEditor& editor) {
    return editor.canvas_renderer_->DrawAreaGraphics();
  }

  static const gfx::Bitmap* CurrentAreaGraphicsBitmap(
      const OverworldEditor& editor, int map_id) {
    const auto it = editor.current_graphics_set_.find(map_id);
    return it != editor.current_graphics_set_.end() ? it->second.get()
                                                    : nullptr;
  }

  static absl::Status DrawOverworld(OverworldEditor& editor) {
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::NewFrame();
    ImGui::Begin("AuthoringOverworldHost");
    const auto result = editor.Update();
    ImGui::End();
    ImGui::Render();
    return result;
  }

  static std::string DrawBackgroundColorPicker(OverworldEditor& editor,
                                               int map_id) {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(700, 600), ImGuiCond_Always);
    ImGui::Begin("AreaBackgroundPickerTest", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    ImGui::LogToBuffer();
    bool visible = true;
    editor.map_properties_system_->DrawCustomBackgroundColorEditor(map_id,
                                                                   visible);
    const std::string text(ImGui::GetCurrentContext()->LogBuffer.c_str());
    ImGui::LogFinish();
    ImGui::End();
    ImGui::Render();
    return text;
  }

  static absl::Status EditAreaPalette(OverworldEditor& editor, int map_id,
                                      int value) {
    return editor.ApplyOverworldPropertyEdit(
        {map_id, OverworldPropertyField::kAreaPalette, 0, value});
  }

  static absl::Status EditProperty(OverworldEditor& editor,
                                   const OverworldPropertyEdit& edit) {
    return editor.ApplyOverworldPropertyEdit(edit);
  }

  static absl::Status EditAreaSize(OverworldEditor& editor, int map_id,
                                   zelda3::AreaSizeEnum size) {
    return editor.ApplyOverworldPropertyEdit(
        {map_id, OverworldPropertyField::kAreaSize, 0, static_cast<int>(size)});
  }

  struct PaintedTile {
    int x = 0;
    int y = 0;
    uint16_t original = 0;
    uint16_t edited = 0;
  };

  // One light-world tile through the paint undo action the canvas uses.
  static PaintedTile PaintTile(OverworldEditor& editor, int x, int y) {
    auto& overworld = editor.overworld();
    overworld.set_current_world(0);
    overworld.set_current_map(0);
    PaintedTile painted;
    painted.x = x;
    painted.y = y;
    painted.original = overworld.GetTile(x, y);
    const uint16_t neighbor = overworld.GetTile(x + 1, y);
    painted.edited = neighbor != painted.original
                         ? neighbor
                         : static_cast<uint16_t>(painted.original == 0
                                                     ? 1
                                                     : painted.original - 1);
    overworld.SetTile(x, y, painted.edited);
    editor.CreateUndoPoint(0, 0, x, y, painted.original);
    editor.FinalizePaintOperation();
    return painted;
  }

  static uint16_t TileAt(OverworldEditor& editor, int x, int y) {
    editor.overworld().set_current_world(0);
    editor.overworld().set_current_map(0);
    return editor.overworld().GetTile(x, y);
  }

  // Exercise the production canvas paste handler with headless ImGui input.
  static absl::Status PastePattern(OverworldEditor& editor, int x, int y,
                                   const TileBrush& brush, int map_id = 0) {
    editor.SelectMapForEditing(map_id, /*respect_pin=*/false);
    auto& canvas = editor.ow_map_canvas_;
    canvas.set_global_scale(1.0f);
    canvas.set_scrolling(ImVec2(-x * 16.0f, -y * 16.0f));
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    absl::Status result =
        absl::FailedPreconditionError("Paste was not invoked");
    for (int frame = 0; frame < 3; ++frame) {
      const auto origin = canvas.zero_point();
      ImGui::GetIO().AddMousePosEvent(frame < 2 ? -100.0f : origin.x + 8.0f,
                                      frame < 2 ? -100.0f : origin.y + 8.0f);
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(40, 40), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(400, 400), ImGuiCond_Always);
      ImGui::Begin("AuthoringPasteHost", nullptr,
                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoResize);
      canvas.DrawBackground(ImVec2(256, 256));
      if (frame == 2) {
        result = editor.tile_painting_->PasteBrush(brush);
      }
      ImGui::End();
      ImGui::Render();
    }
    return result;
  }

  static absl::Status EditBeginningMusic(OverworldEditor& editor, int map_id,
                                         int value) {
    return editor.ApplyOverworldPropertyEdit(
        {map_id, OverworldPropertyField::kMusic, 0, value});
  }
};

namespace authoring_save_workflow_test_support {

constexpr const char* kAuthoringFixtureRootEnv =
    "YAZE_TEST_AUTHORING_ORACLE_ROOT";

struct AuthoringFixturePaths {
  std::string rom;
  std::string vanilla;
  std::string project;
  std::string manifest;
  std::string collision;
  std::string tracks;
};

inline absl::StatusOr<AuthoringFixturePaths> ResolveAuthoringFixturePaths(
    const char* root_override) {
  if (root_override != nullptr && *root_override == '\0') {
    return absl::InvalidArgumentError(
        absl::StrCat(kAuthoringFixtureRootEnv, " must not be empty"));
  }
  const std::filesystem::path root =
      root_override != nullptr ? root_override
                               : "/Users/scawful/src/hobby/oracle-of-secrets";
  AuthoringFixturePaths paths{
      (root / "Roms/oos168.sfc").string(),
      (root / "Roms/alttp_vanilla.sfc").string(),
      (root / "Oracle-of-Secrets.yaze").string(),
      (root / "Roms/hack_manifest.json").string(),
      (root / "Data/dungeons/custom_collision.json").string(),
      (root / "Sprites/Objects/data/minecart_tracks.asm").string()};
  std::vector<std::string> required = {paths.rom, paths.project, paths.manifest,
                                       paths.collision};
  if (root_override != nullptr) {
    required.push_back(paths.vanilla);
  }
  for (const auto& path : required) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) {
      return absl::NotFoundError(
          absl::StrCat("Oracle authoring fixture file is unavailable: ", path));
    }
  }
  return paths;
}

constexpr int kOverworldMap = 48;
constexpr int kDungeonRoom = 5;

struct ScopedImGuiContext {
  ImGuiContext* ctx = nullptr;
  ScopedImGuiContext() {
    ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280, 720);
    io.DeltaTime = 1.0f / 60.0f;
    io.IniFilename = nullptr;
  }
  ~ScopedImGuiContext() { ImGui::DestroyContext(ctx); }
};

inline std::vector<uint8_t> ReadFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(input),
                              std::istreambuf_iterator<char>());
}

inline void ReplaceAssignment(std::string* text, std::string_view key,
                              std::string_view value) {
  const std::string prefix = std::string(key) + "=";
  const auto pos = text->find(prefix);
  ASSERT_NE(pos, std::string::npos) << prefix;
  const auto end = text->find('\n', pos);
  ASSERT_NE(end, std::string::npos) << prefix;
  text->replace(pos, end - pos, prefix + std::string(value));
}

inline void ExpectRangeEqual(const std::vector<uint8_t>& before,
                             const std::vector<uint8_t>& after, int start,
                             int length, std::string_view label) {
  ASSERT_GE(start, 0) << label;
  ASSERT_LE(static_cast<size_t>(start + length), before.size()) << label;
  EXPECT_TRUE(std::equal(before.begin() + start,
                         before.begin() + start + length,
                         after.begin() + start))
      << label;
}

inline bool IsProtectionRefusal(const absl::Status& status) {
  if (absl::IsPermissionDenied(status)) {
    return true;
  }
  if (!absl::IsCancelled(status)) {
    return false;
  }
  const absl::string_view message = status.message();
  return message.find("conflict") != absl::string_view::npos ||
         message.find("Write conflict") != absl::string_view::npos;
}

inline void ExpectProtectedRegionsMatch(
    const std::vector<uint8_t>& before, const std::vector<uint8_t>& after,
    const std::vector<core::ProtectedRegion>& regions) {
  ASSERT_FALSE(regions.empty());
  ASSERT_EQ(before.size(), after.size());
  for (const auto& region : regions) {
    const uint32_t start = SnesToPc(region.start);
    const uint32_t end = SnesToPc(region.end);
    ASSERT_LT(start, end) << region.module;
    ASSERT_LE(static_cast<size_t>(end), before.size()) << region.module;
    EXPECT_TRUE(std::equal(before.begin() + start, before.begin() + end,
                           after.begin() + start))
        << region.module << " SNES " << absl::StrFormat("%06x", region.start);
  }
}

struct DisposableOracleProject {
  std::filesystem::path root;
  std::filesystem::path rom;
  std::filesystem::path project;
  std::string shared_hash;
  std::string source_hash;
};

struct GoronSessionEdits {
  int sheet_id = -1;
  std::vector<uint8_t> sheet_pixels;
  std::vector<uint8_t> copied_room_objects;
};

class AuthoringSaveWorkflowTest : public ::testing::Test {
 protected:
  void SetUp() override {
    original_custom_state_ = zelda3::CustomObjectManager::Get().SnapshotState();
    original_custom_context_ =
        zelda3::CustomObjectManager::Get().active_runtime_context_id();
    original_flags_ = core::FeatureFlags::get();
    // NullRenderer cannot fulfill texture uploads. Do not retry work whose
    // Bitmap owners belonged to a previous application fixture.
    gfx::Arena::Get().ClearTextureQueue();
    const char* fixture_root = std::getenv(kAuthoringFixtureRootEnv);
    const auto paths = ResolveAuthoringFixturePaths(fixture_root);
    if (!paths.ok()) {
      if (fixture_root != nullptr) {
        FAIL() << paths.status();
      }
      GTEST_SKIP() << paths.status();
    }
    kSharedRom = paths->rom;
    kSharedProject = paths->project;
    kSharedManifest = paths->manifest;
    kSharedCollision = paths->collision;
    kSharedTrackSource = paths->tracks;
  }

  void TearDown() override {
    gfx::Arena::Get().ClearTextureQueue();
    manager_.reset();
    auto& custom = zelda3::CustomObjectManager::Get();
    if (original_custom_context_) {
      custom.ActivateRuntimeContext(*original_custom_context_,
                                    original_custom_state_);
    } else {
      custom.ActivateStandaloneContext();
      custom.RestoreState(original_custom_state_);
    }
    gfx::Arena::Get().ClearTextureQueue();
    core::FeatureFlags::get() = original_flags_;
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
    if (!root_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(root_, ec);
    }
  }

  DisposableOracleProject CopyProjectFrom(
      const char* name, const std::filesystem::path& rom_source,
      const std::filesystem::path& project_source,
      const std::filesystem::path& manifest_source,
      const std::filesystem::path& collision_source) {
    root_ = test::UniqueTempPath(name);
    std::filesystem::create_directories(root_ / "Backups");
    DisposableOracleProject fixture;
    fixture.root = root_;
    fixture.rom = root_ / "oos168.sfc";
    fixture.project = root_ / "authoring.yaze";
    std::filesystem::copy_file(rom_source, fixture.rom);
    std::filesystem::copy_file(manifest_source, root_ / "hack_manifest.json");
    std::filesystem::copy_file(collision_source,
                               root_ / "custom_collision.json");
    std::ifstream input(project_source);
    std::string text((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
    ReplaceAssignment(&text, "rom_filename", "oos168.sfc");
    ReplaceAssignment(&text, "hack_manifest_file", "hack_manifest.json");
    ReplaceAssignment(&text, "custom_collision_json", "custom_collision.json");
    ReplaceAssignment(&text, "symbols_filename", "");
    ReplaceAssignment(&text, "output_folder", ".");
    ReplaceAssignment(&text, "build_target", "patched-output.sfc");
    ReplaceAssignment(&text, "rom_backup_folder", "Backups");
    if (text.find("cutscene_shots=") != std::string::npos) {
      ReplaceAssignment(&text, "cutscene_shots", "");
    }
    if (text.find("dungeon_tile_patterns=") != std::string::npos) {
      ReplaceAssignment(&text, "dungeon_tile_patterns", "");
    }
    if (text.find("overworld_graphics_preview=") != std::string::npos) {
      ReplaceAssignment(&text, "overworld_graphics_preview", "");
    }
    ReplaceAssignment(&text, "code_folder", ".");
    ReplaceAssignment(&text, "assets_folder", ".");
    ReplaceAssignment(&text, "patches_folder", ".");
    ReplaceAssignment(&text, "custom_objects_folder", ".");
    {
      std::ofstream output(fixture.project);
      output << text;
    }
    fixture.shared_hash = util::ComputeFileSha1Hex(rom_source.string());
    fixture.source_hash = util::ComputeFileSha1Hex(fixture.rom.string());
    EXPECT_EQ(fixture.shared_hash, fixture.source_hash);
    EXPECT_FALSE(fixture.shared_hash.empty());
    return fixture;
  }

  DisposableOracleProject CopyProject(const char* name) {
    return CopyProjectFrom(name, kSharedRom, kSharedProject, kSharedManifest,
                           kSharedCollision);
  }

  // Opts a disposable project into the Tile16 layout its own ROM uses, as the
  // real project does.
  void AdmitPageTile16(const DisposableOracleProject& fixture) {
    const auto image = ReadFile(fixture.rom);
    const auto layout = rom::InspectLyraLayout(image.data(), image.size());
    if (layout.presence != rom::LyraLayoutPresence::kValid ||
        layout.revision != 5) {
      return;
    }
    project::YazeProject copy;
    ASSERT_OK(copy.Open(fixture.project.string()));
    copy.experimental_page_tile16 = true;
    copy.rom_metadata.expected_hash = fixture.source_hash;
    copy.rom_metadata.adopt_hash_on_open = true;
    ASSERT_OK(copy.Save());
  }

  void BindGraphicsSources(const DisposableOracleProject& fixture) {
    const auto directory = fixture.root / "Data/graphics";
    std::filesystem::create_directories(directory);
    const std::vector<uint8_t> pixels(4096, 0);
    nlohmann::json spec = {{"schema_version", 2},
                           {"start", "0x40D000"},
                           {"capacity", "0x3000"},
                           {"encoding", "lz2"},
                           {"sheets", nlohmann::json::array()}};
    for (int id : {0x64, 0x40, 0x43, 0x47}) {
      const auto name =
          "legacy-" + std::to_string(id) + (id == 0x64 ? ".png" : ".txt");
      if (id == 0x64) {
        auto png = util::EncodeIndexedPng(
            128, 32, pixels,
            std::vector<std::array<uint8_t, 4>>(8, {0, 0, 0, 255}));
        ASSERT_OK(png.status());
        ASSERT_OK(util::WriteBinaryFile((directory / name).string(), *png));
      } else {
        std::ofstream output(directory / name, std::ios::binary);
        output << core::GfxSheetSource::EncodeText(pixels);
      }
      spec["sheets"].push_back({{"sprite_sheet", id},
                                {"source", name},
                                {"base_sha256", std::string(64, 'a')},
                                {"identity", false},
                                {"why", "Preserved legacy fixture"}});
    }
    for (int id = 0xDF; id <= 0xE4; ++id) {
      const auto name = "global-" + std::to_string(id) + ".txt";
      std::ofstream output(directory / name, std::ios::binary);
      output << core::GfxSheetSource::EncodeText(pixels);
      output.close();
      spec["sheets"].push_back(
          {{"global_sheet", id},
           {"source", name},
           {"decoded_sha256", core::GfxSheetSource::DecodedSha256(pixels)},
           {"why", "Existing source-backed global fixture"}});
    }
    const auto text = spec.dump(2) + "\n";
    std::ofstream output(directory / "source_sprite_sheets.json",
                         std::ios::binary);
    output << text;
    output.close();
    project::YazeProject source_project;
    ASSERT_OK(source_project.Open(fixture.project.string()));
    // The shared descriptor and ROM can come from different authoring
    // revisions. Bind this disposable source-overlay fixture to its own copy.
    ASSERT_FALSE(fixture.source_hash.empty());
    source_project.rom_metadata.expected_hash = fixture.source_hash;
    source_project.graphics_sheets.source_spec =
        "Data/graphics/source_sprite_sheets.json";
    source_project.graphics_sheets.source_spec_sha1 =
        core::GfxSheetSource::SpecSha1(text);
    ASSERT_OK(source_project.Save());
  }

  void Open(const DisposableOracleProject& fixture) {
    manager_ = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager_, &renderer_);
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(manager_->OpenRomOrProject(fixture.project.string()));
    ASSERT_NE(manager_->GetCurrentProject(), nullptr);
    ASSERT_TRUE(manager_->GetCurrentProject()->hack_manifest.loaded());
    EXPECT_EQ(manager_->GetProjectRomWritePolicy(),
              project::RomWritePolicy::kBlock);
  }

  void WriteInspectionProject(const DisposableOracleProject& fixture,
                              const std::filesystem::path& destination,
                              DisposableOracleProject* inspection) {
    // A raw ROM lacks the project's revision-5 admission and asset context.
    // Keep both while leaving the original descriptor and policy intact.
    const auto source_project = ReadFile(fixture.project);
    std::string text(source_project.begin(), source_project.end());
    ReplaceAssignment(&text, "rom_filename", destination.string());
    *inspection = fixture;
    inspection->rom = destination;
    inspection->source_hash = util::ComputeFileSha1Hex(destination.string());
    ASSERT_FALSE(inspection->source_hash.empty());
    if (text.find("expected_hash=") != std::string::npos) {
      ReplaceAssignment(&text, "expected_hash", inspection->source_hash);
    }
    inspection->project = fixture.root / "saved-copy-inspection.yaze";
    {
      std::ofstream output(inspection->project);
      output << text;
      ASSERT_TRUE(output.good());
    }
    EXPECT_EQ(ReadFile(fixture.project), source_project);
  }

  void OpenSavedCopyForInspection(const DisposableOracleProject& fixture,
                                  const std::filesystem::path& destination) {
    const auto source_project = ReadFile(fixture.project);
    DisposableOracleProject inspection;
    ASSERT_NO_FATAL_FAILURE(
        WriteInspectionProject(fixture, destination, &inspection));
    manager_.reset();
    Open(inspection);
    ASSERT_NE(manager_, nullptr);
    ASSERT_NE(manager_->GetCurrentRom(), nullptr);
    EXPECT_EQ(manager_->GetCurrentRom()->filename(), destination.string());
    EXPECT_EQ(ReadFile(fixture.project), source_project);
  }

  void QualifySharedGraphicsAssignment(
      bool custom_sheets, EditorType host_type = EditorType::kDungeon);
  void QualifyMainGraphicsAssignment(bool custom_sheets);

  void QualifySpecialArea(zelda3::AreaSizeEnum size, int child, int x, int y);
  void QualifyPaletteWordRoundTrip(bool dungeon_source);
  void QualifyGoronRouteRedesign(bool floor_art, bool combined_session = false);
  void QualifyGoronRouteBuild(bool floor_art);
  void AddGoronSessionEdits(GoronSessionEdits* expected);
  void VerifyGoronSessionEdits(Rom& rom, const GoronSessionEdits& expected);
  void QualifyMinecartBuildRecovery(bool move_cart);

  // Resolve the whole bundle once per fixture, including preservation checks
  // and source assets. An explicit root never falls back to the live checkout.
  std::string kSharedRom;
  std::string kSharedProject;
  std::string kSharedManifest;
  std::string kSharedCollision;
  std::string kSharedTrackSource;

  void QualifySourcePixelRoundTrip(const DisposableOracleProject& fixture) {
    auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
    auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
    ASSERT_TRUE(state.source_context);
    ASSERT_TRUE(state.SourceTarget());
    const auto context = *state.source_context;
    const auto target = *state.SourceTarget();
    ASSERT_EQ(target.palette.size(), 8u);
    const int x = (target.tile_index % 16) * 8;
    const int y = (target.tile_index / 16) * 8;
    const int offset = y * 128 + x;
    const auto original =
        state.game_data->sheet_store.Sheet(target.sheet_id)[offset];
    const uint8_t changed = original == 1 ? 2 : 1;
    const auto before = context.render_preview();
    ASSERT_OK(before.status());
    ASSERT_FALSE(before->empty());
    const auto revision =
        state.game_data->sheet_store.Revision(target.sheet_id);
    AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, x, y, changed,
                                                      false);
    const auto painted = context.render_preview();
    ASSERT_OK(painted.status());
    EXPECT_EQ(state.game_data->sheet_store.Revision(target.sheet_id), revision);
    EXPECT_NE(painted->pixels, before->pixels);
    AuthoringSaveWorkflowTestPeer::EndGraphicsStroke(*graphics);
    ASSERT_OK(graphics->Undo());
    const auto undone = context.render_preview();
    ASSERT_OK(undone.status());
    EXPECT_EQ(undone->ToRgba(), before->ToRgba());
    ASSERT_OK(graphics->Redo());
    const auto redone = context.render_preview();
    ASSERT_OK(redone.status());
    EXPECT_EQ(redone->ToRgba(), painted->ToRgba());
    ASSERT_TRUE(context.return_to_source);
    context.return_to_source();
    const auto destination = fixture.root / "source-pixels.sfc";
    ASSERT_OK(manager_->SaveRomAs(destination.string()));
    ExpectProtectedRegionsMatch(
        ReadFile(fixture.rom), ReadFile(destination),
        manager_->GetCurrentProject()->hack_manifest.protected_regions());
    auto reopened = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*reopened, &renderer_);
    reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(reopened->OpenRomOrProject(destination.string()));
    ASSERT_OK(reopened->EnsureEditorAssetsLoaded(EditorType::kGraphics));
    auto& fresh = AuthoringSaveWorkflowTestPeer::GraphicsState(
        *reopened->GetCurrentEditorSet()->GetGraphicsEditor());
    EXPECT_EQ(fresh.game_data->sheet_store.Sheet(target.sheet_id)[offset],
              changed);
    EXPECT_FALSE(fresh.source_context);
    reopened.reset();
    EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
              fixture.source_hash);
    EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  }

  std::filesystem::path root_;
  core::FeatureFlags::Flags original_flags_{};
  zelda3::CustomObjectManager::State original_custom_state_;
  std::optional<uint64_t> original_custom_context_;
  ScopedImGuiContext imgui_;
  gfx::NullRenderer renderer_;
  std::unique_ptr<EditorManager> manager_;
};

inline std::filesystem::path ResolveOracleEditRom() {
  if (const char* root = std::getenv(kAuthoringFixtureRootEnv)) {
    const auto paths = ResolveAuthoringFixturePaths(root);
    return paths.ok() ? std::filesystem::path(paths->rom)
                      : std::filesystem::path();
  }
  const std::string discovered = test::FindOracleRomFixture();
  if (discovered.empty()) {
    return {};
  }
  std::filesystem::path path(discovered);
  // FindOracleRomFixture prefers the patched emulator ROM. Editing uses the
  // sibling base ROM that the project manifest guards.
  if (path.filename() == "oos168x.sfc") {
    const auto base = path.parent_path() / "oos168.sfc";
    if (std::filesystem::exists(base)) {
      return base;
    }
    return {};
  }
  return path;
}

inline std::string ResolveVanillaEditRom() {
  if (const char* root = std::getenv(kAuthoringFixtureRootEnv)) {
    const auto paths = ResolveAuthoringFixturePaths(root);
    return paths.ok() ? paths->vanilla : std::string();
  }
  return test::TestRomManager::GetRomPath(test::RomRole::kVanilla);
}

inline OverworldEditor* LoadedOverworld(EditorManager* manager) {
  const auto status = manager->EnsureEditorAssetsLoaded(EditorType::kOverworld);
  if (!status.ok()) {
    ADD_FAILURE() << status;
    return nullptr;  // The editor can exist with no map data after a load error.
  }
  if (manager->GetCurrentEditorSet() == nullptr) {
    return nullptr;
  }
  return manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
}

}  // namespace authoring_save_workflow_test_support
}  // namespace yaze::editor

#endif  // YAZE_TEST_UNIT_EDITOR_AUTHORING_SAVE_WORKFLOW_TEST_SUPPORT_H_
