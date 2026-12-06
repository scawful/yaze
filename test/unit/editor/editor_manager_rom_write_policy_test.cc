#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/application.h"
#include "app/editor/core/content_registry.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/dungeon_room_transfer.h"
#include "app/editor/dungeon/ui/window/overlay_manager_panel.h"
#include "app/editor/editor_manager.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/graphics_undo_actions.h"
#include "app/editor/graphics/screen_editor.h"
#include "app/editor/graphics/sheet_png_transfer.h"
#include "app/editor/layout/layout_presets.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/palette/palette_editor.h"
#include "app/editor/session_types.h"
#include "app/editor/shell/feedback/popup_manager.h"
#include "app/editor/system/session/rom_lifecycle_manager.h"
#include "app/emu/emulator.h"
#include "app/gfx/backend/null_renderer.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/color.h"
#include "app/platform/sdl_compat.h"
#include "core/features.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/native_save_receipt.h"
#include "core/project.h"
#include "core/project_editor_lock.h"
#include "core/source_artifact_publisher.h"
#include "editor_test_support.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "framework/mock_renderer.h"
#include "framework/rom_save_fault.h"
#include "gmock/gmock.h"
#include "imgui/imgui_internal.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "testing.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "util/indexed_png.h"
#include "util/json.h"
#include "util/platform_paths.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/gfx_sheet_png.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/graphics_sheet_store.h"

#include "imgui/imgui.h"

namespace yaze::editor {

class ExpandedGraphicsLoadTestPeer {
 public:
  static absl::Status ReloadEager(EditorManager& manager) {
    return manager.LoadAssets();
  }
  static absl::Status ReloadLazy(EditorManager& manager) {
    return manager.LoadAssetsLazy();
  }
  static absl::Status Replace(EditorManager& manager, Rom&& rom,
                              const std::string& filepath) {
    return manager.ReplaceActiveSessionRom(std::move(rom), filepath);
  }
};

class EditorManagerProjectSaveBindingTestPeer {
 public:
  static auto PrepareRomSave(EditorManager& manager) {
    return manager.PrepareRomSave(std::nullopt);
  }
  static RomLifecycleManager& Lifecycle(EditorManager& manager) {
    return manager.rom_lifecycle_;
  }
  static absl::StatusOr<RomLifecycleManager::ProjectEditingSaveBinding>
  CaptureBinding(EditorManager& manager, size_t session_id,
                 bool session_has_pending_rom_work) {
    manager.CaptureActiveProjectContext();
    return manager.rom_lifecycle_.CaptureProjectEditingSaveBinding(
        session_id, session_has_pending_rom_work, *manager.GetCurrentProject());
  }
  static RomLifecycleManager::ActiveProjectEditingSaveCallbacks MakeCallbacks(
      EditorManager& manager) {
    return manager.MakeActiveProjectEditingSaveCallbacks();
  }
};

class GraphicsEditorSaveStoplossTestPeer {
 public:
  // Tests place a session's sheet in the shared Arena by hand, so claim the
  // Arena for that session the way a real ROM load does.
  static void MarkSheetModified(GraphicsEditor* editor, uint16_t sheet_id) {
    gfx::Arena::Get().set_gfx_sheets_owner(editor->game_data());
    editor->state_.MarkSheetModified(sheet_id);
  }
  static GraphicsEditorState& State(GraphicsEditor* editor) {
    return editor->state_;
  }
  // Lazy-mode tests put sheets in the Arena by hand, and legacy test fixtures
  // mutate Arena bitmaps directly; keep the session's sheet store aligned with
  // the Arena sheets so GraphicsEditor save/plan sees those edits.
  static void FillStoreFromArena(GraphicsEditor* editor) {
    zelda3::GameData* data = editor->game_data();
    ASSERT_NE(data, nullptr);
    constexpr size_t kBytes = zelda3::GraphicsSheetStore::kSheetBytes;
    const auto& sheets = gfx::Arena::Get().gfx_sheets();
    if (data->graphics_buffer.size() < 223 * kBytes) {
      data->graphics_buffer.assign(223 * kBytes, 0);
    }
    const size_t sheet_count =
        std::min(sheets.size(), data->graphics_buffer.size() / kBytes);
    for (size_t i = 0; i < sheet_count; ++i) {
      if (sheets[i].is_active() && sheets[i].vector().size() == kBytes) {
        std::copy(sheets[i].vector().begin(), sheets[i].vector().end(),
                  data->graphics_buffer.begin() + i * kBytes);
      }
    }
    data->sheet_store.MarkAllSheetsChanged();
    gfx::Arena::Get().set_gfx_sheets_owner(data);
    AttachSheetStore(editor->state_, data);
  }
  static absl::Status PaintPixel(GraphicsEditor* editor, uint8_t value,
                                 uint16_t sheet_id = 0) {
    auto& state = editor->state_;
    const auto pixels = state.game_data->sheet_store.Sheet(sheet_id);
    std::vector<uint8_t> before(pixels.begin(), pixels.end());
    auto after = before;
    after[0] = value;
    auto status = CommitSheetPixels(state, sheet_id, after);
    if (!status.ok())
      return status;
    editor->undo_manager_.Push(std::make_unique<GraphicsPixelEditAction>(
        &state, MakeSheetPixelDiff(sheet_id, before, after), "Session pixel"));
    return absl::OkStatus();
  }
  // Replaces a whole sheet's decoded pixels, as a PNG import does.
  static absl::Status PaintSheet(GraphicsEditor* editor, uint16_t sheet_id,
                                 const std::vector<uint8_t>& after) {
    auto& state = editor->state_;
    const auto pixels = state.game_data->sheet_store.Sheet(sheet_id);
    std::vector<uint8_t> before(pixels.begin(), pixels.end());
    auto status = CommitSheetPixels(state, sheet_id, after);
    if (!status.ok())
      return status;
    editor->undo_manager_.Push(std::make_unique<GraphicsPixelEditAction>(
        &state, MakeSheetPixelDiff(sheet_id, before, after), "Session sheet"));
    return absl::OkStatus();
  }
  static absl::Status CaptureScratch(GraphicsEditor* editor) {
    editor->state_.SelectSheet(0);
    return editor->scratch_view_->CaptureSheet();
  }
  // Runs the real read-back check against pixels with one index changed, so
  // every sheet the save writes fails verification.
  static void ForceVerificationMismatch(GraphicsEditor* editor) {
    editor->verify_written_sheet_ =
        [](const Rom& rom, uint16_t sheet_id,
           const std::vector<uint8_t>& expected,
           const zelda3::GfxSheetPointerTables& tables) {
          std::vector<uint8_t> wrong = expected;
          wrong[0] = static_cast<uint8_t>((wrong[0] + 1) % 8);
          return VerifyWrittenSheetPixels(rom, sheet_id, wrong, tables);
        };
  }
  static void RestoreVerification(GraphicsEditor* editor) {
    editor->verify_written_sheet_ = VerifyWrittenSheetPixels;
  }
};

class ScreenEditorSaveStoplossTestPeer {
 public:
  static void EditLoadedBossRoom(ScreenEditor* editor, uint16_t room) {
    ASSERT_FALSE(editor->dungeon_maps_.empty());
    editor->SaveDungeonMapUndoState("Edit loaded dungeon boss room");
    editor->dungeon_maps_[0].boss_room = room;
    editor->CommitDungeonMapUndo();
  }
  static uint16_t LoadedBossRoom(const ScreenEditor* editor) {
    return editor->dungeon_maps_.at(0).boss_room;
  }
  static uint8_t LoadedFirstMapRoom(const ScreenEditor* editor) {
    return editor->dungeon_maps_.at(0).floor_rooms.at(0).at(0);
  }
  static void EditLoadedFirstMapRoom(ScreenEditor* editor, uint8_t room) {
    ASSERT_TRUE(editor->IsRomBackedStateValid());
    ASSERT_EQ(editor->dungeon_maps_.size(), zelda3::kNumDungeons);
    ASSERT_EQ(editor->dungeon_maps_[0].floor_rooms.size(), 1u);
    editor->selected_dungeon = 0;
    editor->floor_number = 0;
    editor->SaveDungeonMapUndoState("Edit loaded dungeon map room");
    editor->dungeon_maps_[0].floor_rooms[0][0] = room;
    editor->dungeon_maps_[0].floor_gfx[0][0] = 0;
    editor->CommitDungeonMapUndo();
  }
  static void StartUnfinishedDungeonMapEdit(ScreenEditor* editor) {
    editor->selected_dungeon = 0;
    editor->SaveDungeonMapUndoState("Unfinished dungeon map edit");
  }
  static void CancelUnfinishedDungeonMapEdit(ScreenEditor* editor) {
    editor->has_pending_dungeon_undo_ = false;
    editor->pending_dungeon_desc_.clear();
  }

  struct BitmapOwners {
    zelda3::Inventory* inventory = nullptr;
    gfx::Bitmap* inventory_bitmap = nullptr;
    gfx::Bitmap* inventory_tilesheet = nullptr;
    gfx::Bitmap* title_bg1 = nullptr;
    gfx::Bitmap* title_bg2 = nullptr;
    gfx::Bitmap* title_oam = nullptr;
    gfx::Bitmap* title_tiles8 = nullptr;
    gfx::Bitmap* title_composite = nullptr;
    gfx::Bitmap* overworld_tiles8 = nullptr;
    gfx::Bitmap* overworld_map = nullptr;
    gfx::Bitmap* sheet0 = nullptr;
    gfx::Bitmap* tile16_atlas = nullptr;
    gfx::Bitmap* tile8_atlas = nullptr;
    gfx::Bitmap* tile16_cached = nullptr;
    gfx::Bitmap* tile8_cached = nullptr;
  };

  static std::array<gui::Canvas*, 9> AllCanvases(ScreenEditor* editor) {
    return {&editor->current_tile_canvas_,   &editor->screen_canvas_,
            &editor->tilesheet_canvas_,      &editor->tilemap_canvas_,
            &editor->title_bg1_canvas_,      &editor->title_bg2_canvas_,
            &editor->title_blockset_canvas_, &editor->ow_map_canvas_,
            &editor->ow_tileset_canvas_};
  }

  static void PrimeCanvasSelection(gui::Canvas* canvas, float seed) {
    const ImVec2 point(seed, seed + 1.0f);
    canvas->mutable_points()->push_back(point);
    canvas->mutable_selected_points()->push_back(point);
    canvas->mutable_selected_tiles()->push_back(point);
    canvas->GetSelection().selected_points.push_back(point);
    canvas->GetSelection().selected_tiles.push_back(point);
    canvas->GetSelection().selected_tile_pos = point;
    canvas->GetSelection().select_rect_active = true;
    canvas->GetInteractionHandler().SetSelectedTilePosition(point);
    canvas->SetSelectedTilePos(point);
  }

  static bool HasCanvasSelectionResidue(const gui::Canvas& canvas) {
    const auto& selection = canvas.GetSelection();
    const auto& interaction = canvas.GetInteractionHandler();
    return !canvas.points().empty() || !canvas.selected_points().empty() ||
           !canvas.selected_tiles().empty() ||
           canvas.selected_tile_pos().x != -1.0f ||
           !selection.selected_points.empty() ||
           !selection.selected_tiles.empty() ||
           selection.selected_tile_pos.x != -1.0f ||
           selection.select_rect_active ||
           interaction.GetSelectedTilePosition().x != -1.0f ||
           !interaction.GetSelectedPoints().empty() ||
           !interaction.GetSelectedTiles().empty();
  }

  static void MarkDungeonMapModified(ScreenEditor* editor) {
    editor->MarkDungeonMapModified();
  }

  static void MarkDungeonMapTile16Modified(ScreenEditor* editor) {
    editor->MarkDungeonMapTile16Modified();
  }

  static void MarkTitleScreenModified(ScreenEditor* editor) {
    editor->MarkTitleScreenModified();
  }

  static void MarkOverworldMapModified(ScreenEditor* editor) {
    editor->MarkOverworldMapModified();
  }

  static void MarkOverworldMapPaletteModified(ScreenEditor* editor) {
    editor->MarkOverworldMapPaletteModified();
  }

  static void ClearPendingChanges(ScreenEditor* editor) {
    editor->pending_dungeon_map_changes_ = false;
    editor->pending_dungeon_map_tile16_changes_ = false;
    editor->pending_title_screen_changes_ = false;
    editor->pending_overworld_map_changes_ = false;
    editor->pending_overworld_map_palette_changes_ = false;
  }

  static void CommitDungeonMapEdit(ScreenEditor* editor) {
    std::array<uint8_t, zelda3::kNumRooms> rooms{};
    rooms.fill(0x0F);
    std::array<uint8_t, zelda3::kNumRooms> graphics{};
    graphics.fill(0xFF);
    editor->dungeon_maps_.emplace_back(
        0xFFFF, 1, 0,
        std::vector<std::array<uint8_t, zelda3::kNumRooms>>{rooms},
        std::vector<std::array<uint8_t, zelda3::kNumRooms>>{graphics});
    editor->dungeon_map_labels_[0].emplace_back();
    editor->selected_dungeon = 0;
    editor->SaveDungeonMapUndoState("Edit dungeon map");
    editor->dungeon_maps_[0].boss_room = 0x0123;
    editor->CommitDungeonMapUndo();
  }

  static void CommitDungeonMapTile16Edit(ScreenEditor* editor) {
    editor->selected_tile16_ = 4;
    editor->current_tile16_info = {};
    editor->SaveTile16CompUndoState("Edit dungeon-map Tile16");
    editor->current_tile16_info[0] = gfx::TileInfo(1, 0, false, false, false);
    editor->CommitTile16CompUndo();
  }

  static void PrimeRomBackedState(ScreenEditor* editor) {
    const std::vector<uint8_t> pixel{1};
    editor->dungeon_maps_.emplace_back(
        0xFFFF, 0, 0, std::vector<std::array<uint8_t, zelda3::kNumRooms>>{},
        std::vector<std::array<uint8_t, zelda3::kNumRooms>>{});
    MarkDungeonMapModified(editor);
    MarkDungeonMapTile16Modified(editor);
    MarkTitleScreenModified(editor);
    MarkOverworldMapModified(editor);
    MarkOverworldMapPaletteModified(editor);
    editor->has_pending_dungeon_undo_ = true;
    editor->has_pending_tile16_undo_ = true;
    editor->pending_dungeon_desc_ = "pending dungeon edit";
    editor->pending_tile16_desc_ = "pending Tile16 edit";
    editor->dungeon_map_labels_[0].emplace_back();
    editor->binary_gfx_loaded_ = true;
    editor->inventory_loaded_ = true;
    editor->title_screen_loaded_ = true;
    editor->ow_map_loaded_ = true;
    editor->selected_room = 7;
    editor->selected_tile16_ = 8;
    editor->selected_tile8_ = 9;
    editor->selected_dungeon = 10;
    editor->floor_number = 11;
    editor->sheets_[0] = std::make_unique<gfx::Bitmap>(1, 1, 8, pixel);
    gfx::Bitmap tile16_cached(1, 1, 8, pixel);
    gfx::Bitmap tile8_cached(1, 1, 8, pixel);
    editor->tile16_blockset_.atlas.Create(1, 1, 8, pixel);
    editor->tile8_tilemap_.atlas.Create(1, 1, 8, pixel);
    editor->tile16_blockset_.tile_info.push_back({});
    editor->tile8_tilemap_.tile_info.push_back({});
    editor->tile16_blockset_.tile_cache.CacheTile(1, tile16_cached);
    editor->tile8_tilemap_.tile_cache.CacheTile(2, tile8_cached);
    editor->inventory_->item_icons().push_back(
        zelda3::ItemIcon{1, 2, 3, 4, "stale item"});
    editor->inventory_->palette().AddColor(gfx::SnesColor(1));
    editor->inventory_->bitmap().Create(1, 1, 8, std::vector<uint8_t>{1});
    editor->inventory_->tilesheet().Create(1, 1, 8, std::vector<uint8_t>{1});
    editor->title_screen_.bg1_bitmap().Create(1, 1, 8, pixel);
    editor->title_screen_.bg2_bitmap().Create(1, 1, 8, pixel);
    editor->title_screen_.oam_bitmap().Create(1, 1, 8, pixel);
    editor->title_screen_.tiles8_bitmap().Create(1, 1, 8, pixel);
    editor->title_screen_.composite_bitmap().Create(1, 1, 8, pixel);
    editor->ow_map_screen_.tiles8_bitmap().Create(1, 1, 8, pixel);
    editor->ow_map_screen_.map_bitmap().Create(1, 1, 8, pixel);
    editor->current_mode_ = ScreenEditor::EditingMode::EDIT;
    editor->selected_title_tile16_ = 12;
    editor->title_h_flip_ = true;
    editor->title_v_flip_ = true;
    editor->title_palette_ = 3;
    editor->show_title_bg1_ = false;
    editor->show_title_bg2_ = false;
    editor->selected_ow_tile_ = 13;
    editor->ow_show_dark_world_ = true;
    editor->rom_backed_state_valid_ = true;
    float canvas_seed = 1.0f;
    for (auto* canvas : AllCanvases(editor)) {
      PrimeCanvasSelection(canvas, canvas_seed++);
    }

    ScreenSnapshot before;
    ScreenSnapshot after;
    editor->undo_manager_.Push(std::make_unique<ScreenEditAction>(
        before, after, [](const ScreenSnapshot&) {}, "older screen edit"));
    editor->undo_manager_.Push(std::make_unique<ScreenEditAction>(
        before, after, [](const ScreenSnapshot&) {}, "newer screen edit"));
    editor->undo_manager_.Undo().IgnoreError();
  }

  static void ResetRomBackedStateForLoad(ScreenEditor* editor) {
    editor->ResetRomBackedStateForLoad();
  }

  static bool HasReloadResidue(ScreenEditor& editor) {
    const bool has_labels =
        std::ranges::any_of(editor.dungeon_map_labels_,
                            [](const auto& labels) { return !labels.empty(); });
    const bool has_canvas_selection = std::ranges::any_of(
        AllCanvases(&editor),
        [](const auto* canvas) { return HasCanvasSelectionResidue(*canvas); });
    return !editor.dungeon_maps_.empty() || has_labels ||
           editor.undo_manager_.CanUndo() || editor.undo_manager_.CanRedo() ||
           editor.has_pending_dungeon_undo_ ||
           editor.has_pending_tile16_undo_ ||
           !editor.pending_dungeon_desc_.empty() ||
           !editor.pending_tile16_desc_.empty() || editor.binary_gfx_loaded_ ||
           editor.inventory_loaded_ || editor.title_screen_loaded_ ||
           editor.ow_map_loaded_ || editor.selected_room != 0 ||
           editor.selected_tile16_ != 0 || editor.selected_tile8_ != 0 ||
           editor.selected_dungeon != 0 || editor.floor_number != 0 ||
           !editor.tile16_blockset_.tile_info.empty() ||
           !editor.tile8_tilemap_.tile_info.empty() ||
           !editor.inventory_->item_icons().empty() ||
           editor.inventory_->palette().size() != 0 ||
           editor.title_screen_.palette().size() != 0 ||
           editor.ow_map_screen_.lw_palette().size() != 0 ||
           editor.ow_map_screen_.dw_palette().size() != 0 ||
           editor.current_mode_ != ScreenEditor::EditingMode::DRAW ||
           editor.selected_title_tile16_ != 0 || editor.title_h_flip_ ||
           editor.title_v_flip_ || editor.title_palette_ != 0 ||
           !editor.show_title_bg1_ || !editor.show_title_bg2_ ||
           editor.selected_ow_tile_ != 0 || editor.ow_show_dark_world_ ||
           has_canvas_selection || editor.HasPendingScreenChanges() ||
           editor.rom_backed_state_valid_;
  }

  static BitmapOwners CaptureBitmapOwners(ScreenEditor* editor) {
    return {
        .inventory = editor->inventory_.get(),
        .inventory_bitmap = &editor->inventory_->bitmap(),
        .inventory_tilesheet = &editor->inventory_->tilesheet(),
        .title_bg1 = &editor->title_screen_.bg1_bitmap(),
        .title_bg2 = &editor->title_screen_.bg2_bitmap(),
        .title_oam = &editor->title_screen_.oam_bitmap(),
        .title_tiles8 = &editor->title_screen_.tiles8_bitmap(),
        .title_composite = &editor->title_screen_.composite_bitmap(),
        .overworld_tiles8 = &editor->ow_map_screen_.tiles8_bitmap(),
        .overworld_map = &editor->ow_map_screen_.map_bitmap(),
        .sheet0 = editor->sheets_.at(0).get(),
        .tile16_atlas = &editor->tile16_blockset_.atlas,
        .tile8_atlas = &editor->tile8_tilemap_.atlas,
        .tile16_cached = editor->tile16_blockset_.tile_cache.GetTile(1),
        .tile8_cached = editor->tile8_tilemap_.tile_cache.GetTile(2),
    };
  }

  static void QueueBitmapOwners(const BitmapOwners& owners) {
    for (auto* bitmap :
         {owners.inventory_bitmap, owners.inventory_tilesheet, owners.title_bg1,
          owners.title_bg2, owners.title_oam, owners.title_tiles8,
          owners.title_composite, owners.overworld_tiles8, owners.overworld_map,
          owners.sheet0, owners.tile16_atlas, owners.tile8_atlas,
          owners.tile16_cached, owners.tile8_cached}) {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::CREATE, bitmap);
    }
  }

  static void ExpectSameBitmapOwners(const BitmapOwners& expected,
                                     const BitmapOwners& actual) {
    EXPECT_EQ(actual.inventory, expected.inventory);
    EXPECT_EQ(actual.inventory_bitmap, expected.inventory_bitmap);
    EXPECT_EQ(actual.inventory_tilesheet, expected.inventory_tilesheet);
    EXPECT_EQ(actual.title_bg1, expected.title_bg1);
    EXPECT_EQ(actual.title_bg2, expected.title_bg2);
    EXPECT_EQ(actual.title_oam, expected.title_oam);
    EXPECT_EQ(actual.title_tiles8, expected.title_tiles8);
    EXPECT_EQ(actual.title_composite, expected.title_composite);
    EXPECT_EQ(actual.overworld_tiles8, expected.overworld_tiles8);
    EXPECT_EQ(actual.overworld_map, expected.overworld_map);
    EXPECT_EQ(actual.sheet0, expected.sheet0);
    EXPECT_EQ(actual.tile16_atlas, expected.tile16_atlas);
    EXPECT_EQ(actual.tile8_atlas, expected.tile8_atlas);
    EXPECT_EQ(actual.tile16_cached, expected.tile16_cached);
    EXPECT_EQ(actual.tile8_cached, expected.tile8_cached);
  }

  static size_t DungeonMapCount(const ScreenEditor& editor) {
    return editor.dungeon_maps_.size();
  }

  static int DungeonFloorCount(const ScreenEditor& editor, size_t dungeon) {
    const auto& map = editor.dungeon_maps_.at(dungeon);
    return map.nbr_of_floor + map.nbr_of_basement;
  }

  static void DrawDungeonMapsEditor(ScreenEditor* editor) {
    editor->DrawDungeonMapsEditor();
  }

  static void DrawEmptyDungeonMapMethods(ScreenEditor* editor) {
    editor->rom_backed_state_valid_ = true;
    editor->DrawDungeonMapScreen(0);
    editor->DrawDungeonMapsTabs();
    editor->DrawDungeonMapsRoomGfx();
    editor->DrawDungeonMapsEditor();
  }

  static absl::Status CreateTitleScreenModel(ScreenEditor* editor, Rom* rom,
                                             zelda3::GameData* game_data) {
    auto status = editor->title_screen_.Create(rom, game_data);
    editor->title_screen_loaded_ = status.ok();
    return status;
  }

  static absl::Status CreateOverworldMapModel(ScreenEditor* editor, Rom* rom) {
    auto status = editor->ow_map_screen_.Create(rom);
    editor->ow_map_loaded_ = status.ok();
    return status;
  }

  static size_t TitleScreenPaletteSize(ScreenEditor& editor) {
    return editor.title_screen_.palette().size();
  }

  static size_t LightWorldPaletteSize(ScreenEditor& editor) {
    return editor.ow_map_screen_.lw_palette().size();
  }

  static size_t DarkWorldPaletteSize(ScreenEditor& editor) {
    return editor.ow_map_screen_.dw_palette().size();
  }

  static absl::Status SaveTitleScreenToRom(ScreenEditor* editor) {
    return editor->SaveTitleScreenToRom();
  }

  static absl::Status SaveOverworldMapToRom(ScreenEditor* editor) {
    return editor->SaveOverworldMapToRom();
  }

  static bool HasPendingOverworldMapTileChanges(ScreenEditor& editor) {
    return editor.pending_overworld_map_changes_;
  }

  static bool HasPendingOverworldMapPaletteChanges(ScreenEditor& editor) {
    return editor.pending_overworld_map_palette_changes_;
  }
};

class DungeonEditorV2ReloadTestPeer {
 public:
  static DungeonCanvasViewer* GetViewerForRoom(DungeonEditorV2* editor,
                                               int room_id) {
    return editor->GetViewerForRoom(room_id);
  }

  static bool HasRoomViewer(const DungeonEditorV2& editor, int room_id) {
    return editor.room_viewers_.Contains(room_id);
  }

  static zelda3::RoomEntrance* GetRegularEntrance(DungeonEditorV2* editor,
                                                  int entrance_id) {
    return &editor->entrances_[zelda3::kNumDungeonSpawnPoints + entrance_id];
  }

  static zelda3::DungeonSpawnPoint* GetSpawnPoint(DungeonEditorV2* editor,
                                                  int spawn_id) {
    return &editor->spawn_points_[spawn_id];
  }

  static std::shared_ptr<zelda3::DungeonObjectEditor> GetObjectEditor(
      DungeonEditorV2* editor) {
    return editor->dungeon_editor_system_->GetObjectEditor();
  }

  static OverlayManagerPanel* GetOverlayManagerPanel(DungeonEditorV2* editor) {
    return editor->overlay_manager_panel_;
  }

  static bool* GetOverlayGridBinding(DungeonEditorV2* editor) {
    return editor->overlay_manager_panel_
               ? editor->overlay_manager_panel_->state_.show_grid
               : nullptr;
  }

  static void SyncPanelsToRoom(DungeonEditorV2* editor, int room_id) {
    editor->SyncPanelsToRoom(room_id);
  }
};

namespace {

struct FeatureFlagsGuard {
  core::FeatureFlags::Flags prev = core::FeatureFlags::get();
  ~FeatureFlagsGuard() { core::FeatureFlags::get() = prev; }
};

struct PaletteManagerGuard {
  PaletteManagerGuard() { gfx::PaletteManager::Get().ResetForTesting(); }
  ~PaletteManagerGuard() { gfx::PaletteManager::Get().ResetForTesting(); }
};

struct ScopedFileCleanup {
  std::filesystem::path path;
  ~ScopedFileCleanup() {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }
};

struct ScopedDirectoryCleanup {
  std::filesystem::path path;
  ~ScopedDirectoryCleanup() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

struct ScopedGraphicsSheetRestore {
  explicit ScopedGraphicsSheetRestore(gfx::Bitmap* sheet)
      : sheet(sheet), original(std::move(*sheet)) {}
  ~ScopedGraphicsSheetRestore() { *sheet = std::move(original); }

  gfx::Bitmap* sheet;
  gfx::Bitmap original;
};

struct ScopedTextureQueueClear {
  ScopedTextureQueueClear() { gfx::Arena::Get().ClearTextureQueue(); }
  ~ScopedTextureQueueClear() { gfx::Arena::Get().ClearTextureQueue(); }
};

struct ScopedImGuiContext {
  ImGuiContext* ctx = nullptr;
  ScopedImGuiContext() {
    ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280, 720);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }
  ~ScopedImGuiContext() {
    if (ctx) {
      ImGui::DestroyContext(ctx);
      ctx = nullptr;
    }
  }
};

std::filesystem::path MakeTempFilePath(const std::string& basename) {
  const auto nonce = static_cast<uint64_t>(
      std::chrono::high_resolution_clock::now().time_since_epoch().count());
  return std::filesystem::temp_directory_path() /
         (basename + "_" + std::to_string(nonce));
}

using ::yaze::test::InitializeWithIsolatedSettings;

uint8_t ReadByteAt(const std::filesystem::path& path, std::streamoff offset) {
  std::ifstream file(path, std::ios::binary);
  EXPECT_TRUE(file.is_open());
  file.seekg(offset, std::ios::beg);
  char b = 0;
  file.read(&b, 1);
  EXPECT_TRUE(file.good());
  return static_cast<uint8_t>(b);
}

void WriteByteAt(const std::filesystem::path& path, std::streamoff offset,
                 uint8_t value) {
  std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
  ASSERT_TRUE(file.is_open());
  file.seekp(offset, std::ios::beg);
  file.put(static_cast<char>(value));
  ASSERT_TRUE(file.good());
}

void WriteWordAt(const std::filesystem::path& path, std::streamoff offset,
                 uint16_t value) {
  WriteByteAt(path, offset, static_cast<uint8_t>(value & 0xFF));
  WriteByteAt(path, offset + 1, static_cast<uint8_t>(value >> 8));
}

void WriteTestRom(const std::filesystem::path& path,
                  const std::string& title = "YAZE TEST ROM") {
  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  for (size_t i = 0; i < title.size() && (0x7FC0 + i) < rom_data.size(); ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open());
  out.write(reinterpret_cast<const char*>(rom_data.data()),
            static_cast<std::streamsize>(rom_data.size()));
  ASSERT_TRUE(out.good());
}

void WriteScreenModelTestRom(const std::filesystem::path& path,
                             const std::string& title = "SCREEN MODEL TEST") {
  std::vector<uint8_t> rom_data(1024 * 1024, 0x00);
  // Successful Screen loads require an explicit, supported Tile16 layout.
  rom_data[zelda3::kDungeonMapExpCheck] = 0xB9;
  for (size_t i = 0; i < title.size() && i < 20; ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open());
  out.write(reinterpret_cast<const char*>(rom_data.data()),
            static_cast<std::streamsize>(rom_data.size()));
  ASSERT_TRUE(out.good());
}

void WriteAdmissibleScreenMapTestRom(const std::filesystem::path& path,
                                     const std::string& title) {
  WriteScreenModelTestRom(path, title);
  // The expanded map layout reads Tile16 at PC 0x109010, beyond 1 MiB.
  std::filesystem::resize_file(path, 2 * 1024 * 1024);
  WriteByteAt(path, zelda3::kDungeonMapExpCheck, 0x20);
  // One real floor with one room; all fourteen maps have a valid no-boss
  // sentinel. The remaining thirteen maps intentionally have zero floors.
  for (int dungeon = 0; dungeon < zelda3::kNumDungeons; ++dungeon) {
    WriteWordAt(path, zelda3::kDungeonMapBossRooms + dungeon * 2, 0xFFFF);
  }
  WriteByteAt(path, zelda3::kDungeonMapFloors, 0x10);
  const uint16_t room_ptr =
      static_cast<uint16_t>(PcToSnes(zelda3::kDungeonMapDataStart));
  const uint16_t gfx_ptr = static_cast<uint16_t>(
      PcToSnes(zelda3::kDungeonMapDataStart + zelda3::kNumRooms));
  WriteWordAt(path, zelda3::kDungeonMapRoomsPtr, room_ptr);
  WriteWordAt(path, zelda3::kDungeonMapGfxPtr, gfx_ptr);
  WriteByteAt(path, zelda3::kDungeonMapDataStart, 0x01);
  for (int room = 1; room < zelda3::kNumRooms; ++room) {
    WriteByteAt(path, zelda3::kDungeonMapDataStart + room, 0x0F);
  }
  WriteByteAt(path, zelda3::kDungeonMapDataStart + zelda3::kNumRooms, 0x00);
}

void WriteTooSmallForAssetsTestRom(const std::filesystem::path& path) {
  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  const std::string title = "INVALID ASSET ROM";
  for (size_t i = 0; i < title.size() && i < 20; ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open());
  out.write(reinterpret_cast<const char*>(rom_data.data()),
            static_cast<std::streamsize>(rom_data.size()));
  ASSERT_TRUE(out.good());
}

void PopulateTitleScreenTestGameData(zelda3::GameData* game_data) {
  ASSERT_NE(game_data, nullptr);
  game_data->graphics_buffer.resize(zelda3::kNumGfxSheets * 0x1000, 0x00);

  gfx::SnesPalette palette;
  for (uint16_t color = 0; color < 8; ++color) {
    palette.AddColor(gfx::SnesColor(color));
  }
  auto add_palettes = [&palette](gfx::PaletteGroup* group, size_t count) {
    ASSERT_NE(group, nullptr);
    for (size_t i = 0; i < count; ++i) {
      group->AddPalette(palette);
    }
  };
  add_palettes(&game_data->palette_groups.overworld_main, 6);
  add_palettes(&game_data->palette_groups.overworld_animated, 1);
  add_palettes(&game_data->palette_groups.overworld_aux, 4);
  add_palettes(&game_data->palette_groups.hud, 1);
  add_palettes(&game_data->palette_groups.sprites_aux1, 2);
}

constexpr int kDungeonHeaderTablePc = 0x0F6000;
constexpr int kDungeonRoom0HeaderPc = 0x114000;

void WriteDungeonHeaderTestRom(const std::filesystem::path& path,
                               uint8_t room_palette, uint16_t entrance_room_id,
                               uint16_t spawn_room_id) {
  std::vector<uint8_t> rom_data(2 * 1024 * 1024, 0x00);
  const std::string title = "DUNGEON RESTORE";
  for (size_t i = 0; i < title.size(); ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }

  const uint32_t header_table_snes = PcToSnes(kDungeonHeaderTablePc);
  rom_data[zelda3::kRoomHeaderPointer] = header_table_snes & 0xFF;
  rom_data[zelda3::kRoomHeaderPointer + 1] = (header_table_snes >> 8) & 0xFF;
  rom_data[zelda3::kRoomHeaderPointer + 2] = (header_table_snes >> 16) & 0xFF;

  const uint32_t room_header_snes = PcToSnes(kDungeonRoom0HeaderPc);
  rom_data[zelda3::kRoomHeaderPointerBank] = (room_header_snes >> 16) & 0xFF;
  rom_data[kDungeonHeaderTablePc] = room_header_snes & 0xFF;
  rom_data[kDungeonHeaderTablePc + 1] = (room_header_snes >> 8) & 0xFF;
  rom_data[kDungeonRoom0HeaderPc + 1] = room_palette;
  rom_data[zelda3::kEntranceRoom] = entrance_room_id & 0xFF;
  rom_data[zelda3::kEntranceRoom + 1] = (entrance_room_id >> 8) & 0xFF;
  rom_data[zelda3::kDungeonSpawnRoom] = spawn_room_id & 0xFF;
  rom_data[zelda3::kDungeonSpawnRoom + 1] = (spawn_room_id >> 8) & 0xFF;

  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open());
  out.write(reinterpret_cast<const char*>(rom_data.data()),
            static_cast<std::streamsize>(rom_data.size()));
  ASSERT_TRUE(out.good());
}

void WriteTestProject(const std::filesystem::path& path,
                      const std::filesystem::path& rom_path) {
  std::ofstream out(path, std::ios::out | std::ios::trunc);
  ASSERT_TRUE(out.is_open());
  out << "[project]\n"
         "name=Backing File Identity Test\n\n"
         "[files]\n"
      << "rom_filename=" << rom_path.string() << "\n"
      << "code_folder=\n"
         "rom_backup_folder=backups\n"
         "output_folder=output\n"
         "labels_filename=\n"
         "symbols_filename=\n";
  ASSERT_TRUE(out.good());
}

void DisableRomWritesForTest() {
  auto& flags = core::FeatureFlags::get();
  flags.kSaveDungeonMaps = false;
  flags.kSaveGraphicsSheet = false;
  flags.kSaveMessages = false;

  auto& d = flags.dungeon;
  d.kSaveObjects = false;
  d.kSaveSprites = false;
  d.kSaveRoomHeaders = false;
  d.kSaveTorches = false;
  d.kSavePits = false;
  d.kSaveBlocks = false;
  d.kSaveCollision = false;
  d.kSaveWaterFillZones = false;
  d.kSaveChests = false;
  d.kSavePotItems = false;
  d.kSaveEntrances = false;
  d.kSavePalettes = false;

  auto& o = flags.overworld;
  o.kSaveOverworldMaps = false;
  o.kSaveOverworldEntrances = false;
  o.kSaveOverworldExits = false;
  o.kSaveOverworldItems = false;
  o.kSaveOverworldProperties = false;
  o.kSaveOverworldSprites = false;
}

#if defined(YAZE_WITH_JSON)
class ScopedPublicationLockFailure {
 public:
  explicit ScopedPublicationLockFailure(const std::filesystem::path& directory)
      : lock_(directory / core::kSourceArtifactPublicationLockBasename),
        backup_(lock_.string() + ".failure-test-backup") {}

  absl::Status Install() {
    std::error_code error;
    if (std::filesystem::exists(lock_, error)) {
      std::filesystem::rename(lock_, backup_, error);
      if (error)
        return absl::InternalError(error.message());
      backed_up_ = true;
    } else if (error) {
      return absl::InternalError(error.message());
    }
    installed_ = std::filesystem::create_directory(lock_, error);
    return installed_ && !error
               ? absl::OkStatus()
               : absl::InternalError("Cannot inject publication lock failure");
  }

  ~ScopedPublicationLockFailure() {
    std::error_code error;
    if (installed_) {
      EXPECT_TRUE(std::filesystem::remove(lock_, error));
      EXPECT_FALSE(error) << error.message();
    }
    if (backed_up_) {
      std::filesystem::rename(backup_, lock_, error);
      EXPECT_FALSE(error) << error.message();
    }
  }

 private:
  std::filesystem::path lock_, backup_;
  bool backed_up_ = false;
  bool installed_ = false;
};

class NativeSaveReceiptIntegrationTest : public ::testing::Test {
 protected:
  static std::string ReceiptPathText(const std::filesystem::path& path) {
    const auto bytes = std::filesystem::canonical(path).generic_u8string();
    return std::string(bytes.begin(), bytes.end());
  }

  void SetUp() override {
    std::filesystem::create_directory(cleanup_.path);
    if (const char* previous = std::getenv("YAZE_APP_DATA_DIR")) {
      had_app_data_override_ = true;
      previous_app_data_ = previous;
    }
    const auto app_data = (cleanup_.path / "appdata").string();
#if defined(_WIN32)
    ASSERT_EQ(_putenv_s("YAZE_APP_DATA_DIR", app_data.c_str()), 0);
#else
    ASSERT_EQ(setenv("YAZE_APP_DATA_DIR", app_data.c_str(), 1), 0);
#endif
    app_data_redirected_ = true;
    source_ = cleanup_.path / "source.sfc";
    WriteTestRom(source_, "NATIVE RECEIPT TEST");
    manager_ = std::make_unique<EditorManager>();
    InitializeWithIsolatedSettings(*manager_, &renderer_);
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager_->user_settings().prefs().backup_before_save = false;
    ASSERT_OK(manager_->OpenRomOrProject(source_.string()));
    DisableRomWritesForTest();
  }

  void TearDown() override {
    manager_.reset();
    if (!app_data_redirected_) {
      return;
    }
#if defined(_WIN32)
    EXPECT_EQ(
        _putenv_s("YAZE_APP_DATA_DIR",
                  had_app_data_override_ ? previous_app_data_.c_str() : ""),
        0);
#else
    if (had_app_data_override_) {
      EXPECT_EQ(setenv("YAZE_APP_DATA_DIR", previous_app_data_.c_str(), 1), 0);
    } else {
      EXPECT_EQ(unsetenv("YAZE_APP_DATA_DIR"), 0);
    }
#endif
  }

  void BindProject() {
    auto* project = manager_->GetCurrentProject();
    ASSERT_NE(project, nullptr);
    project->name = "Native save receipt";
    project->metadata.project_id = "native_save_receipt_fixture";
    project->filepath = (cleanup_.path / "project.yaze").string();
    project->rom_filename = source_.string();
    project->workspace_settings.backup_on_save = false;
    project->rom_metadata.write_policy = project::RomWritePolicy::kAllow;
    project->feature_flags = core::FeatureFlags::get();
    ASSERT_OK(project->Save());
    receipt_ = project->filepath + ".native-save.json";
  }

  void CommitBaseline() {
    ASSERT_NO_FATAL_FAILURE(BindProject());
    ASSERT_OK(manager_->SaveRom());
    const auto context = core::GetNativeSaveContext(
        source_.string(), manager_->GetCurrentProject()->filepath);
    ASSERT_TRUE(context.ok()) << context.status();
    context_ = context->path;
    ASSERT_TRUE(ReadReceipt(receipt_).at("bindings_complete"));
    ASSERT_EQ(ReadReceipt(context_).at("state"), "committed");
  }

  static std::string ReadText(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    EXPECT_TRUE(input.is_open()) << path;
    return std::string(std::istreambuf_iterator<char>(input), {});
  }

  static Json ReadReceipt(const std::filesystem::path& path) {
    return Json::parse(ReadText(path));
  }

  static void ExpectArtifact(const Json& receipt, const std::string& role,
                             const std::filesystem::path& path) {
    ASSERT_TRUE(receipt.at("artifacts").is_array());
    const auto& artifacts = receipt.at("artifacts");
    const auto found = std::find_if(
        artifacts.begin(), artifacts.end(),
        [&role](const Json& artifact) { return artifact.at("role") == role; });
    ASSERT_NE(found, artifacts.end()) << role;
    EXPECT_EQ(found->at("path"), ReceiptPathText(path));
    EXPECT_EQ(found->at("bytes"), std::filesystem::file_size(path));
    EXPECT_EQ(found->at("sha256"),
              core::ComputeSourceArtifactSha256(ReadText(path)));
  }

  static void ExpectProducer(const Json& receipt) {
    const auto executable = util::PlatformPaths::GetExecutablePath();
    ASSERT_TRUE(executable.ok()) << executable.status();
    const auto& artifacts = receipt.at("artifacts");
    const auto found = std::find_if(
        artifacts.begin(), artifacts.end(),
        [](const Json& artifact) { return artifact.at("role") == "producer"; });
    ASSERT_NE(found, artifacts.end());
    EXPECT_EQ(found->at("path"), ReceiptPathText(*executable));
    EXPECT_EQ(found->at("bytes"), std::filesystem::file_size(*executable));
    EXPECT_EQ(found->at("sha256").get<std::string>().size(), 64u);
  }

  FeatureFlagsGuard flags_;
  ScopedDirectoryCleanup cleanup_{MakeTempFilePath("yaze_native_receipt")};
  ScopedImGuiContext imgui_;
  gfx::NullRenderer renderer_;
  std::unique_ptr<EditorManager> manager_;
  std::filesystem::path source_, receipt_, context_;
  std::string previous_app_data_;
  bool had_app_data_override_ = false;
  bool app_data_redirected_ = false;
};

// All bytes below come from generated fixtures, never a user/game ROM.
class CoordinatedSourceSaveTest : public NativeSaveReceiptIntegrationTest {
 protected:
  void OpenSources(bool native = false, bool headered = false,
                   bool adopt_hash_on_open = false, bool filled_pot = false) {
    auto fixture = test::BuildGfxSheetTestRom();
    if (native) {
      test::native_overworld::NativeDirectoryFixture directory;
      // Graphics payloads and their vanilla table are disjoint from this
      // fixture's declared native ownership. Preserve every native range.
      std::copy(fixture.bytes.begin() + 0x80000,
                fixture.bytes.begin() + 0xE0000,
                directory.bytes.begin() + 0x80000);
      const zelda3::GfxSheetPointerTables tables;
      for (auto at : {tables.bank, tables.high, tables.low})
        std::copy_n(fixture.bytes.begin() + at, zelda3::kGfxSheetCount,
                    directory.bytes.begin() + at);
      if (filled_pot) {
        // Same room, fixed table and relocated reward bank as the Goron edit.
        directory.bytes[zelda3::kRoomItemsBankOpcode] = 0xA9;
        directory.Word(zelda3::kRoomItemsBankOperand, 0x005C);
        for (int id = 0; id < zelda3::kNumberOfRooms; ++id)
          directory.Word(zelda3::kRoomItemsPointers + 2 * id, 0xFFFE);
        directory.Word(zelda3::kRoomItemsPointers + 2 * 0x97, 0x8526);
        directory.Word(0x2E0526, 0x1430);
        directory.bytes[0x2E0528] = 0x09;
        directory.Word(0x2E0529, 0xFFFF);
        directory.Word(0x2E7FFE, 0xFFFF);
      }
      fixture.bytes = std::move(directory.bytes);
    }
    fixture.bytes[0x7FD9] = 1;
    const std::string title = "COORDINATED SYNTHETIC";
    std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
    original_body_ = fixture.bytes;
    std::string bytes(fixture.bytes.begin(), fixture.bytes.end());
    if (headered)
      bytes.insert(0, 0x200, '\xA5');
    Write(source_, bytes);
    ASSERT_NO_FATAL_FAILURE(BindProject());
    auto project = *manager_->GetCurrentProject();
    project.code_folder = cleanup_.path.string();
    project.native_save_producer_file = producer_file_.string();
    project.graphics_sheets.source_spec =
        "Data/graphics/source_sprite_sheets.json";
    std::filesystem::create_directories(cleanup_.path / "Data/graphics");
    Json spec = {{"schema_version", 2},
                 {"start", "0x40D000"},
                 {"capacity", "0x3000"},
                 {"encoding", "lz2"},
                 {"sheets", Json::array()}};
    const std::vector<uint8_t> pixels(4096, 2);
    for (int id : {0xDF, 0xFE}) {
      const auto name = std::to_string(id) + ".txt";
      Write(cleanup_.path / "Data/graphics" / name,
            core::GfxSheetSource::EncodeText(pixels));
      spec["sheets"].push_back(
          {{"global_sheet", id},
           {"source", name},
           {"decoded_sha256", core::GfxSheetSource::DecodedSha256(pixels)},
           {"why", "Generated coordinated Save test"}});
    }
    spec_ = cleanup_.path / project.graphics_sheets.source_spec;
    Write(spec_, spec.dump(2) + "\n");
    project.graphics_sheets.source_spec_sha1 =
        core::GfxSheetSource::SpecSha1(ReadText(spec_));
    if (!editor_lock_file_.empty()) {
      project.rom_metadata.editor_lock_file = editor_lock_file_;
    }
    if (adopt_hash_on_open) {
      project.rom_metadata.adopt_hash_on_open = true;
      project.rom_metadata.expected_hash =
          util::ComputeSha1Hex(fixture.bytes.data(), fixture.bytes.size());
    }
    ASSERT_OK(project.Save());
    manager_.reset();
    manager_ = std::make_unique<EditorManager>();
    InitializeWithIsolatedSettings(*manager_, &renderer_);
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager_->user_settings().prefs().backup_before_save = false;
    ASSERT_OK(manager_->OpenRomOrProject(project.filepath));
    ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
    graphics_ = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
    ASSERT_NE(graphics_, nullptr);
    ASSERT_EQ(graphics_->game_data()->sheet_store.Sheet(0xFE)[0], 2);
    // This flag deliberately remains on: source pixels must bypass its legacy
    // serializer even when another ROM domain needs serialization.
    core::FeatureFlags::get().kSaveGraphicsSheet = true;
  }
  static void Write(const std::filesystem::path& path,
                    const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), bytes.size());
    ASSERT_TRUE(out.good());
  }
  void Edit() {
    ASSERT_OK(
        GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics_, 7, 0xFE));
    ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x200, 0x5A));
  }
  void ExpectDraft() {
    EXPECT_TRUE(graphics_->HasPendingSourceChanges());
    EXPECT_TRUE(manager_->GetCurrentRom()->dirty());
    EXPECT_EQ(manager_->GetCurrentRom()->vector()[0x200], 0x5A);
    EXPECT_EQ(graphics_->game_data()->sheet_store.Sheet(0xFE)[0], 7);
  }
  void ExpectSharedSheetSavesInPlace(bool native, bool source_edit) {
    ASSERT_NO_FATAL_FAILURE(OpenSources(native));
    constexpr uint16_t kShared = 0x07;
    ASSERT_TRUE(graphics_->IsSharedRomSheet(kShared));
    ASSERT_FALSE(graphics_->IsSharedRomSheet(0xFE));
    auto* rom = manager_->GetCurrentRom();
    const auto baseline = rom->vector();
    const zelda3::GfxSheetPointerTables tables;
    auto old_extent = zelda3::ReadGfxSheetExtent(*rom, kShared, tables);
    ASSERT_TRUE(old_extent.ok()) << old_extent.status();
    // A flat sheet compresses far below the fixture's noisy stream.
    const std::vector<uint8_t> flat(4096, 3);
    ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintSheet(graphics_, kShared,
                                                             flat));
    if (source_edit) {
      ASSERT_OK(
          GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics_, 7, 0xFE));
    }
    ASSERT_OK(manager_->SaveCurrentSession());
    EXPECT_FALSE(rom->dirty());
    EXPECT_FALSE(graphics_->HasPendingSourceChanges());
    EXPECT_FALSE(graphics_->HasPendingRomGraphicsChanges());

    Rom reopened;
    ASSERT_OK(reopened.LoadFromFile(source_.string()));
    // The pointer rows never move; only bytes inside the old stream change.
    for (auto at : {tables.bank, tables.high, tables.low})
      EXPECT_TRUE(std::equal(baseline.begin() + at,
                             baseline.begin() + at + zelda3::kGfxSheetCount,
                             reopened.vector().begin() + at));
    for (size_t i = 0x80000; i < 0xE0000; ++i) {
      if (i >= old_extent->pc && i < old_extent->pc + old_extent->stored_size)
        continue;
      ASSERT_EQ(reopened.vector()[i], baseline[i]) << "pc 0x" << std::hex << i;
    }
    auto data = zelda3::ReadGfxSheetData(reopened, kShared, tables);
    ASSERT_TRUE(data.ok()) << data.status();
    EXPECT_EQ(*data, gfx::IndexedToSnesSheet(flat, /*bpp=*/3));
    if (native) {
      EXPECT_TRUE(
          rom::IsNativeSpecialOverworldLayout(reopened.InspectLyraLayout()));
    }
    auto source = core::GfxSheetSource::Load(*manager_->GetCurrentProject());
    ASSERT_TRUE(source.ok()) << source.status();
    EXPECT_EQ(source->sheets().at(0xFE).pixels[0], source_edit ? 7 : 2);
    EXPECT_FALSE(source->sheets().contains(kShared));
  }
  GraphicsEditor* graphics_ = nullptr;
  std::filesystem::path spec_;
  std::vector<uint8_t> original_body_;
  // Set before OpenSources() to bind a cooperative editor lock.
  std::string editor_lock_file_;
  std::filesystem::path producer_file_;
};

TEST_F(CoordinatedSourceSaveTest, FirstCleanSaveBindsUneditedProjectOnce) {
  producer_file_ = cleanup_.path / "producer.json";
  Write(producer_file_, "{}");
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  ASSERT_FALSE(std::filesystem::exists(receipt_));
  const auto original_rom = ReadText(source_);
  ASSERT_OK(manager_->SaveCurrentSession(/*allow_dialogs=*/false));
  const auto committed = ReadText(receipt_);
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 1u);
  EXPECT_EQ(ReadText(source_), original_rom);
  ASSERT_OK(manager_->SaveCurrentSession(/*allow_dialogs=*/false));
  EXPECT_EQ(ReadText(receipt_), committed);

  Write(source_, original_rom + "external change");
  EXPECT_FALSE(manager_->SaveCurrentSession(/*allow_dialogs=*/false).ok());
  EXPECT_EQ(ReadText(receipt_), committed);
  EXPECT_EQ(ReadText(source_), original_rom + "external change");
}

TEST_F(CoordinatedSourceSaveTest,
       NormalSavePublishesOneMixedGenerationAndUndo) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(false, true));
  const auto disk_before = ReadText(source_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  session->game_data.spriteset_ids[0x0C][2] = 0x55;
  core::FeatureFlags::get().kSaveGfxGroups = true;
  ASSERT_TRUE(session->HasPendingGfxGroupChanges());
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(session->HasPendingGfxGroupChanges());
  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
  EXPECT_FALSE(graphics_->HasPendingSourceChanges());
  auto expected = disk_before;
  expected[0x200 + 0x200] = 0x5A;
  expected[0x200 + 0x5B57 + 0x0C * 4 + 2] = 0x55;
  EXPECT_EQ(ReadText(source_), expected);  // Includes exact copier header.
  auto source = core::GfxSheetSource::Load(*manager_->GetCurrentProject());
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xFE).pixels[0], 7);
  EXPECT_EQ(manager_->GetCurrentProject()->rom_metadata.expected_hash,
            util::ComputeRomHash(manager_->GetCurrentRom()->data(),
                                 manager_->GetCurrentRom()->size()));
  const auto receipt = ReadReceipt(receipt_);
  EXPECT_EQ(receipt.at("generation"), 1u);
  ExpectArtifact(receipt, "rom", source_);
  ExpectArtifact(receipt, "project", manager_->GetCurrentProject()->filepath);
  const auto context = core::GetNativeSaveContext(
      source_.string(), manager_->GetCurrentProject()->filepath);
  ASSERT_TRUE(context.ok()) << context.status();
  EXPECT_EQ(ReadReceipt(context->path).at("state"), "committed");
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 1u);
  ASSERT_OK(graphics_->Undo());
  EXPECT_EQ(graphics_->game_data()->sheet_store.Sheet(0xFE)[0], 2);
  ASSERT_OK(graphics_->Redo());
  EXPECT_EQ(graphics_->game_data()->sheet_store.Sheet(0xFE)[0], 7);
}

// With GfxSheetSource selected, SaveRomInternal dispatches to SaveProject().
// The lease "Save Anyway" must cover that project save and stay single-use.
TEST_F(CoordinatedSourceSaveTest,
       LeaseSaveAnywayCompletesSourceSelectedProjectSaveOnce) {
#if defined(_WIN32)
  GTEST_SKIP() << "ProjectEditorLock is unimplemented on Windows by design "
                  "(project_editor_lock.cc returns UNIMPLEMENTED)";
#endif
  editor_lock_file_ = ".rom-editor.lock";
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  ASSERT_TRUE(core::GfxSheetSource::Selected(*manager_->GetCurrentProject()));
  const auto lock_path = cleanup_.path / ".rom-editor.lock";
  ASSERT_TRUE(std::filesystem::exists(lock_path));
  Write(core::ProjectEditorLock::LeaseSidecarPath(lock_path),
        "{\"token\":\"lease-source-1\",\"owner\":\"agent-harness\","
        "\"pid\":4242,\"ttl_seconds\":60,"
        "\"granted_at\":\"2026-11-27T00:00:00+00:00\","
        "\"expires_at\":\"2099-01-01T12:34:56+00:00\","
        "\"expires_epoch_ms\":4102490096000}");

  const auto disk_before = ReadText(source_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  const absl::Status paused = manager_->SaveRom();
  EXPECT_EQ(paused.code(), absl::StatusCode::kCancelled) << paused;
  EXPECT_EQ(ReadText(source_), disk_before);

  const Toast* action_toast = nullptr;
  for (size_t i = 0; i < manager_->toast_manager()->pending_count(); ++i) {
    const Toast* candidate = manager_->toast_manager()->GetPendingToast(i);
    if (candidate != nullptr && candidate->action_label == "Save Anyway" &&
        candidate->on_action) {
      action_toast = candidate;
    }
  }
  ASSERT_NE(action_toast, nullptr);
  action_toast->on_action();

  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
  EXPECT_FALSE(graphics_->HasPendingSourceChanges());
  auto expected = disk_before;
  expected[0x200] = 0x5A;
  EXPECT_EQ(ReadText(source_), expected);
  auto source = core::GfxSheetSource::Load(*manager_->GetCurrentProject());
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xFE).pixels[0], 7);
  EXPECT_TRUE(core::ProjectEditorLock::ReadActiveLease(lock_path).has_value());

  // The bypass was consumed: the still-active lease blocks the next save.
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x201, 0x5B));
  const absl::Status blocked = manager_->SaveRom();
  EXPECT_EQ(blocked.code(), absl::StatusCode::kCancelled) << blocked;
  EXPECT_EQ(ReadText(source_), expected);
}

// Ordinary File > Save (SaveCurrentSession -> SaveProject) must offer the same
// single-use "Save Anyway" as SaveRom, and a non-interactive save must refuse.
TEST_F(CoordinatedSourceSaveTest,
       OrdinarySaveOffersSaveAnywayOnActiveLeaseAndRefusesWithoutDialogs) {
#if defined(_WIN32)
  GTEST_SKIP() << "ProjectEditorLock is unimplemented on Windows by design "
                  "(project_editor_lock.cc returns UNIMPLEMENTED)";
#endif
  editor_lock_file_ = ".rom-editor.lock";
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  ASSERT_TRUE(core::GfxSheetSource::Selected(*manager_->GetCurrentProject()));
  const auto lock_path = cleanup_.path / ".rom-editor.lock";
  ASSERT_TRUE(std::filesystem::exists(lock_path));
  Write(core::ProjectEditorLock::LeaseSidecarPath(lock_path),
        "{\"token\":\"lease-source-2\",\"owner\":\"agent-harness\","
        "\"pid\":4242,\"ttl_seconds\":60,"
        "\"granted_at\":\"2026-11-27T00:00:00+00:00\","
        "\"expires_at\":\"2099-01-01T12:34:56+00:00\","
        "\"expires_epoch_ms\":4102490096000}");

  const auto disk_before = ReadText(source_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  const auto find_action_toast = [&]() -> const Toast* {
    const Toast* found = nullptr;
    for (size_t i = 0; i < manager_->toast_manager()->pending_count(); ++i) {
      const Toast* candidate = manager_->toast_manager()->GetPendingToast(i);
      if (candidate != nullptr && candidate->action_label == "Save Anyway" &&
          candidate->on_action) {
        found = candidate;
      }
    }
    return found;
  };

  // Non-interactive: raw refusal, no dialog, nothing written.
  const absl::Status refused = manager_->SaveCurrentSession(false);
  EXPECT_FALSE(refused.ok());
  EXPECT_FALSE(absl::IsCancelled(refused)) << refused;
  EXPECT_EQ(find_action_toast(), nullptr);
  EXPECT_EQ(ReadText(source_), disk_before);

  // Interactive: Cancelled with a Save Anyway toast; disk untouched.
  const absl::Status paused = manager_->SaveCurrentSession(true);
  EXPECT_EQ(paused.code(), absl::StatusCode::kCancelled) << paused;
  EXPECT_EQ(ReadText(source_), disk_before);
  const Toast* action_toast = find_action_toast();
  ASSERT_NE(action_toast, nullptr);
  EXPECT_EQ(action_toast->type, ToastType::kWarning);
  EXPECT_NE(action_toast->message.find("agent-harness"), std::string::npos);

  // Save Anyway retries the save and succeeds once.
  action_toast->on_action();
  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
  EXPECT_FALSE(graphics_->HasPendingSourceChanges());
  auto expected = disk_before;
  expected[0x200] = 0x5A;
  EXPECT_EQ(ReadText(source_), expected);
  EXPECT_TRUE(core::ProjectEditorLock::ReadActiveLease(lock_path).has_value());

  // The bypass was consumed: the still-active lease blocks the next save.
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x201, 0x5B));
  const absl::Status blocked = manager_->SaveCurrentSession(true);
  EXPECT_EQ(blocked.code(), absl::StatusCode::kCancelled) << blocked;
  EXPECT_EQ(ReadText(source_), expected);
}

TEST_F(CoordinatedSourceSaveTest,
       NormalSaveReceiptSurvivesColdReopenWithHashAdoption) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(/*native=*/false, /*headered=*/true,
                                      /*adopt_hash_on_open=*/true));
  const std::filesystem::path project_path =
      manager_->GetCurrentProject()->filepath;
  const auto before = ReadText(source_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  ASSERT_OK(manager_->SaveCurrentSession());

  const auto saved_rom = ReadText(source_);
  const auto saved_descriptor = ReadText(project_path);
  const auto saved_receipt = ReadText(receipt_);
  ASSERT_NE(saved_rom, before);
  EXPECT_EQ(saved_rom.substr(0, 0x200), before.substr(0, 0x200));
  const auto* rom = manager_->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_EQ(manager_->GetCurrentProject()->rom_metadata.expected_hash,
            util::ComputeSha1Hex(rom->data(), rom->size()));

  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(project_path.string()));
  ASSERT_NE(manager_->GetCurrentRom(), nullptr);
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[0x200], 0x5A);
  EXPECT_EQ(ReadText(source_), saved_rom);
  EXPECT_EQ(ReadText(project_path), saved_descriptor);
  EXPECT_EQ(ReadText(receipt_), saved_receipt);
  const auto receipt = ReadReceipt(receipt_);
  EXPECT_TRUE(receipt.at("bindings_complete"));
  ExpectArtifact(receipt, "project", project_path);
  ExpectArtifact(receipt, "rom", source_);
}

TEST_F(CoordinatedSourceSaveTest, NativeTerrainAndSourcePixelsPublishTogether) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(/*native=*/true));
  auto* rom = manager_->GetCurrentRom();
  const auto baseline = rom->vector();
  const auto layout = rom->InspectLyraLayout();
  ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(layout));
  const auto tile16 =
      std::find_if(layout.entries.begin(), layout.entries.end(),
                   [](const auto& row) { return row.id == 400; });
  ASSERT_NE(tile16, layout.entries.end());
  auto terrain = baseline;
  terrain[tile16->pc_address] = 1;
  ASSERT_OK(rom->CommitNativeTerrainImage(baseline, std::move(terrain)));
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics_, 7, 0xFE));
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(rom->dirty());
  EXPECT_FALSE(graphics_->HasPendingSourceChanges());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(source_.string()));
  EXPECT_EQ(reopened.vector()[tile16->pc_address], 1);
  EXPECT_TRUE(
      rom::IsNativeSpecialOverworldLayout(reopened.InspectLyraLayout()));
  auto source = core::GfxSheetSource::Load(*manager_->GetCurrentProject());
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xFE).pixels[0], 7);
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 1u);
  // The ROM's graphics payload and every legacy pointer row remain exact.
  EXPECT_TRUE(std::equal(baseline.begin() + 0x80000, baseline.begin() + 0xE0000,
                         reopened.vector().begin() + 0x80000));
  const zelda3::GfxSheetPointerTables tables;
  for (auto at : {tables.bank, tables.high, tables.low})
    EXPECT_TRUE(std::equal(baseline.begin() + at,
                           baseline.begin() + at + zelda3::kGfxSheetCount,
                           reopened.vector().begin() + at));
}

// Vanilla sheet IDs below $DF cannot be bound in a graphics source. A
// source-bound project saves their edits into the ROM in place, never moving
// the stream or its pointer row.
TEST_F(CoordinatedSourceSaveTest, SharedRomSheetSavesInPlaceAndReopens) {
  ASSERT_NO_FATAL_FAILURE(
      ExpectSharedSheetSavesInPlace(/*native=*/false, /*source_edit=*/true));
}

TEST_F(CoordinatedSourceSaveTest, SharedRomSheetAloneSavesInPlace) {
  ASSERT_NO_FATAL_FAILURE(
      ExpectSharedSheetSavesInPlace(/*native=*/true, /*source_edit=*/false));
}

TEST_F(CoordinatedSourceSaveTest, NativeSharedRomSheetSavesInPlaceAndReopens) {
  ASSERT_NO_FATAL_FAILURE(
      ExpectSharedSheetSavesInPlace(/*native=*/true, /*source_edit=*/true));
}

TEST_F(CoordinatedSourceSaveTest, SharedRomSheetGrowthIsRefused) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(/*native=*/true));
  const auto before = ReadText(source_);
  const auto spec = ReadText(spec_);
  constexpr uint16_t kShared = 0x07;
  // Noise in every pixel cannot compress into the original stream.
  std::vector<uint8_t> noise(4096);
  uint32_t state = 0x12345678u;
  for (auto& px : noise) {
    state = state * 1664525u + 1013904223u;
    px = static_cast<uint8_t>(state >> 29);
  }
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintSheet(graphics_, kShared,
                                                           noise));
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics_, 7, 0xFE));
  const auto status = manager_->SaveCurrentSession();
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()),
              ::testing::HasSubstr("no graphics free space is registered"));
  EXPECT_EQ(ReadText(source_), before);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  EXPECT_TRUE(graphics_->HasPendingRomGraphicsChanges());
  EXPECT_TRUE(graphics_->HasPendingSourceChanges());
  EXPECT_EQ(graphics_->game_data()->sheet_store.Sheet(kShared)[1], noise[1]);
}

TEST_F(CoordinatedSourceSaveTest,
       SharedRomSheetGrowsAndRelocatesSyncingBank23AndPreservingDfPlus) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(/*native=*/true));
  auto project = *manager_->GetCurrentProject();
  auto bytes = manager_->GetCurrentRom()->vector();
  graphics_ = nullptr;
  manager_.reset();

  // Turn the native fixture ROM into an unpatched Bank $23 project ROM
  // (rows 0..$DE mirrored from Bank $00, no JSL at $00:E772/$00:E78F), with
  // extended sheet $EC inside graphics_sheet_regions.allocation_regions.
  const zelda3::GfxSheetPointerTables vanilla;
  const uint32_t bank23 = SnesToPc(0x23FD00);
  const uint32_t high23 = SnesToPc(0x23FE00);
  const uint32_t low23 = SnesToPc(0x23FF00);
  for (uint16_t row = 0; row < zelda3::kGfxSheetCount; ++row) {
    bytes[bank23 + row] = bytes[vanilla.bank + row];
    bytes[high23 + row] = bytes[vanilla.high + row];
    bytes[low23 + row] = bytes[vanilla.low + row];
  }
  const auto ec_data =
      test::MakeTestSheetContents(0x2EC, zelda3::kGfxSheet3bppBytes);
  int ec_size = 0;
  auto ec_encoded = gfx::HyruleMagicCompress(
      ec_data.data(), static_cast<int>(ec_data.size()), &ec_size, /*flag=*/0);
  ec_encoded.resize(ec_size);
  constexpr uint32_t kEcPc = 0x118000;
  std::copy(ec_encoded.begin(), ec_encoded.end(), bytes.begin() + kEcPc);
  test::SetTestSheetPointer(bytes, 0xEC, kEcPc, /*fast_rom=*/true,
                            {bank23, high23, low23});
  Write(source_, std::string(bytes.begin(), bytes.end()));

  // Include Core/gfx_sheet_table.asm reservation over Bank $23 tables so
  // PrepareRomSave also exercises verified Bank $00 <-> Bank $23 stripping.
  std::filesystem::create_directories(cleanup_.path / "Roms");
  Write(cleanup_.path / "Roms/hack_manifest.json", R"json({
  "manifest_version": 3,
  "protected_regions": {
    "regions": [
      {
        "start": "0x23FC00",
        "end": "0x248000",
        "size": 1024,
        "hook_count": 0,
        "module": "Core/gfx_sheet_table.asm reservation"
      }
    ]
  },
  "owned_banks": {
    "banks": [
      {"bank": "0x23", "bank_start": "0x238000", "bank_end": "0x23FFFF",
       "ownership": "shared"}
    ]
  },
  "graphics_sheet_regions": {
    "allocation_regions": [
      {"start": "0x238000", "end": "0x23C000"}
    ]
  }
})json");
  project.hack_manifest_file = "Roms/hack_manifest.json";
  project.rom_metadata.expected_hash =
      util::ComputeRomHash(bytes.data(), bytes.size());
  ASSERT_OK(project.Save());

  manager_ = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager_->user_settings().prefs().backup_before_save = false;
  ASSERT_OK(manager_->OpenRomOrProject(project.filepath));
  DisableRomWritesForTest();
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  graphics_ = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  ASSERT_NE(graphics_, nullptr);
  ASSERT_TRUE(graphics_->game_data()->gfx_sheet_table.expanded_from_rom_data);
  core::FeatureFlags::get().kSaveGraphicsSheet = true;

  constexpr uint16_t kShared = 0x07;
  constexpr uint16_t kUnaffected = 0x20;
  const auto unaffected_before =
      zelda3::ReadGfxSheetData(*manager_->GetCurrentRom(), kUnaffected);
  ASSERT_TRUE(unaffected_before.ok()) << unaffected_before.status();

  std::vector<uint8_t> noise(4096);
  uint32_t state = 0x12345678u;
  for (auto& px : noise) {
    state = state * 1664525u + 1013904223u;
    px = static_cast<uint8_t>(state >> 29);
  }
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintSheet(graphics_, kShared,
                                                           noise));
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics_, 7, 0xFE));
  ASSERT_OK(manager_->SaveCurrentSession());

  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
  EXPECT_FALSE(graphics_->HasPendingSourceChanges());
  EXPECT_FALSE(graphics_->HasPendingRomGraphicsChanges());

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(source_.string()));
  EXPECT_TRUE(
      rom::IsNativeSpecialOverworldLayout(reopened.InspectLyraLayout()));

  // Relocated stream stays inside allocation_regions past $EC and syncs both
  // Bank $00 and Bank $23 pointer rows identically.
  auto extent0 = zelda3::ReadGfxSheetExtent(reopened, kShared, vanilla);
  ASSERT_TRUE(extent0.ok()) << extent0.status();
  auto extent23 =
      zelda3::ReadGfxSheetExtent(reopened, kShared, {bank23, high23, low23});
  ASSERT_TRUE(extent23.ok()) << extent23.status();
  EXPECT_EQ(extent0->pc, extent23->pc);
  EXPECT_GE(extent0->pc, kEcPc + static_cast<uint32_t>(ec_size));
  EXPECT_LT(extent0->pc + extent0->stored_size, 0x11C000u);
  for (uint16_t row = 0; row < zelda3::kGfxSheetCount; ++row) {
    EXPECT_EQ(reopened.data()[bank23 + row],
              reopened.data()[vanilla.bank + row]);
    EXPECT_EQ(reopened.data()[high23 + row],
              reopened.data()[vanilla.high + row]);
    EXPECT_EQ(reopened.data()[low23 + row], reopened.data()[vanilla.low + row]);
  }

  // Cold GameData::LoadGraphics sees the relocated sheet, preserved $EC, and
  // untouched sheet 0x20.
  auto reloaded = std::make_unique<zelda3::GameData>();
  ASSERT_TRUE(zelda3::LoadGraphics(reopened, *reloaded).ok());
  EXPECT_TRUE(reloaded->gfx_sheet_table.expanded_from_rom_data);
  EXPECT_EQ(*zelda3::ReadGfxSheetData(reopened, kShared, vanilla),
            gfx::IndexedToSnesSheet(noise, /*bpp=*/3));
  EXPECT_EQ(*zelda3::ReadGfxSheetData(reopened, kUnaffected, vanilla),
            *unaffected_before);
  const auto ec_span = reloaded->sheet_store.Sheet(0xEC);
  EXPECT_EQ(std::vector<uint8_t>(ec_span.begin(), ec_span.end()),
            gfx::SnesTo8bppSheet(ec_data, /*bpp=*/3));

  auto source = core::GfxSheetSource::Load(*manager_->GetCurrentProject());
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xFE).pixels[0], 7);
}

TEST_F(CoordinatedSourceSaveTest, ExternalRomConflictRetainsEveryDraft) {
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  const auto descriptor = ReadText(manager_->GetCurrentProject()->filepath);
  const auto spec = ReadText(spec_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  auto external = ReadText(source_);
  external[0x300] = 0x33;
  Write(source_, external);
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_EQ(ReadText(source_), external);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_EQ(ReadText(manager_->GetCurrentProject()->filepath), descriptor);
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  ExpectDraft();
}

TEST_F(CoordinatedSourceSaveTest,
       PublicationLockPathFailureRollsBackCandidate) {
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  const auto before = ReadText(source_);
  const auto descriptor = ReadText(manager_->GetCurrentProject()->filepath);
  const auto spec = ReadText(spec_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  session->game_data.spriteset_ids[0x0C][2] = 0x55;
  core::FeatureFlags::get().kSaveGfxGroups = true;
  const auto pending_rom = session->rom.vector();
  std::filesystem::create_symlink(
      source_,
      spec_.parent_path() / core::kSourceArtifactPublicationLockBasename);
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_EQ(ReadText(source_), before);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_EQ(ReadText(manager_->GetCurrentProject()->filepath), descriptor);
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  ExpectDraft();
  EXPECT_EQ(session->rom.vector(), pending_rom);
  EXPECT_TRUE(session->HasPendingGfxGroupChanges());
}

TEST_F(CoordinatedSourceSaveTest, ScratchDraftRefusesBeforeAnyWrite) {
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  const auto before = ReadText(source_);
  const auto descriptor = ReadText(manager_->GetCurrentProject()->filepath);
  const auto spec = ReadText(spec_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::CaptureScratch(graphics_));
  // Capture and Undo normally publish immediately. An external library edit
  // makes Undo's CAS flush fail, leaving the actual recoverable pending draft.
  const auto scratch_path = cleanup_.path / "appdata/GraphicsScratch.json";
  const auto external_scratch = ReadText(scratch_path) + " ";
  Write(scratch_path, external_scratch);
  EXPECT_FALSE(graphics_->Undo().ok());
  ASSERT_TRUE(graphics_->HasPendingScratchChanges());
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_EQ(ReadText(source_), before);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_EQ(ReadText(manager_->GetCurrentProject()->filepath), descriptor);
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  EXPECT_TRUE(graphics_->HasPendingScratchChanges());
  EXPECT_EQ(ReadText(scratch_path), external_scratch);
  ExpectDraft();
}

TEST_F(CoordinatedSourceSaveTest, NativeMovedPotRetriesAndReopens) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(true, false, false, /*filled_pot=*/true));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  core::FeatureFlags::get().dungeon.kSavePotItems = true;
  auto& room = dungeon->rooms()[0x97];
  room.LoadPotItems();
  ASSERT_EQ(room.GetPotItems().size(), 1u);
  room.GetPotItems().front().position = 0x0F34;
  room.MarkPotItemsDirty();

  // Source-backed projects publish the ROM and descriptor together. Conflict
  // with the loaded disk baseline after the candidate has been serialized.
  const auto before = ReadText(source_);
  auto external = before;
  external[0x300] ^= 1;
  Write(source_, external);
  ASSERT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_TRUE(room.pot_items_dirty());
  EXPECT_TRUE(ReadText(source_) == external);
  Write(source_, before);

  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(room.pot_items_dirty());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(source_.string()));
  zelda3::Room saved(0x97, &reopened);
  saved.LoadPotItems();
  ASSERT_EQ(saved.GetPotItems().size(), 1u);
  EXPECT_EQ(saved.GetPotItems().front().position, 0x0F34);
  EXPECT_EQ(saved.GetPotItems().front().item, 0x09);
  auto expected = before;
  expected[0x2E0526] = 0x34;
  expected[0x2E0527] = 0x0F;
  EXPECT_TRUE(ReadText(source_) == expected);
}

TEST_F(CoordinatedSourceSaveTest, NativeTorchRetriesAndReopens) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(/*native=*/true));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  core::FeatureFlags::get().dungeon.kSaveTorches = true;
  auto& room = dungeon->rooms()[0x99];
  room.LoadTorches();
  zelda3::RoomObject torch(0x150, 10, 20, 0, 1);
  torch.set_options(zelda3::ObjectOption::Torch);
  torch.set_torch_reserved_bit(1);
  torch.lit_ = true;
  room.AddTileObject(torch);
  const auto before = ReadText(source_);
  auto external = before;
  external[0x300] ^= 1;
  Write(source_, external);
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_TRUE(room.torches_dirty());
  EXPECT_TRUE(ReadText(source_) == external);

  Write(source_, before);
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(room.torches_dirty());
  auto expected = before;
  expected[zelda3::kTorchesLengthPointer] = 6;
  const unsigned char record[] = {0x99, 0, 0x14, 0xEA, 0xFF, 0xFF};
  std::copy(std::begin(record), std::end(record),
            expected.begin() + zelda3::kTorchData);
  EXPECT_TRUE(ReadText(source_) == expected);
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(source_.string()));
  zelda3::Room saved(0x99, &reopened);
  saved.LoadTorches();
  const auto& objects = saved.GetTileObjects();
  ASSERT_EQ(objects.size(), 1u);
  EXPECT_EQ(objects[0].x(), 10);
  EXPECT_EQ(objects[0].y(), 20);
  EXPECT_EQ(objects[0].GetLayerValue(), 1);
  EXPECT_TRUE(objects[0].lit_);
  EXPECT_EQ(objects[0].torch_reserved_bit(), 1);
}

TEST_F(CoordinatedSourceSaveTest, UnsupportedNativeDungeonDraftIsNotDropped) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(/*native=*/true));
  const auto before = ReadText(source_);
  const auto spec = ReadText(spec_);
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics_, 7, 0xFE));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  dungeon->rooms()[0].MarkBlocksDirty();
  const auto status = manager_->SaveCurrentSession();
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), ::testing::HasSubstr("blocks"));
  EXPECT_EQ(ReadText(source_), before);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  EXPECT_TRUE(dungeon->rooms()[0].blocks_dirty());
  EXPECT_TRUE(graphics_->HasPendingSourceChanges());
}

TEST_F(CoordinatedSourceSaveTest, ReceiptFailureRetriesCompletionOnly) {
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  ASSERT_NO_FATAL_FAILURE(Edit());
  ASSERT_TRUE(std::filesystem::create_directory(receipt_));
  const auto status = manager_->SaveCurrentSession();
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()),
              ::testing::HasSubstr("receipt is unavailable"));
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  EXPECT_TRUE(session->native_save_completion_pending);
  EXPECT_FALSE(session->rom.dirty());
  EXPECT_FALSE(graphics_->HasPendingSourceChanges());
  const auto rom = ReadText(source_);
  const auto descriptor = ReadText(manager_->GetCurrentProject()->filepath);
  const auto spec = ReadText(spec_);
  ASSERT_TRUE(std::filesystem::remove(receipt_));
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(session->native_save_completion_pending);
  EXPECT_EQ(ReadText(source_), rom);
  EXPECT_EQ(ReadText(manager_->GetCurrentProject()->filepath), descriptor);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 1u);
}

TEST_F(CoordinatedSourceSaveTest, RawProjectDraftRefusesBeforeAnyWrite) {
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  const auto before = ReadText(source_);
  const auto spec = ReadText(spec_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  session->project_file_editor_state.initialized = true;
  session->project_file_editor_state.modified = true;
  manager_->project_file_editor()->RestoreState(
      session->project_file_editor_state, manager_->GetCurrentProject());
  EXPECT_FALSE(manager_->SaveProject().ok());
  EXPECT_EQ(ReadText(source_), before);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  ExpectDraft();
}

TEST_F(NativeSaveReceiptIntegrationTest,
       PreparationDoesNotPublishOrAdvanceNativeSaveGeneration) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto disk_rom = ReadText(source_);
  const auto descriptor = ReadText(manager_->GetCurrentProject()->filepath);
  const auto receipt = ReadText(receipt_);
  const auto context = ReadText(context_);
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto pending_rom = manager_->GetCurrentRom()->vector();
  {
    auto prepared =
        EditorManagerProjectSaveBindingTestPeer::PrepareRomSave(*manager_);
    ASSERT_TRUE(prepared.ok()) << prepared.status();
    EXPECT_EQ((*prepared)->rom->vector(), pending_rom);
    auto artifacts = RomFileManager::PrepareSaveArtifacts((*prepared)->rom,
                                                          source_, disk_rom);
    ASSERT_TRUE(artifacts.ok()) << artifacts.status();
    ASSERT_EQ(artifacts->updates.size(), 1u);
    EXPECT_NE(artifacts->updates[0].after, disk_rom);
    EXPECT_EQ(ReadText(source_), disk_rom);
    EXPECT_EQ(ReadText(manager_->GetCurrentProject()->filepath), descriptor);
    EXPECT_EQ(ReadText(receipt_), receipt);
    EXPECT_EQ(ReadText(context_), context);
  }
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), pending_rom);
  EXPECT_TRUE(manager_->GetCurrentRom()->dirty());
  EXPECT_EQ(ReadText(receipt_), receipt);
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 2u);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       NativeCommitsAdvanceGenerationEvenWhenRomBytesAreIdentical) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  ASSERT_FALSE(std::filesystem::exists(receipt_));
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager_->SaveCurrentSession());
  ASSERT_TRUE(std::filesystem::exists(receipt_));
  const auto first = ReadReceipt(receipt_);
  if (const auto* evidence = std::getenv("YAZE_NATIVE_SAVE_RECEIPT_EVIDENCE")) {
    const auto directory = std::filesystem::path(evidence);
    ASSERT_TRUE(std::filesystem::is_directory(directory));
    ASSERT_TRUE(std::filesystem::copy_file(
        receipt_, directory / "first.native-save.json",
        std::filesystem::copy_options::overwrite_existing));
    ASSERT_TRUE(std::filesystem::copy_file(
        manager_->GetCurrentProject()->filepath, directory / "first.yaze",
        std::filesystem::copy_options::overwrite_existing));
  }
  EXPECT_EQ(first.at("kind"), "yaze.native_save.v1");
  EXPECT_EQ(first.at("generation"), 1u);
  EXPECT_EQ(first.at("operation"), "save");
  EXPECT_TRUE(first.at("bindings_complete")) << first.dump(2);
  EXPECT_TRUE(first.at("binding_errors").empty()) << first.dump(2);
  ASSERT_FALSE(first.at("operation_id").get<std::string>().empty());
  ExpectArtifact(first, "rom", source_);
  ExpectArtifact(first, "project", manager_->GetCurrentProject()->filepath);
  ExpectProducer(first);
  const auto saved_bytes = ReadText(source_);

  // An explicit native ROM save commits again even without dirty bytes.
  ASSERT_OK(manager_->SaveRom());
  const auto second = ReadReceipt(receipt_);
  EXPECT_EQ(ReadText(source_), saved_bytes);
  EXPECT_EQ(second.at("generation"), 2u);
  EXPECT_EQ(second.at("operation"), "save");
  EXPECT_NE(second.at("operation_id"), first.at("operation_id"));
  EXPECT_EQ(second.at("artifacts"), first.at("artifacts"));
  EXPECT_EQ(second.at("receipt_path"), ReceiptPathText(receipt_));
}

TEST_F(NativeSaveReceiptIntegrationTest,
       RawRomSaveAsBindsDestinationAndLeavesSourceUnchanged) {
  const auto original = ReadText(source_);
  const auto context = core::GetNativeSaveContext(source_.string(), "");
  ASSERT_TRUE(context.ok()) << context.status();
  const auto destination = cleanup_.path / "saved-copy.sfc";
  const auto receipt = destination.string() + ".native-save.json";
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  ASSERT_TRUE(std::filesystem::exists(receipt));
  const auto saved = ReadReceipt(receipt);
  EXPECT_EQ(saved.at("generation"), 1u);
  EXPECT_EQ(saved.at("operation"), "save_as");
  EXPECT_EQ(saved.at("receipt_path"), ReceiptPathText(receipt));
  ASSERT_EQ(saved.at("artifacts").size(), 2u);
  ExpectArtifact(saved, "rom", destination);
  ExpectProducer(saved);
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), destination.string());
  const auto active_context = ReadReceipt(context->path);
  EXPECT_EQ(active_context.at("editing_source_path"), ReceiptPathText(source_));
  EXPECT_EQ(active_context.at("rom_path"), ReceiptPathText(destination));
  EXPECT_EQ(active_context.at("state"), "committed");
  EXPECT_EQ(active_context.at("native_commit").at("receipt_path"),
            ReceiptPathText(receipt));
  EXPECT_EQ(ReadText(source_), original);
  EXPECT_FALSE(std::filesystem::exists(source_.string() + ".native-save.json"));
}

TEST_F(NativeSaveReceiptIntegrationTest,
       PendingCancelledAndFailedSavesPreserveCommittedReceipt) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  ASSERT_OK(manager_->SaveRom());
  const auto committed_receipt = ReadText(receipt_);
  const auto committed_rom = ReadText(source_);
  ASSERT_EQ(ReadReceipt(receipt_).at("generation"), 1u);
  ASSERT_TRUE(ReadReceipt(receipt_).at("bindings_complete"));
  const auto context = core::GetNativeSaveContext(
      source_.string(), manager_->GetCurrentProject()->filepath);
  ASSERT_TRUE(context.ok()) << context.status();
  const auto committed_context = ReadText(context->path);
  auto* project = manager_->GetCurrentProject();
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";
  // The configured editing source is exempt; an unbound reference must warn.
  project->rom_filename.clear();
  ASSERT_TRUE(manager_->IsRomHashMismatch());
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));

  EXPECT_TRUE(absl::IsCancelled(manager_->SaveRom()));
  EXPECT_TRUE(manager_->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadText(receipt_), committed_receipt);
  EXPECT_EQ(ReadText(context->path), committed_context);
  manager_->CancelRomWriteConfirm();
  EXPECT_FALSE(manager_->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadText(receipt_), committed_receipt);
  EXPECT_EQ(ReadText(source_), committed_rom);
  EXPECT_EQ(ReadText(context->path), committed_context);

  ASSERT_TRUE(absl::IsCancelled(manager_->SaveRom()));
  manager_->ConfirmRomWrite();
  {
    test::ScopedRomStagingFailure failure;
    EXPECT_FALSE(manager_->ResumePendingRomSave().ok());
  }
  EXPECT_EQ(ReadText(receipt_), committed_receipt);
  EXPECT_EQ(ReadText(source_), committed_rom);
  EXPECT_TRUE(manager_->GetCurrentRom()->dirty());
  const auto retired = ReadReceipt(context->path);
  EXPECT_EQ(retired.at("state"), "rebound");
  EXPECT_TRUE(retired.at("native_commit").is_null());
}

// A project Save rewrites build inputs (the descriptor, and any terrain or
// other drafts), so it is a native Save and publishes a receipt. It binds the
// clean ROM as it is on disk and never rewrites it.
TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectOnlySaveIssuesNativeReceiptWithoutWritingRom) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto original_rom = ReadText(source_);
  const auto rom_time = std::filesystem::last_write_time(source_);
  manager_->GetCurrentProject()->name = "Project-only saved name";
  manager_->MarkCurrentProjectDirty();
  ASSERT_FALSE(manager_->GetCurrentRom()->dirty());
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(manager_->IsCurrentProjectDirty());
  EXPECT_EQ(ReadText(source_), original_rom);
  EXPECT_EQ(std::filesystem::last_write_time(source_), rom_time);
  EXPECT_FALSE(std::filesystem::exists(source_.string() + ".native-save.json"));
  ASSERT_TRUE(std::filesystem::exists(receipt_));
  const auto receipt = ReadReceipt(receipt_);
  EXPECT_EQ(receipt.at("generation"), 1u);
  EXPECT_EQ(receipt.at("operation"), "save");
  EXPECT_TRUE(receipt.at("bindings_complete")) << receipt.dump(2);
  ExpectArtifact(receipt, "rom", source_);
  ExpectArtifact(receipt, "project", manager_->GetCurrentProject()->filepath);
  ExpectProducer(receipt);
  const auto context = core::GetNativeSaveContext(
      source_.string(), manager_->GetCurrentProject()->filepath);
  ASSERT_TRUE(context.ok()) << context.status();
  EXPECT_EQ(ReadReceipt(context->path).at("state"), "committed");
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(manager_->GetCurrentProject()->filepath));
  EXPECT_EQ(reopened.name, "Project-only saved name");
  // Nothing new to persist: Save does not invent another generation.
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 1u);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveRetriesFailedCompletionWithoutNewEdits) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto original_rom = ReadText(source_);
  // A directory at the receipt path makes publication fail after the project
  // bytes are already persisted.
  ASSERT_TRUE(std::filesystem::create_directory(receipt_));
  manager_->GetCurrentProject()->name = "Saved before completion";
  manager_->MarkCurrentProjectDirty();
  const auto failed = manager_->SaveCurrentSession();
  ASSERT_FALSE(failed.ok());
  EXPECT_NE(failed.message().find("Project saved"), std::string::npos)
      << failed;
  EXPECT_NE(failed.message().find("Save again to retry"), std::string::npos)
      << failed;
  EXPECT_EQ(failed.message().find("ROM saved"), std::string::npos) << failed;
  EXPECT_FALSE(manager_->IsCurrentProjectDirty());
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(manager_->GetCurrentProject()->filepath));
  EXPECT_EQ(reopened.name, "Saved before completion");

  std::filesystem::remove(receipt_);
  const auto descriptor = ReadText(manager_->GetCurrentProject()->filepath);
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadText(manager_->GetCurrentProject()->filepath), descriptor);
  EXPECT_EQ(ReadText(source_), original_rom);
  ASSERT_TRUE(std::filesystem::is_regular_file(receipt_));
  const auto receipt = ReadReceipt(receipt_);
  EXPECT_EQ(receipt.at("generation"), 1u);
  ExpectArtifact(receipt, "project", manager_->GetCurrentProject()->filepath);
  ExpectArtifact(receipt, "rom", source_);
}

// A copied project carries the original's receipt. Saving the copy must refuse
// before its descriptor, the ROM or the save context change.
TEST_F(NativeSaveReceiptIntegrationTest,
       CopiedProjectSaveRefusesForeignReceiptBeforeWriting) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  auto* project = manager_->GetCurrentProject();
  const auto original = project->filepath;
  const auto copy = cleanup_.path / "copy" / "project.yaze";
  const auto copy_receipt = copy.string() + ".native-save.json";
  ASSERT_TRUE(std::filesystem::create_directory(copy.parent_path()));
  ASSERT_TRUE(std::filesystem::copy_file(original, copy));
  ASSERT_TRUE(std::filesystem::copy_file(receipt_, copy_receipt));
  const auto descriptor = ReadText(copy);
  const auto receipt = ReadText(receipt_);
  const auto rom = ReadText(source_);
  const auto context = ReadText(context_);
  project->filepath = copy.string();

  const auto expect_refused_unchanged = [&](const absl::Status& refused) {
    ASSERT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
    EXPECT_NE(refused.message().find(ReceiptPathText(receipt_)),
              std::string::npos)
        << refused;
    EXPECT_NE(refused.message().find("Nothing was saved"), std::string::npos)
        << refused;
    EXPECT_EQ(ReadText(copy), descriptor);
    EXPECT_EQ(ReadText(copy_receipt), receipt);
    EXPECT_EQ(ReadText(receipt_), receipt);
    EXPECT_EQ(ReadText(source_), rom);
    EXPECT_EQ(ReadText(context_), context);
  };
  project->name = "Edited in the copy";
  manager_->MarkCurrentProjectDirty();
  expect_refused_unchanged(manager_->SaveCurrentSession());
  EXPECT_TRUE(manager_->IsCurrentProjectDirty());
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  expect_refused_unchanged(manager_->SaveRom());
  EXPECT_TRUE(manager_->GetCurrentRom()->dirty());

  project->filepath = original;
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 2u);
  EXPECT_NE(ReadText(source_), rom);
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(original));
  EXPECT_EQ(reopened.name, "Edited in the copy");
}

TEST_F(NativeSaveReceiptIntegrationTest,
       MalformedReceiptIsStillRefusedAndLeftUnchanged) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  std::ofstream(receipt_, std::ios::binary) << "not a receipt";
  manager_->GetCurrentProject()->name = "Saved beside a malformed receipt";
  manager_->MarkCurrentProjectDirty();
  const auto refused = manager_->SaveCurrentSession();
  ASSERT_FALSE(refused.ok());
  EXPECT_NE(refused.message().find("Invalid prior native save receipt"),
            std::string::npos)
      << refused;
  EXPECT_EQ(ReadText(receipt_), "not a receipt");
}

// A project-only receipt binds the ROM only as this session loaded or last
// wrote it, copier header included; another writer's bytes are never blessed.
TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectOnlySaveRefusesRomChangedOnDiskByAnotherWriter) {
  const auto body = ReadText(source_);
  const std::string header(512, '\x11');
  const auto headered = cleanup_.path / "headered.sfc";
  std::ofstream(headered, std::ios::binary) << header << body;
  ASSERT_OK(manager_->OpenRomOrProject(headered.string()));
  DisableRomWritesForTest();
  ASSERT_TRUE(manager_->GetCurrentRom()->has_copier_header());
  source_ = headered;
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto loaded = ReadText(headered);
  auto external = loaded;
  external[7] = '\x22';
  std::ofstream(headered, std::ios::binary | std::ios::trunc) << external;

  manager_->GetCurrentProject()->name = "Saved over an external ROM edit";
  manager_->MarkCurrentProjectDirty();
  ASSERT_FALSE(manager_->GetCurrentRom()->dirty());
  const auto refused = manager_->SaveCurrentSession();
  ASSERT_FALSE(refused.ok());
  EXPECT_NE(refused.message().find("changed on disk"), std::string::npos)
      << refused;
  EXPECT_NE(refused.message().find("Revert to Saved"), std::string::npos)
      << refused;
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  EXPECT_EQ(ReadText(headered), external);
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  EXPECT_EQ(ReadText(headered), external);

  // Restoring the bytes yaze loaded lets the pending completion publish.
  std::ofstream(headered, std::ios::binary | std::ios::trunc) << loaded;
  ASSERT_OK(manager_->SaveCurrentSession());
  const auto receipt = ReadReceipt(receipt_);
  EXPECT_TRUE(receipt.at("bindings_complete")) << receipt.dump(2);
  ExpectArtifact(receipt, "rom", headered);
  ExpectArtifact(receipt, "project", manager_->GetCurrentProject()->filepath);
}

// Unsaved ROM edits stay a draft: a project-only Save binds the file as last
// loaded and neither writes nor discards the in-memory edits.
TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectOnlySaveKeepsUnsavedRomDraftAndBindsLoadedFile) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto original_rom = ReadText(source_);
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  manager_->GetCurrentProject()->name = "Project saved beside a ROM draft";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->SaveProject());
  EXPECT_TRUE(manager_->GetCurrentRom()->dirty());
  EXPECT_EQ(ReadText(source_), original_rom);
  const auto receipt = ReadReceipt(receipt_);
  EXPECT_TRUE(receipt.at("bindings_complete")) << receipt.dump(2);
  ExpectArtifact(receipt, "rom", source_);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveAsRetriesFailedReceiptWithoutNewEdits) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto old_receipt = ReadText(receipt_);
  const auto destination = cleanup_.path / "relocated.yaze";
  const auto new_receipt =
      std::filesystem::path(destination.string() + ".native-save.json");
  ASSERT_TRUE(std::filesystem::create_directory(new_receipt));
  const auto failed = manager_->SaveProjectAs(destination.string());
  ASSERT_FALSE(failed.ok());
  EXPECT_NE(failed.message().find("Project saved"), std::string::npos)
      << failed;
  EXPECT_EQ(manager_->GetCurrentProject()->filepath, destination.string());
  EXPECT_FALSE(manager_->IsCurrentProjectDirty());
  const auto retired = ReadReceipt(context_);
  EXPECT_EQ(retired.at("state"), "rebound");
  EXPECT_TRUE(retired.at("native_commit").is_null());
  EXPECT_EQ(ReadText(receipt_), old_receipt);

  std::filesystem::remove(new_receipt);
  const auto descriptor = ReadText(destination);
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadText(destination), descriptor);
  const auto receipt = ReadReceipt(new_receipt);
  EXPECT_EQ(receipt.at("operation"), "save_as");
  EXPECT_EQ(receipt.at("generation"), 1u);
  ExpectArtifact(receipt, "project", destination);
  ExpectArtifact(receipt, "rom", source_);
  EXPECT_EQ(ReadReceipt(context_).at("state"), "committed");
}

// Autosave shares Save's boundary: with ROM work pending, the ROM write
// publishes the single receipt; a failed project-only completion is retried
// by the next autosave without new edits.
TEST_F(NativeSaveReceiptIntegrationTest,
       AutosaveDefersProjectReceiptToRomSaveAndRetriesCleanDraft) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  manager_->GetCurrentProject()->name = "Autosaved with the ROM";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager_->AutosaveActiveSession());
  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
  EXPECT_EQ(static_cast<uint8_t>(ReadText(source_)[0x1234]), 0xA5);
  const auto first = ReadReceipt(receipt_);
  EXPECT_EQ(first.at("generation"), 1u);
  EXPECT_EQ(first.at("operation"), "save");
  ExpectArtifact(first, "rom", source_);
  ExpectArtifact(first, "project", manager_->GetCurrentProject()->filepath);

  std::filesystem::remove(receipt_);
  ASSERT_TRUE(std::filesystem::create_directory(receipt_));
  manager_->GetCurrentProject()->name = "Autosaved before completion";
  manager_->MarkCurrentProjectDirty();
  EXPECT_FALSE(manager_->AutosaveActiveSession().ok());
  EXPECT_FALSE(manager_->IsCurrentProjectDirty());
  std::filesystem::remove(receipt_);
  ASSERT_OK(manager_->AutosaveActiveSession());
  const auto retried = ReadReceipt(receipt_);
  ExpectArtifact(retried, "project", manager_->GetCurrentProject()->filepath);
  ExpectArtifact(retried, "rom", source_);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       NativeReceiptExcludesLivePlanningButKeepsAliasedBuildRoles) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto plan = cleanup_.path / "live.plan.json";
  const auto labels = cleanup_.path / "labels.json";
  std::ofstream(plan) << "{\"schema\":\"yaze.plan/1\"}";
  std::ofstream(labels) << "{}";
  auto* project = manager_->GetCurrentProject();
  project->planning.file = plan.string();
  project->labels_filename = labels.string();
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->SaveCurrentSession());
  const auto first = ReadReceipt(receipt_);
  for (const auto& artifact : first.at("artifacts")) {
    EXPECT_NE(artifact.at("role"), "dependency.planning") << first.dump(2);
  }
  ExpectArtifact(first, "dependency.labels_filename", labels);

  // A file that is also a build input stays bound under that role.
  project->planning.file = labels.string();
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->SaveCurrentSession());
  const auto second = ReadReceipt(receipt_);
  EXPECT_EQ(second.at("generation"), 2u);
  ExpectArtifact(second, "dependency.labels_filename", labels);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       NativeReceiptExcludesBuildOutputsInsideOutputFolder) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto out_dir = cleanup_.path / "build_out";
  std::filesystem::create_directories(out_dir);
  const auto sym = out_dir / "oos168x.sym";
  const auto manifest = out_dir / "hack_manifest.json";
  const auto labels = cleanup_.path / "labels.json";
  {
    std::ofstream(sym) << "sym_v1\n";
    std::ofstream(manifest) << "{\"version\":1}\n";
    std::ofstream(labels) << "{}\n";
  }

  auto* project = manager_->GetCurrentProject();
  project->output_folder = out_dir.string();
  project->symbols_filename = sym.string();
  project->hack_manifest_file = manifest.string();
  project->labels_filename = labels.string();
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->SaveCurrentSession());

  const auto receipt = ReadReceipt(receipt_);
  ExpectArtifact(receipt, "dependency.labels_filename", labels);
  for (const auto& artifact : receipt.at("artifacts")) {
    const auto role = artifact.at("role").get<std::string>();
    EXPECT_NE(role, "dependency.symbols_filename") << receipt.dump(2);
    EXPECT_NE(role, "dependency.hack_manifest_file") << receipt.dump(2);
  }

  // Simulating a project build refreshing .sym and hack_manifest.json inside
  // output_folder must not invalidate the committed native save receipt.
  {
    std::ofstream(sym) << "sym_v2_refreshed_by_build\n";
    std::ofstream(manifest) << "{\"version\":2,\"built\":true}\n";
  }
  const auto verified = core::ReadVerifiedCommittedNativeSaveIdentity(
      source_.string(), project->filepath, source_.string());
  EXPECT_TRUE(verified.ok()) << verified.status();
}

TEST_F(NativeSaveReceiptIntegrationTest,
       HeaderedRomReceiptsBindCompleteNativeSaveAndSaveAsBytes) {
  auto body = ReadText(source_);
  ASSERT_EQ(body.size(), 512u * 1024u);
  std::string header(512, '\x5A');
  header.front() = 'S';
  header.back() = 'H';
  const auto headered_source = cleanup_.path / "headered.sfc";
  {
    std::ofstream output(headered_source, std::ios::binary);
    ASSERT_TRUE(output.is_open());
    output << header << body;
    ASSERT_TRUE(output.good());
  }
  ASSERT_OK(manager_->OpenRomOrProject(headered_source.string()));
  DisableRomWritesForTest();
  auto* rom = manager_->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_TRUE(rom->has_copier_header());
  EXPECT_EQ(
      std::string(rom->copier_header().begin(), rom->copier_header().end()),
      header);
  ASSERT_EQ(rom->size(), body.size());

  ASSERT_OK(rom->WriteByte(0x1234, 0xA5));
  body[0x1234] = static_cast<char>(0xA5);
  const auto expected_source = header + body;
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadText(headered_source), expected_source);
  const auto source_receipt =
      ReadReceipt(headered_source.string() + ".native-save.json");
  EXPECT_EQ(source_receipt.at("operation"), "save");
  ExpectArtifact(source_receipt, "rom", headered_source);
  EXPECT_NE(core::ComputeSourceArtifactSha256(expected_source),
            core::ComputeSourceArtifactSha256(body));

  ASSERT_OK(rom->WriteByte(0x1235, 0xB6));
  body[0x1235] = static_cast<char>(0xB6);
  const auto destination = cleanup_.path / "headered-copy.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  EXPECT_EQ(ReadText(destination), header + body);
  EXPECT_EQ(ReadText(headered_source), expected_source);
  const auto destination_receipt =
      ReadReceipt(destination.string() + ".native-save.json");
  EXPECT_EQ(destination_receipt.at("operation"), "save_as");
  ExpectArtifact(destination_receipt, "rom", destination);
  ASSERT_TRUE(rom->has_copier_header());
  EXPECT_EQ(
      std::string(rom->copier_header().begin(), rom->copier_header().end()),
      header);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveAsCommitsNewOwnerWithoutChangingPriorReceiptOrSources) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  ASSERT_OK(manager_->SaveRom());
  const auto committed = ReadReceipt(receipt_);
  ASSERT_TRUE(committed.at("bindings_complete")) << committed.dump(2);
  ASSERT_TRUE(committed.at("binding_errors").empty()) << committed.dump(2);
  ASSERT_EQ(committed.at("generation"), 1u);
  const auto old_project = manager_->GetCurrentProject()->filepath;
  const auto context =
      core::GetNativeSaveContext(source_.string(), old_project);
  ASSERT_TRUE(context.ok()) << context.status();
  const auto context_path = context->path;
  const auto project_bytes = ReadText(old_project);
  const auto receipt_bytes = ReadText(receipt_);
  const auto rom_bytes = ReadText(source_);
  const auto active_context = ReadReceipt(context_path);
  ASSERT_EQ(active_context.at("state"), "committed");
  ASSERT_EQ(active_context.at("native_commit").at("receipt_path"),
            ReceiptPathText(receipt_));
  ASSERT_EQ(active_context.at("native_commit").at("generation"), 1u);

  const auto destination = cleanup_.path / "copy" / "Saved.yaze";
  ASSERT_TRUE(std::filesystem::create_directory(destination.parent_path()));
  ASSERT_OK(manager_->SaveProjectAs(destination.string()));
  // The old owner is retired and Save As completes the new owner's receipt.
  const auto new_receipt_path = destination.string() + ".native-save.json";
  const auto new_receipt = ReadReceipt(new_receipt_path);
  EXPECT_EQ(new_receipt.at("operation"), "save_as");
  EXPECT_EQ(new_receipt.at("generation"), 1u);
  EXPECT_TRUE(new_receipt.at("bindings_complete")) << new_receipt.dump(2);
  ExpectArtifact(new_receipt, "project", destination);
  ExpectArtifact(new_receipt, "rom", source_);
  ExpectProducer(new_receipt);
  const auto rebound = ReadReceipt(context_path);
  EXPECT_EQ(rebound.at("kind"), "yaze.native_save_context.v1");
  EXPECT_EQ(rebound.size(), 7u);
  EXPECT_EQ(rebound.at("editing_source_path"), ReceiptPathText(source_));
  EXPECT_EQ(rebound.at("producer"), active_context.at("producer"));
  EXPECT_EQ(rebound.at("state"), "committed");
  EXPECT_EQ(rebound.at("project_path"), ReceiptPathText(destination));
  EXPECT_EQ(rebound.at("rom_path"), ReceiptPathText(source_));
  EXPECT_EQ(rebound.at("native_commit").at("receipt_path"),
            ReceiptPathText(new_receipt_path));
  EXPECT_EQ(ReadText(old_project), project_bytes);
  EXPECT_EQ(ReadText(receipt_), receipt_bytes);
  EXPECT_EQ(ReadText(source_), rom_bytes);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ContextFailureRefusesSameByteNativeCommit) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto receipt_bytes = ReadText(receipt_);
  const auto context_bytes = ReadText(context_);
  const auto rom_bytes = ReadText(source_);
  const auto alias = cleanup_.path / "original-rom-link.sfc";
  std::filesystem::create_hard_link(source_, alias);
  {
    ScopedPublicationLockFailure failure(context_.parent_path());
    ASSERT_OK(failure.Install());
    const auto saved = manager_->SaveRom();
    EXPECT_FALSE(saved.ok()) << saved;
    EXPECT_TRUE(std::filesystem::equivalent(source_, alias));
    EXPECT_EQ(ReadText(source_), rom_bytes);
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    EXPECT_EQ(ReadText(context_), context_bytes);
  }
  ASSERT_OK(manager_->SaveRom());
  EXPECT_FALSE(std::filesystem::equivalent(source_, alias));
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 2u);
  EXPECT_EQ(ReadReceipt(context_).at("state"), "committed");
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ReceiptFailureAfterSameByteCommitKeepsTransferRetired) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto receipt_bytes = ReadText(receipt_);
  const auto committed = ReadReceipt(receipt_);
  const auto rom_bytes = ReadText(source_);
  const auto alias = cleanup_.path / "original-rom-link.sfc";
  std::filesystem::create_hard_link(source_, alias);
  {
    ScopedPublicationLockFailure failure(receipt_.parent_path());
    ASSERT_OK(failure.Install());
    const auto saved = manager_->SaveRom();
    EXPECT_FALSE(saved.ok()) << saved;
    EXPECT_FALSE(std::filesystem::equivalent(source_, alias));
    EXPECT_EQ(ReadText(source_), rom_bytes);
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    const auto retired = ReadReceipt(context_);
    ASSERT_EQ(retired.at("state"), "rebound") << retired.dump(2);
    EXPECT_TRUE(retired.at("native_commit").is_null());
  }
  ASSERT_OK(manager_->SaveRom());
  const auto recovered = ReadReceipt(receipt_);
  EXPECT_EQ(recovered.at("generation"), 2u);
  EXPECT_NE(recovered.at("operation_id"), committed.at("operation_id"));
  const auto current = ReadReceipt(context_);
  EXPECT_EQ(current.at("state"), "committed");
  EXPECT_EQ(current.at("native_commit").at("generation"), 2u);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveAsFailurePreservesCommittedOwner) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto project = manager_->GetCurrentProject()->filepath;
  const auto project_bytes = ReadText(project);
  const auto receipt_bytes = ReadText(receipt_);
  const auto context_bytes = ReadText(context_);
  const auto rom_bytes = ReadText(source_);
  const auto destination = cleanup_.path / "copy.yaze";
  {
    ScopedPublicationLockFailure failure(context_.parent_path());
    ASSERT_OK(failure.Install());
    EXPECT_FALSE(manager_->SaveProjectAs(destination.string()).ok());
    EXPECT_EQ(manager_->GetCurrentProject()->filepath, project);
    EXPECT_FALSE(std::filesystem::exists(destination));
    EXPECT_EQ(ReadText(project), project_bytes);
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    EXPECT_EQ(ReadText(context_), context_bytes);
    EXPECT_EQ(ReadText(source_), rom_bytes);
  }
  ASSERT_OK(manager_->SaveProjectAs(destination.string()));
  EXPECT_EQ(manager_->GetCurrentProject()->filepath, destination.string());
  const auto rebound = ReadReceipt(context_);
  EXPECT_EQ(rebound.at("state"), "committed");
  EXPECT_EQ(rebound.at("project_path"), ReceiptPathText(destination));
  EXPECT_EQ(ReadText(project), project_bytes);
  EXPECT_EQ(ReadText(receipt_), receipt_bytes);
  EXPECT_EQ(ReadText(source_), rom_bytes);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       SwitchFailurePreservesActiveSessionAndPendingSave) {
  const auto second = cleanup_.path / "second.sfc";
  WriteTestRom(second, "SECOND RECEIPT ROM");
  ASSERT_OK(manager_->OpenRomOrProject(second.string()));
  manager_->SwitchToSession(0);
  ASSERT_EQ(manager_->GetCurrentSessionIndex(), 0u);
  DisableRomWritesForTest();
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto session_id = manager_->GetCurrentSessionId();
  auto* const rom = manager_->GetCurrentRom();
  auto* const second_rom =
      &static_cast<RomSession*>(manager_->session_coordinator()->GetSession(1))
           ->rom;
  const auto receipt_bytes = ReadText(receipt_);
  const auto context_bytes = ReadText(context_);
  const auto rom_bytes = ReadText(source_);
  {
    ScopedPublicationLockFailure failure(context_.parent_path());
    ASSERT_OK(failure.Install());
    manager_->SwitchToSession(1);
    ASSERT_EQ(manager_->GetCurrentSessionId(), session_id);
    manager_->session_coordinator()->SetActiveSessionIndex(1);
    ASSERT_EQ(manager_->GetCurrentSessionId(), session_id);
    EXPECT_EQ(manager_->GetCurrentRom(), rom);
    EXPECT_FALSE(manager_->SetCurrentRom(second_rom).ok());
    ASSERT_EQ(manager_->GetCurrentSessionId(), session_id);
    EXPECT_EQ(manager_->GetCurrentRom(), rom);

    auto* project = manager_->GetCurrentProject();
    project->rom_filename.clear();
    project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
    project->rom_metadata.expected_hash = "deadbeef";
    ASSERT_TRUE(manager_->IsRomHashMismatch());
    ASSERT_OK(rom->WriteByte(0x1234, 0xA5));
    ASSERT_TRUE(absl::IsCancelled(manager_->SaveRom()));
    manager_->session_coordinator()->SwitchToSession(1);
    ASSERT_EQ(manager_->GetCurrentSessionId(), session_id);
    EXPECT_TRUE(manager_->IsRomWriteConfirmPending());
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    EXPECT_EQ(ReadText(context_), context_bytes);
    EXPECT_EQ(ReadText(source_), rom_bytes);
    manager_->CancelRomWriteConfirm();
    EXPECT_FALSE(manager_->IsRomWriteConfirmPending());
  }
  manager_->session_coordinator()->SetActiveSessionIndex(1);
  EXPECT_NE(manager_->GetCurrentSessionId(), session_id);
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), second.string());
  const auto retired = ReadReceipt(context_);
  EXPECT_EQ(retired.at("state"), "rebound");
  EXPECT_TRUE(retired.at("native_commit").is_null());
  EXPECT_EQ(ReadText(receipt_), receipt_bytes);
  EXPECT_EQ(ReadText(source_), rom_bytes);
}

TEST_F(NativeSaveReceiptIntegrationTest, CloseFailurePreservesWorkspace) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto session_id = manager_->GetCurrentSessionId();
  auto* const rom = manager_->GetCurrentRom();
  const auto receipt_bytes = ReadText(receipt_);
  const auto context_bytes = ReadText(context_);
  const auto rom_bytes = ReadText(source_);
  {
    ScopedPublicationLockFailure failure(context_.parent_path());
    ASSERT_OK(failure.Install());
    manager_->CloseRom();
    ASSERT_EQ(manager_->GetActiveSessionCount(), 1u);
    EXPECT_EQ(manager_->GetCurrentSessionId(), session_id);
    EXPECT_EQ(manager_->GetCurrentRom(), rom);
    manager_->session_coordinator()->ClearAllSessions();
    ASSERT_EQ(manager_->GetActiveSessionCount(), 1u);
    EXPECT_FALSE(manager_->session_coordinator()
                     ->DiscardProvisionalSession(session_id)
                     .ok());
    EXPECT_EQ(manager_->GetCurrentRom(), rom);
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    EXPECT_EQ(ReadText(context_), context_bytes);
    EXPECT_EQ(ReadText(source_), rom_bytes);
  }
  manager_->CloseRom();
  EXPECT_EQ(manager_->GetActiveSessionCount(), 0u);
  EXPECT_EQ(manager_->GetCurrentRom(), nullptr);
  const auto retired = ReadReceipt(context_);
  EXPECT_EQ(retired.at("state"), "rebound");
  EXPECT_TRUE(retired.at("native_commit").is_null());
  EXPECT_EQ(ReadText(receipt_), receipt_bytes);
  EXPECT_EQ(ReadText(source_), rom_bytes);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       SessionCreationFailureDoesNotInsertOrActivate) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto session_id = manager_->GetCurrentSessionId();
  auto* const rom = manager_->GetCurrentRom();
  const auto receipt_bytes = ReadText(receipt_);
  const auto context_bytes = ReadText(context_);
  const auto second = cleanup_.path / "second.sfc";
  WriteTestRom(second, "SECOND RECEIPT ROM");
  Rom candidate;
  ASSERT_OK(candidate.LoadFromFile(second.string()));
  {
    ScopedPublicationLockFailure failure(context_.parent_path());
    ASSERT_OK(failure.Install());
    const auto created = manager_->session_coordinator()->CreateSessionFromRom(
        std::move(candidate), second.string());
    EXPECT_FALSE(created.ok());
    ASSERT_EQ(manager_->GetActiveSessionCount(), 1u);
    EXPECT_EQ(manager_->GetCurrentSessionId(), session_id);
    EXPECT_EQ(manager_->GetCurrentRom(), rom);
    EXPECT_TRUE(candidate.is_loaded());
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    EXPECT_EQ(ReadText(context_), context_bytes);
  }
  const auto created = manager_->session_coordinator()->CreateSessionFromRom(
      std::move(candidate), second.string());
  ASSERT_TRUE(created.ok()) << created.status();
  EXPECT_EQ(manager_->GetActiveSessionCount(), 2u);
  EXPECT_NE(manager_->GetCurrentSessionId(), session_id);
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), second.string());
  const auto retired = ReadReceipt(context_);
  EXPECT_EQ(retired.at("state"), "rebound");
  EXPECT_TRUE(retired.at("native_commit").is_null());
  EXPECT_EQ(ReadText(receipt_), receipt_bytes);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       SaveAndContinueRefusalDoesNotSaveTheWrongProject) {
  const auto second = cleanup_.path / "second.sfc";
  const auto target_project = cleanup_.path / "target.yaze";
  WriteTestRom(second, "SECOND RECEIPT ROM");
  ASSERT_OK(manager_->OpenRomOrProject(second.string()));
  DisableRomWritesForTest();
  auto* project = manager_->GetCurrentProject();
  project->name = "Saved target";
  project->metadata.project_id = "native_receipt_target";
  project->filepath = target_project.string();
  project->rom_filename = second.string();
  project->feature_flags = core::FeatureFlags::get();
  ASSERT_OK(project->Save());
  const auto target_bytes = ReadText(target_project);
  project->name = "Unsaved target";
  manager_->MarkCurrentProjectDirty();
  manager_->session_coordinator()->SetActiveSessionIndex(0);
  ASSERT_EQ(manager_->GetCurrentSessionIndex(), 0u);
  DisableRomWritesForTest();
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto active_id = manager_->GetCurrentSessionId();
  const auto active_project = manager_->GetCurrentProject()->filepath;
  const auto active_bytes = ReadText(active_project);
  const auto receipt_bytes = ReadText(receipt_);
  const auto context_bytes = ReadText(context_);
  manager_->GetCurrentProject()->name = "Unsaved active project";
  manager_->MarkCurrentProjectDirty();
  manager_->RemoveSession(1);
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  {
    ScopedPublicationLockFailure failure(context_.parent_path());
    ASSERT_OK(failure.Install());
    manager_->ConfirmPendingUnsavedSessionActionSaveAndContinue();
    EXPECT_EQ(manager_->GetCurrentSessionId(), active_id);
    EXPECT_EQ(manager_->GetActiveSessionCount(), 2u);
    EXPECT_TRUE(manager_->IsCurrentProjectDirty());
    EXPECT_EQ(ReadText(active_project), active_bytes);
    EXPECT_EQ(ReadText(target_project), target_bytes);
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    EXPECT_EQ(ReadText(context_), context_bytes);
  }
  manager_->RemoveSession(1);
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->ConfirmPendingUnsavedSessionActionSaveAndContinue();
  EXPECT_EQ(manager_->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager_->GetCurrentSessionId(), active_id);
  EXPECT_TRUE(manager_->IsCurrentProjectDirty());
  EXPECT_EQ(ReadText(active_project), active_bytes);
  project::YazeProject saved_target;
  ASSERT_OK(saved_target.Open(target_project.string()));
  EXPECT_EQ(saved_target.name, "Unsaved target");
  EXPECT_EQ(ReadText(receipt_), receipt_bytes);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       RevertActivationRefusalDoesNotRevertTheWrongRom) {
  const auto second = cleanup_.path / "second.sfc";
  WriteTestRom(second, "SECOND RECEIPT ROM");
  ASSERT_OK(manager_->OpenRomOrProject(second.string()));
  manager_->SwitchToSession(0);
  ASSERT_EQ(manager_->GetCurrentSessionIndex(), 0u);
  DisableRomWritesForTest();
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  auto* const target_rom = manager_->GetCurrentRom();
  ASSERT_OK(target_rom->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager_->RevertRomToSaved());
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->session_coordinator()->SetActiveSessionIndex(1);
  ASSERT_EQ(manager_->GetCurrentSessionIndex(), 1u);
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  DisableRomWritesForTest();
  const auto other_project = cleanup_.path / "other.yaze";
  auto* project = manager_->GetCurrentProject();
  project->name = "Other active project";
  project->metadata.project_id = "native_receipt_other";
  project->filepath = other_project.string();
  project->rom_filename = second.string();
  project->feature_flags = core::FeatureFlags::get();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  ASSERT_OK(project->Save());
  ASSERT_OK(manager_->SaveRom());
  const auto other_receipt = other_project.string() + ".native-save.json";
  const auto receipt_bytes = ReadText(other_receipt);
  const auto other_context =
      core::GetNativeSaveContext(second.string(), other_project.string());
  ASSERT_TRUE(other_context.ok()) << other_context.status();
  const auto context_bytes = ReadText(other_context->path);
  const auto active_id = manager_->GetCurrentSessionId();
  auto* const active_rom = manager_->GetCurrentRom();
  ASSERT_OK(active_rom->WriteByte(0x1234, 0xB6));
  const auto active_bytes = active_rom->vector();
  const auto target_bytes = target_rom->vector();
  const auto disk_bytes = ReadText(second);
  {
    ScopedPublicationLockFailure failure(other_context->path.parent_path());
    ASSERT_OK(failure.Install());
    manager_->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
    EXPECT_EQ(manager_->GetCurrentSessionId(), active_id);
    EXPECT_EQ(manager_->GetCurrentRom(), active_rom);
    EXPECT_EQ(active_rom->vector(), active_bytes);
    EXPECT_TRUE(active_rom->dirty());
    EXPECT_EQ(target_rom->vector(), target_bytes);
    EXPECT_EQ(ReadText(second), disk_bytes);
    EXPECT_EQ(ReadText(other_receipt), receipt_bytes);
    EXPECT_EQ(ReadText(other_context->path), context_bytes);
  }
  manager_->session_coordinator()->SetActiveSessionIndex(0);
  ASSERT_EQ(manager_->GetCurrentRom(), target_rom);
  ASSERT_OK(manager_->RevertRomToSaved());
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_EQ(target_rom->ReadByte(0x1234).value(), 0u);
  EXPECT_FALSE(target_rom->dirty());
  EXPECT_EQ(active_rom->vector(), active_bytes);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_EQ(ReadText(second), disk_bytes);
  EXPECT_EQ(ReadText(other_receipt), receipt_bytes);
}
#endif  // YAZE_WITH_JSON

class RomLifecycleRebindPolicyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = MakeTempFilePath("yaze_rebind_policy");
    std::filesystem::create_directories(root_ / "Roms");
    std::filesystem::create_directories(root_ / "Other");
    development_ = root_ / "Roms" / "dev.sfc";
    alternate_ = root_ / "Other" / "dev.sfc";
    output_ = root_ / "Roms" / "devx.sfc";
    for (const auto& path : {development_, alternate_, output_}) {
      WriteTestRom(path);
    }
    ASSERT_OK(rom_.LoadFromFile(development_.string()));
    project_.name = "Rebind Policy";
    project_.filepath = (root_ / "project.yaze").string();
    project_.rom_filename = development_.string();
    project_.build_target = output_.string();
    project_.rom_metadata.expected_hash = "unchanged expectation";
    lifecycle_.SetProjectContext(&project_);
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  void LoadManifest() {
    ASSERT_OK(project_.hack_manifest.LoadFromString(R"json({
      "manifest_version": 2,
      "hack_name": "Rebind Policy",
      "build_pipeline": {
        "dev_rom": "Roms/dev.sfc",
        "patched_rom": "Roms/devx.sfc"
      }
    })json"));
  }

  std::filesystem::path root_, development_, alternate_, output_;
  project::YazeProject project_;
  Rom rom_;
  RomLifecycleManager lifecycle_;
};

TEST_F(RomLifecycleRebindPolicyTest, ReadOnlyBlocksEditableSourceAndSaveAs) {
  project_.rom_metadata.write_policy = project::RomWritePolicy::kReadOnly;
  for (bool with_manifest : {false, true}) {
    if (with_manifest)
      LoadManifest();
    // A configured editable source is normally exempt from hash checks.
    for (const std::string expected :
         {std::string(), std::string("deadbeef")}) {
      project_.rom_metadata.expected_hash = expected;
      lifecycle_.ConfirmRomWrite();
      EXPECT_EQ(lifecycle_.CheckRomWritePolicy(&rom_).code(),
                absl::StatusCode::kPermissionDenied);
      EXPECT_EQ(
          lifecycle_.CheckRomWritePolicy(&rom_, alternate_.string()).code(),
          absl::StatusCode::kPermissionDenied);
      EXPECT_EQ(lifecycle_.CheckRomWritePolicy(&rom_, output_.string()).code(),
                absl::StatusCode::kPermissionDenied);
    }
  }
}

TEST_F(RomLifecycleRebindPolicyTest, NoFixedManifestRetainsGenericRebind) {
  rom_.set_filename(alternate_.string());
  for (const auto policy :
       {project::RomWritePolicy::kBlock, project::RomWritePolicy::kWarn,
        project::RomWritePolicy::kAllow}) {
    project_.rom_metadata.write_policy = policy;
    EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
  }
  ASSERT_OK(project_.hack_manifest.LoadFromString(
      R"json({"manifest_version":2,"hack_name":"No fixed development ROM"})json"));
  project_.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
}

TEST_F(RomLifecycleRebindPolicyTest,
       CheckOracleRomSafetyPreSaveAutoReloadsHackManifest) {
  const auto manifest_path = root_ / "Roms" / "hack_manifest.json";
  project_.hack_manifest_file = "Roms/hack_manifest.json";
  ASSERT_FALSE(project_.hack_manifest.loaded());

  // Still missing on disk -> pre-save stays blocked.
  EXPECT_EQ(lifecycle_.CheckOracleRomSafetyPreSave(&rom_).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(project_.hack_manifest.loaded());

  // Once the configured manifest appears on disk, Save auto-reloads it
  // without requiring a manual project reload or restart.
  {
    std::ofstream out(manifest_path);
    ASSERT_TRUE(out.is_open());
    out << R"json({
      "manifest_version": 2,
      "hack_name": "Auto Reload Check",
      "build_pipeline": {
        "dev_rom": "Roms/dev.sfc",
        "patched_rom": "Roms/devx.sfc"
      }
    })json";
  }

  EXPECT_TRUE(lifecycle_.CheckOracleRomSafetyPreSave(&rom_).ok());
  EXPECT_TRUE(project_.hack_manifest.loaded());
}

TEST(RomLifecycleProjectSaveOrchestrationTest,
     CaptureRequiresSessionCoordinator) {
  RomLifecycleManager lifecycle;
  project::YazeProject project;
  EXPECT_FALSE(lifecycle
                   .CaptureProjectEditingSaveBinding(
                       1, /*session_has_pending_rom_work=*/false, project)
                   .ok());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       SaveProjectWorkBeforeRomSaveDefersDuringDescriptorWrite) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  manager_->GetCurrentProject()->name = "Defer during descriptor";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const size_t session_id = manager_->GetCurrentSessionId();
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(*manager_,
                                                              session_id, true);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto save_descriptor = callbacks.save_project_descriptor;
  bool defer_visible_during_descriptor = false;
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        defer_visible_during_descriptor =
            lifecycle.ShouldDeferProjectNativeCompletion();
        return save_descriptor(bound);
      };

  ASSERT_OK(lifecycle.SaveProjectWorkBeforeRomSave(binding, true, callbacks));
  EXPECT_TRUE(defer_visible_during_descriptor);
  EXPECT_FALSE(lifecycle.ShouldDeferProjectNativeCompletion());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       RejectsNestedSaveProjectWorkBeforeRomSaveWithoutClearingDefer) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  manager_->GetCurrentProject()->name = "Nested guard";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const size_t session_id = manager_->GetCurrentSessionId();
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(*manager_,
                                                              session_id, true);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto save_descriptor = callbacks.save_project_descriptor;
  bool outer_defer_during_nested = false;
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        outer_defer_during_nested =
            lifecycle.ShouldDeferProjectNativeCompletion();
        const auto nested =
            lifecycle.SaveProjectWorkBeforeRomSave(bound, true, callbacks);
        EXPECT_FALSE(nested.ok());
        EXPECT_NE(nested.message().find("already in progress"),
                  std::string::npos)
            << nested;
        EXPECT_TRUE(lifecycle.ShouldDeferProjectNativeCompletion());
        return save_descriptor(bound);
      };

  ASSERT_OK(lifecycle.SaveProjectWorkBeforeRomSave(binding, true, callbacks));
  EXPECT_TRUE(outer_defer_during_nested);
  EXPECT_FALSE(lifecycle.ShouldDeferProjectNativeCompletion());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveAbortsWhenSessionChangesDuringCapture) {
  const auto second = cleanup_.path / "second_session.sfc";
  WriteTestRom(second, "SECOND SESSION ROM");
  ASSERT_OK(manager_->OpenRomOrProject(second.string()));
  const size_t other_session_index = manager_->GetCurrentSessionIndex();

  manager_->SwitchToSession(0);
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto descriptor_before =
      ReadText(manager_->GetCurrentProject()->filepath);
  manager_->GetCurrentProject()->name = "Session switch guard";
  manager_->MarkCurrentProjectDirty();

  const size_t bound_session_id = manager_->GetCurrentSessionId();
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(
          *manager_, bound_session_id, false);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto capture = callbacks.capture_editing_state;
  const auto save_descriptor = callbacks.save_project_descriptor;
  bool descriptor_called = false;
  size_t active_id_inside_capture = bound_session_id;
  callbacks.capture_editing_state =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        manager_->session_coordinator()->SwitchToSession(other_session_index);
        active_id_inside_capture = manager_->GetCurrentSessionId();
        return capture(bound);
      };
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        descriptor_called = true;
        return save_descriptor(bound);
      };

  const auto status =
      lifecycle.SaveActiveProjectEditingWork(binding, true, callbacks);
  EXPECT_FALSE(status.ok());
  EXPECT_NE(active_id_inside_capture, bound_session_id);
  EXPECT_FALSE(descriptor_called);
  EXPECT_EQ(ReadText(binding.project_snapshot.filepath), descriptor_before);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveFailsWhenOriginSessionRemovedDuringCapture) {
  const auto second = cleanup_.path / "second_session_close.sfc";
  WriteTestRom(second, "SECOND CLOSE ROM");
  ASSERT_OK(manager_->OpenRomOrProject(second.string()));
  const size_t other_session_index = manager_->GetCurrentSessionIndex();

  manager_->SwitchToSession(0);
  ASSERT_NO_FATAL_FAILURE(BindProject());
  manager_->GetCurrentProject()->name = "Origin removed guard";
  manager_->MarkCurrentProjectDirty();
  const size_t bound_session_id = manager_->GetCurrentSessionId();
  const size_t origin_session_index = 0;

  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(
          *manager_, bound_session_id, false);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto capture = callbacks.capture_editing_state;
  const auto save_descriptor = callbacks.save_project_descriptor;
  bool descriptor_called = false;
  size_t active_id_after_close = bound_session_id;
  callbacks.capture_editing_state =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        manager_->session_coordinator()->SwitchToSession(other_session_index);
        manager_->session_coordinator()->CloseSessionAllowingEmpty(
            origin_session_index);
        active_id_after_close = manager_->GetCurrentSessionId();
        EXPECT_EQ(manager_->session_coordinator()->GetTotalSessionCount(), 1u);
        EXPECT_NE(active_id_after_close, bound_session_id);
        return capture(bound);
      };
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        descriptor_called = true;
        return save_descriptor(bound);
      };

  const auto status =
      lifecycle.SaveActiveProjectEditingWork(binding, true, callbacks);
  EXPECT_FALSE(status.ok());
  EXPECT_NE(active_id_after_close, bound_session_id);
  EXPECT_FALSE(descriptor_called);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveRefusesWhenLiveProjectIdentityChanges) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto descriptor_before =
      ReadText(manager_->GetCurrentProject()->filepath);
  manager_->GetCurrentProject()->name = "Identity guard";
  manager_->MarkCurrentProjectDirty();
  const size_t session_id = manager_->GetCurrentSessionId();
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(
          *manager_, session_id, false);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto save_descriptor = callbacks.save_project_descriptor;
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        manager_->GetCurrentProject()->filepath =
            (cleanup_.path / "other_project.yaze").string();
        return save_descriptor(bound);
      };

  const auto status =
      lifecycle.SaveActiveProjectEditingWork(binding, true, callbacks);
  EXPECT_FALSE(status.ok());
  EXPECT_NE(status.message().find("Project identity changed"),
            std::string::npos)
      << status;
  EXPECT_EQ(ReadText(binding.project_snapshot.filepath), descriptor_before);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveAbortsAfterDescriptorCallbackSwitchesSession) {
  const auto second = cleanup_.path / "second_session_desc.sfc";
  WriteTestRom(second, "SECOND DESC ROM");
  ASSERT_OK(manager_->OpenRomOrProject(second.string()));
  const size_t other_session_index = manager_->GetCurrentSessionIndex();

  manager_->SwitchToSession(0);
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto descriptor_before =
      ReadText(manager_->GetCurrentProject()->filepath);
  manager_->GetCurrentProject()->name = "Descriptor switch guard";
  manager_->MarkCurrentProjectDirty();
  const size_t bound_session_id = manager_->GetCurrentSessionId();

  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(
          *manager_, bound_session_id, false);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto capture = callbacks.capture_editing_state;
  callbacks.capture_editing_state =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound)
      -> absl::Status {
    RETURN_IF_ERROR(capture(bound));
    auto* session = manager_->session_coordinator()->GetActiveRomSession();
    // Make a distinct raw-file save eligible after the descriptor step.
    session->project_file_editor_state.initialized = true;
    session->project_file_editor_state.modified = true;
    return absl::OkStatus();
  };
  bool raw_called = false;
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        manager_->session_coordinator()->SwitchToSession(other_session_index);
        EXPECT_NE(manager_->GetCurrentSessionId(), bound.session_id);
        return absl::OkStatus();
      };
  callbacks.save_raw_project_file =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        raw_called = true;
        return absl::OkStatus();
      };

  const auto status =
      lifecycle.SaveActiveProjectEditingWork(binding, true, callbacks);
  EXPECT_FALSE(status.ok());
  EXPECT_FALSE(raw_called);
  EXPECT_EQ(ReadText(binding.project_snapshot.filepath), descriptor_before);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       RejectsNestedSaveActiveProjectEditingWorkDuringCombinedSave) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  manager_->GetCurrentProject()->name = "Nested active guard";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const size_t session_id = manager_->GetCurrentSessionId();
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(*manager_,
                                                              session_id, true);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto save_descriptor = callbacks.save_project_descriptor;
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        const auto nested =
            lifecycle.SaveActiveProjectEditingWork(bound, true, callbacks);
        EXPECT_FALSE(nested.ok());
        EXPECT_TRUE(lifecycle.ShouldDeferProjectNativeCompletion());
        return save_descriptor(bound);
      };

  ASSERT_OK(lifecycle.SaveProjectWorkBeforeRomSave(binding, true, callbacks));
  EXPECT_FALSE(lifecycle.ShouldDeferProjectNativeCompletion());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       CombinedProjectSaveRestoresDeferralAfterDescriptorFailure) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  manager_->GetCurrentProject()->name = "Defer cleanup on failure";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const size_t session_id = manager_->GetCurrentSessionId();
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(*manager_,
                                                              session_id, true);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto save_descriptor = callbacks.save_project_descriptor;
  callbacks.save_project_descriptor =
      [](const RomLifecycleManager::ProjectEditingSaveBinding&) {
        return absl::InternalError("descriptor failed");
      };

  const auto status =
      lifecycle.SaveProjectWorkBeforeRomSave(binding, true, callbacks);
  EXPECT_FALSE(status.ok());
  EXPECT_FALSE(lifecycle.ShouldDeferProjectNativeCompletion());
  callbacks.save_project_descriptor = save_descriptor;
  ASSERT_OK(lifecycle.SaveProjectWorkBeforeRomSave(binding, true, callbacks));
  EXPECT_FALSE(lifecycle.ShouldDeferProjectNativeCompletion());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       RawRomSaveCurrentSessionAllowsEmptyProjectPaths) {
  ASSERT_TRUE(manager_->GetCurrentProject()->filepath.empty());
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadByteAt(source_, 0x1234), 0xA5);
  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       DirtyRomBaselineChangeStopsBeforeProjectWrite) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto descriptor_before =
      ReadText(manager_->GetCurrentProject()->filepath);
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(
          *manager_, manager_->GetCurrentSessionId(), true);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;
  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto capture = callbacks.capture_editing_state;
  bool descriptor_called = false;
  callbacks.capture_editing_state =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound)
      -> absl::Status {
    RETURN_IF_ERROR(capture(bound));
    auto* session = manager_->session_coordinator()->GetActiveRomSession();
    EXPECT_TRUE(session->rom.dirty());
    EXPECT_TRUE(session->rom_baseline.has_value());
    session->rom_baseline->hashes.sha1 = "replacement-baseline";
    return absl::OkStatus();
  };
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding&) {
        descriptor_called = true;
        return absl::OkStatus();
      };
  const auto status =
      lifecycle.SaveProjectWorkBeforeRomSave(binding, true, callbacks);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_FALSE(descriptor_called);
  EXPECT_TRUE(manager_->GetCurrentRom()->dirty());
  EXPECT_TRUE(manager_->IsCurrentProjectDirty());
  EXPECT_FALSE(lifecycle.ShouldDeferProjectNativeCompletion());
  EXPECT_EQ(ReadText(binding.project_snapshot.filepath), descriptor_before);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       UnloadedSessionProjectEditingPhaseDoesNotRequireRom) {
  manager_->CreateNewSession();
  ASSERT_NE(manager_->GetCurrentRom(), nullptr);
  ASSERT_FALSE(manager_->GetCurrentRom()->is_loaded());
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(
          *manager_, manager_->GetCurrentSessionId(), false);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;
  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  ASSERT_OK(lifecycle.SaveActiveProjectEditingWork(
      binding, false,
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_)));
  EXPECT_FALSE(manager_->GetCurrentRom()->is_loaded());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       AdoptRomHashClearsEditableIdentityMismatchInSha1Format) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  auto* project = manager_->GetCurrentProject();
  project->rom_metadata.expected_hash = std::string(40, 'a');
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  session->project_context = *project;
  // The bound editing source is exempt from the warning, yet graphics layout
  // resolution still refuses it.
  ASSERT_FALSE(manager_->IsRomHashMismatch());
  ASSERT_TRUE(manager_->IsRomIdentityMismatch());
  const auto refused =
      core::ResolveGfxSheetLayout(session->rom, *session->project_context);
  ASSERT_FALSE(refused.ok());
  ASSERT_TRUE(
      absl::StrContains(refused.status().message(), "expected ROM identity"))
      << refused.status();

  ASSERT_OK(manager_->AdoptCurrentRomHashForProject());

  const std::string adopted = project->rom_metadata.expected_hash;
  EXPECT_EQ(adopted.size(), 40u);
  EXPECT_NE(adopted, std::string(40, 'a'));
  EXPECT_FALSE(manager_->IsRomIdentityMismatch());
  EXPECT_EQ(session->project_context->rom_metadata.expected_hash, adopted);
  EXPECT_NE(ReadText(project->filepath).find(adopted), std::string::npos);
  // The identity gate passes; later layout checks may still reject the
  // synthetic test ROM for unrelated reasons.
  const auto layout =
      core::ResolveGfxSheetLayout(session->rom, *session->project_context);
  EXPECT_FALSE(!layout.ok() && absl::StrContains(layout.status().message(),
                                                 "expected ROM identity"))
      << layout.status();
}

TEST_F(NativeSaveReceiptIntegrationTest, AdoptRomHashKeepsCrc32Format) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  auto* project = manager_->GetCurrentProject();
  project->rom_metadata.expected_hash = "deadbeef";
  ASSERT_TRUE(manager_->IsRomIdentityMismatch());

  ASSERT_OK(manager_->AdoptCurrentRomHashForProject());

  EXPECT_EQ(project->rom_metadata.expected_hash.size(), 8u);
  EXPECT_FALSE(manager_->IsRomIdentityMismatch());
  EXPECT_FALSE(manager_->IsRomHashMismatch());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       RawRomAutosaveAllowsEmptyProjectPaths) {
  ASSERT_TRUE(manager_->GetCurrentProject()->filepath.empty());
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager_->AutosaveActiveSession());
  EXPECT_EQ(ReadByteAt(source_, 0x1234), 0xA5);
  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
}

TEST_F(RomLifecycleRebindPolicyTest, GuardedManifestRequiresExactBackingFile) {
  LoadManifest();
  for (const auto policy :
       {project::RomWritePolicy::kBlock, project::RomWritePolicy::kWarn}) {
    project_.rom_metadata.write_policy = policy;
    rom_.set_filename(development_.string());
    EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
    // Same basename and byte-identical content are not the same backing file.
    rom_.set_filename(alternate_.string());
    const auto status = lifecycle_.CheckRomRebindPolicy(&rom_);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_NE(status.message().find("Project source binding"),
              absl::string_view::npos);
    EXPECT_NE(status.message().find(development_.string()),
              absl::string_view::npos);
    EXPECT_NE(status.message().find(alternate_.string()),
              absl::string_view::npos);
    EXPECT_FALSE(lifecycle_.IsRomWriteConfirmPending());
    EXPECT_EQ(project_.rom_filename, development_.string());
    EXPECT_EQ(project_.rom_metadata.expected_hash, "unchanged expectation");
  }
}

TEST_F(RomLifecycleRebindPolicyTest, GuardedManifestAcceptsEquivalentAliases) {
  LoadManifest();
  project_.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  rom_.set_filename((root_ / "Roms" / "." / "dev.sfc").string());
  EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());

  const auto hard_alias = root_ / "hard-alias.sfc";
  std::filesystem::create_hard_link(development_, hard_alias);
  rom_.set_filename(hard_alias.string());
  EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
#ifndef _WIN32
  const auto symlink_alias = root_ / "symlink-alias.sfc";
  std::filesystem::create_symlink(development_, symlink_alias);
  rom_.set_filename(symlink_alias.string());
  EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
#endif
}

#ifndef _WIN32
TEST_F(RomLifecycleRebindPolicyTest,
       ManifestSymlinkKeepsCanonicalBindingWritable) {
  const auto manifest_alias = root_ / "Roms" / "manifest-dev-alias.sfc";
  std::filesystem::create_symlink(development_, manifest_alias);
  ASSERT_OK(project_.hack_manifest.LoadFromString(R"json({
    "manifest_version": 2,
    "hack_name": "Rebind Policy",
    "build_pipeline": {
      "dev_rom": "Roms/manifest-dev-alias.sfc",
      "patched_rom": "Roms/devx.sfc"
    }
  })json"));
  // Swap binds the accepted alias to the canonical development-ROM path.
  rom_.set_filename(std::filesystem::canonical(manifest_alias).string());
  project_.rom_filename = rom_.filename();
  RomSession session(std::move(rom_));
  ASSERT_TRUE(session.rom_baseline.has_value());
  lifecycle_.ActivateRomIdentity(&session);
  ASSERT_FALSE(lifecycle_.current_rom_hash().empty());
  const std::string expected_hash =
      lifecycle_.current_rom_hash() == "00000000" ? "ffffffff" : "00000000";
  project_.rom_metadata.expected_hash = expected_hash;
  ASSERT_EQ(session.rom_baseline->hashes.Match(expected_hash),
            util::RomHashMatch::kMismatch);

  for (const auto policy :
       {project::RomWritePolicy::kBlock, project::RomWritePolicy::kWarn}) {
    project_.rom_metadata.write_policy = policy;
    EXPECT_OK(lifecycle_.CheckRomRebindPolicy(&session.rom));
    EXPECT_OK(lifecycle_.CheckRomWritePolicy(&session.rom));
    EXPECT_FALSE(lifecycle_.IsRomHashMismatch());
    EXPECT_FALSE(lifecycle_.IsRomWriteConfirmPending());
  }
  EXPECT_EQ(project_.rom_metadata.expected_hash, expected_hash);
  EXPECT_EQ(project_.hack_manifest.build_pipeline().dev_rom,
            "Roms/manifest-dev-alias.sfc");
}
#endif

TEST_F(RomLifecycleRebindPolicyTest,
       OutputProtectionAndAllowPolicyAreUnchanged) {
  LoadManifest();
  rom_.set_filename(output_.string());
  for (const auto policy :
       {project::RomWritePolicy::kBlock, project::RomWritePolicy::kWarn}) {
    project_.rom_metadata.write_policy = policy;
    const auto status = lifecycle_.CheckRomRebindPolicy(&rom_);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_NE(status.message().find("build output"), absl::string_view::npos);
  }
  project_.rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
  rom_.set_filename(alternate_.string());
  EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
  EXPECT_EQ(project_.rom_metadata.expected_hash, "unchanged expectation");
}

TEST_F(RomLifecycleRebindPolicyTest,
       DraftBundleNamedRomDoesNotFalseMatchForeignBuildOutput) {
  const auto source_bundle = root_ / "Source.yazeproj";
  const auto draft_bundle = root_ / "Draft.yazeproj";
  std::filesystem::create_directories(source_bundle);
  std::filesystem::create_directories(draft_bundle);
  const auto source_rom = source_bundle / "rom";
  const auto draft_rom = draft_bundle / "rom";
  WriteTestRom(source_rom);
  WriteTestRom(draft_rom);

  Rom loaded_draft_rom;
  ASSERT_OK(loaded_draft_rom.LoadFromFile(draft_rom.string()));

  project::YazeProject draft_project;
  draft_project.name = "Draft Proposal";
  draft_project.filepath = (draft_bundle / "project.yaze").string();
  draft_project.rom_filename = "rom";
  draft_project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_OK(draft_project.hack_manifest.LoadFromString(absl::StrFormat(
      R"json({
    "manifest_version": 2,
    "hack_name": "Draft Proposal",
    "build_pipeline": {
      "dev_rom": "%s",
      "patched_rom": "%s"
    }
  })json",
      source_rom.generic_string(), source_rom.generic_string())));

  RomSession draft_session(std::move(loaded_draft_rom));
  draft_project.rom_metadata.expected_hash =
      draft_session.rom_baseline->hashes.crc32;
  RomLifecycleManager draft_lifecycle;
  draft_lifecycle.SetProjectContext(&draft_project);
  draft_lifecycle.ActivateRomIdentity(&draft_session);

  EXPECT_OK(draft_lifecycle.CheckRomOpenPolicy(&draft_session.rom));
  EXPECT_OK(draft_lifecycle.CheckRomWritePolicy(&draft_session.rom));
}

TEST_F(RomLifecycleRebindPolicyTest,
       SelfContradictoryManifestDevEqualsPatchedDoesNotBlockDevRom) {
  project_.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  project_.build_target.clear();
  ASSERT_OK(project_.hack_manifest.LoadFromString(R"json({
    "manifest_version": 2,
    "hack_name": "Self Contradictory Pipeline",
    "build_pipeline": {
      "dev_rom": "Roms/dev.sfc",
      "patched_rom": "Roms/dev.sfc"
    }
  })json"));

  RomSession dev_session(std::move(rom_));
  project_.rom_metadata.expected_hash = dev_session.rom_baseline->hashes.crc32;
  lifecycle_.ActivateRomIdentity(&dev_session);

  EXPECT_OK(lifecycle_.CheckRomOpenPolicy(&dev_session.rom));
  EXPECT_OK(lifecycle_.CheckRomWritePolicy(&dev_session.rom));
}

TEST(EditorManagerBackingFileIdentityTest,
     RawRomOpenActivatesLexicalAliasOfActiveBackingFile) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path = MakeTempFilePath("yaze_lexical_identity.sfc");
  const auto alias_dir = MakeTempFilePath("yaze_lexical_alias_dir");
  ScopedFileCleanup rom_cleanup{rom_path};
  ScopedDirectoryCleanup alias_cleanup{alias_dir};
  WriteTestRom(rom_path, "LEXICAL IDENTITY");
  ASSERT_TRUE(std::filesystem::create_directory(alias_dir));

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_OK(active_rom->WriteByte(0x100, 0xA5));
  const auto alias_path = alias_dir / ".." / rom_path.filename();
  const auto status = manager->OpenRomOrProject(alias_path.string());

  EXPECT_TRUE(status.ok()) << status;
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  ASSERT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(active_rom->vector()[0x100], 0xA5);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_EQ(manager->GetCurrentRom()->filename(), rom_path.string());
}

TEST(EditorManagerBackingFileIdentityTest,
     RawRomOpenActivatesEquivalentHardLinkOfActiveBackingFile) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path = MakeTempFilePath("yaze_canonical_identity.sfc");
  const auto hard_link_path = MakeTempFilePath("yaze_canonical_alias.sfc");
  ScopedFileCleanup rom_cleanup{rom_path};
  ScopedFileCleanup hard_link_cleanup{hard_link_path};
  WriteTestRom(rom_path, "CANONICAL IDENTITY");

  std::error_code link_ec;
  std::filesystem::create_hard_link(rom_path, hard_link_path, link_ec);
  if (link_ec) {
    GTEST_SKIP() << "Hard links unavailable: " << link_ec.message();
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* const active_rom = manager->GetCurrentRom();
  const auto status = manager->OpenRomOrProject(hard_link_path.string());

  EXPECT_TRUE(status.ok()) << status;
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
}

TEST(EditorManagerBackingFileIdentityTest,
     ProjectOpenRejectsRomOwnedByActiveSessionWithoutReplacingContext) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path = MakeTempFilePath("yaze_project_identity.sfc");
  auto project_path = MakeTempFilePath("yaze_project_identity");
  project_path += ".yaze";
  ScopedFileCleanup rom_cleanup{rom_path};
  ScopedFileCleanup project_cleanup{project_path};
  WriteTestRom(rom_path, "PROJECT IDENTITY");
  WriteTestProject(project_path, rom_path);

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* const active_rom = manager->GetCurrentRom();
  const std::string active_project_path =
      manager->GetCurrentProject()->filepath;

  const auto status = manager->OpenRomOrProject(project_path.string());

  EXPECT_EQ(status.code(), absl::StatusCode::kAlreadyExists) << status;
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(manager->GetCurrentProject()->filepath, active_project_path);
}

TEST(EditorManagerBackingFileIdentityTest,
     SaveRomAsRejectsOtherSessionButAllowsCurrentBackingFileAlias) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_a = MakeTempFilePath("yaze_save_as_owner_a.sfc");
  const auto rom_b = MakeTempFilePath("yaze_save_as_owner_b.sfc");
  const auto alias_dir = MakeTempFilePath("yaze_save_as_alias_dir");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};
  ScopedDirectoryCleanup alias_cleanup{alias_dir};
  WriteTestRom(rom_a, "SAVE AS OWNER A");
  WriteTestRom(rom_b, "SAVE AS OWNER B");
  ASSERT_TRUE(std::filesystem::create_directory(alias_dir));
  const auto rom_a_alias = alias_dir / ".." / rom_a.filename();

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);
  Rom* const rom_b_buffer = manager->GetCurrentRom();
  ASSERT_NE(rom_b_buffer, nullptr);

  const auto collision = manager->SaveRomAs(rom_a_alias.string());
  EXPECT_EQ(collision.code(), absl::StatusCode::kAlreadyExists) << collision;
  EXPECT_EQ(rom_b_buffer->filename(), rom_b.string());
  auto* session_b =
      static_cast<RomSession*>(manager->session_coordinator()->GetSession(1));
  ASSERT_NE(session_b, nullptr);
  EXPECT_EQ(session_b->filepath, rom_b.string());

  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  DisableRomWritesForTest();
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "Save As Current Owner";
  project->filepath =
      (rom_a.parent_path() / "save_as_current_owner.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  project->rom_metadata.expected_hash.clear();

  ASSERT_OK(manager->SaveRomAs(rom_a_alias.string()));
  EXPECT_EQ(manager->GetCurrentRom()->filename(), rom_a_alias.string());
}

TEST(EditorManagerRomWritePolicyTest,
     SaveRomWarnsOnHashMismatchAndConfirmsOnce) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const std::filesystem::path rom_path =
      MakeTempFilePath("yaze_rom_write_policy_warn.sfc");
  ScopedFileCleanup cleanup{rom_path};

  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  const std::string title = "YAZE TEST ROM";
  for (size_t i = 0; i < title.size() && (0x7FC0 + i) < rom_data.size(); ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(rom_data.data()),
              static_cast<std::streamsize>(rom_data.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();  // OpenRomOrProject resets feature flags.

  // Mark a project as opened so the save-time write policy check is active.
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "RomWritePolicyWarn";
  project->filepath = (rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;

  // Ensure we have a baseline ROM hash, then force a mismatch.
  ASSERT_FALSE(manager->GetCurrentRomHash().empty());
  project->rom_metadata.expected_hash = "deadbeef";
  ASSERT_TRUE(manager->IsRomHashMismatch());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_TRUE(rom->is_loaded());

  constexpr uint32_t kPcOffset = 0x1234;
  const uint8_t original = rom_data[kPcOffset];
  const uint8_t mutated = static_cast<uint8_t>(original ^ 0xFF);
  ASSERT_OK(rom->WriteByte(static_cast<int>(kPcOffset), mutated));

  // First save attempt should be blocked awaiting confirmation.
  auto status = manager->SaveRom();
  EXPECT_EQ(status.code(), absl::StatusCode::kCancelled) << status;
  EXPECT_TRUE(manager->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadByteAt(rom_path, static_cast<std::streamoff>(kPcOffset)),
            original);

  // Confirm once and resume the bound request: should save successfully.
  manager->ConfirmRomWrite();
  EXPECT_FALSE(manager->IsRomWriteConfirmPending());

  auto status2 = manager->ResumePendingRomSave();
  EXPECT_TRUE(status2.ok()) << status2.message();
  EXPECT_EQ(ReadByteAt(rom_path, static_cast<std::streamoff>(kPcOffset)),
            mutated);
}

TEST(EditorManagerBackupRestoreTest,
     AutomaticBackupRestoreStagesAndCommitsAReversibleRoundTrip) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_round_trip");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  WriteTestRom(rom_path, "BACKUP RESTORE");
  {
    std::ofstream labels(rom_path.string() + ".labels",
                         std::ios::out | std::ios::trunc);
    ASSERT_TRUE(labels.is_open());
    labels << "[rooms]\n0=On-disk room label\n";
    ASSERT_TRUE(labels.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();

  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);
  active_rom->resource_label()->EditLabel("rooms", "0", "In-memory room label");
  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kOriginal = 0x00;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(active_rom->dirty());
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);

  const auto initial_backups = manager->GetRomBackups();
  ASSERT_EQ(initial_backups.size(), 1u);
  EXPECT_EQ(ReadByteAt(initial_backups.front().path, kPcOffset), kOriginal);

  ASSERT_OK(manager->RestoreRomBackup(initial_backups.front().path));
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(active_rom->filename(),
            std::filesystem::absolute(rom_path).string());
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kOriginal);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_EQ(active_rom->resource_label()->GetLabel("rooms", "0"),
            "In-memory room label");
  EXPECT_EQ(active_rom->resource_label()->filename_,
            std::filesystem::absolute(rom_path).string() + ".labels");
  // Restore is staged: the backing file remains untouched until Save ROM.
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
  auto* const session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  EXPECT_TRUE(session->backup_restore_pending);

  // Autosave is enabled by default, but a staged restore must require an
  // explicit decision even when automatic backups are disabled.
  manager->user_settings().prefs().backup_before_save = false;
  const auto autosave_status = manager->AutosaveActiveSession();
  EXPECT_EQ(autosave_status.code(), absl::StatusCode::kCancelled)
      << autosave_status;
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_TRUE(session->backup_restore_pending);
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
  manager->user_settings().prefs().backup_before_save = true;

  // Backup names include millisecond precision; ensure this second save gets
  // its own entry even on very fast filesystems.
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(active_rom->dirty());
  EXPECT_FALSE(session->backup_restore_pending);
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kOriginal);

  const auto final_backups = manager->GetRomBackups();
  ASSERT_EQ(final_backups.size(), 2u);
  bool preserved_original = false;
  bool preserved_edited = false;
  for (const auto& backup : final_backups) {
    const uint8_t value = ReadByteAt(backup.path, kPcOffset);
    preserved_original |= value == kOriginal;
    preserved_edited |= value == kEdited;
  }
  EXPECT_TRUE(preserved_original);
  EXPECT_TRUE(preserved_edited);
}

TEST(EditorManagerBackupRestoreTest,
     RestoreRefreshesMaterializedDungeonStateInPlace) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_dungeon_state");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  constexpr uint8_t kBackupPalette = 0x03;
  constexpr uint8_t kEditedPalette = 0x2A;
  constexpr uint16_t kBackupEntranceRoom = 0x0012;
  constexpr uint16_t kEditedEntranceRoom = 0x0023;
  constexpr uint16_t kBackupSpawnRoom = 0x0034;
  constexpr uint16_t kEditedSpawnRoom = 0x0045;
  WriteDungeonHeaderTestRom(rom_path, kBackupPalette, kBackupEntranceRoom,
                            kBackupSpawnRoom);

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().dungeon.kUseWorkbench = false;
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));

  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);
  auto* dungeon = static_cast<DungeonEditorV2*>(
      manager->GetCurrentEditorSet()->GetEditor(EditorType::kDungeon));
  ASSERT_NE(dungeon, nullptr);

  dungeon->rooms()[0] = zelda3::LoadRoomHeaderFromRom(active_rom, 0);
  dungeon->rooms()[0].ClearSaveDirtyState();
  ASSERT_EQ(dungeon->rooms()[0].palette(), kBackupPalette);
  auto* const room_before = dungeon->rooms().GetIfMaterialized(0);
  auto* const viewer_before =
      DungeonEditorV2ReloadTestPeer::GetViewerForRoom(dungeon, 0);
  ASSERT_NE(room_before, nullptr);
  ASSERT_NE(viewer_before, nullptr);
  DungeonEditorV2ReloadTestPeer::SyncPanelsToRoom(dungeon, 0);
  auto* const overlay_panel_before =
      DungeonEditorV2ReloadTestPeer::GetOverlayManagerPanel(dungeon);
  ASSERT_NE(overlay_panel_before, nullptr);
  bool* const overlay_toggle_before = viewer_before->mutable_show_grid();
  ASSERT_NE(overlay_toggle_before, nullptr);
  ASSERT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayGridBinding(dungeon),
            overlay_toggle_before);
  ASSERT_TRUE(DungeonEditorV2ReloadTestPeer::HasRoomViewer(*dungeon, 0));
  ASSERT_OK(dungeon->RefreshRomBackedState());

  auto* const entrance_before =
      DungeonEditorV2ReloadTestPeer::GetRegularEntrance(dungeon, 0);
  auto* const spawn_before =
      DungeonEditorV2ReloadTestPeer::GetSpawnPoint(dungeon, 0);
  auto object_editor_before =
      DungeonEditorV2ReloadTestPeer::GetObjectEditor(dungeon);
  ASSERT_NE(object_editor_before, nullptr);
  ASSERT_EQ(dungeon->rooms().GetIfMaterialized(0), room_before);
  ASSERT_EQ(DungeonEditorV2ReloadTestPeer::GetViewerForRoom(dungeon, 0),
            viewer_before);
  ASSERT_EQ(viewer_before->mutable_show_grid(), overlay_toggle_before);
  ASSERT_EQ(object_editor_before->GetMutableRoom(), room_before);
  ASSERT_EQ(entrance_before->room_, kBackupEntranceRoom);
  ASSERT_EQ(spawn_before->room_id, kBackupSpawnRoom);

  ASSERT_OK(active_rom->WriteByte(kDungeonRoom0HeaderPc + 1, kEditedPalette));
  ASSERT_OK(active_rom->WriteShort(zelda3::kEntranceRoom, kEditedEntranceRoom));
  ASSERT_OK(
      active_rom->WriteShort(zelda3::kDungeonSpawnRoom, kEditedSpawnRoom));
  ASSERT_OK(manager->SaveRom());
  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);
  ASSERT_EQ(ReadByteAt(backups.front().path, kDungeonRoom0HeaderPc + 1),
            kBackupPalette);

  ASSERT_OK(dungeon->RefreshRomBackedState());
  ASSERT_EQ(room_before->palette(), kEditedPalette);
  ASSERT_EQ(entrance_before->room_, kEditedEntranceRoom);
  ASSERT_EQ(spawn_before->room_id, kEditedSpawnRoom);
  ASSERT_EQ(dungeon->rooms().GetIfMaterialized(0), room_before);
  ASSERT_EQ(DungeonEditorV2ReloadTestPeer::GetViewerForRoom(dungeon, 0),
            viewer_before);
  ASSERT_TRUE(DungeonEditorV2ReloadTestPeer::HasRoomViewer(*dungeon, 0));

  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  ASSERT_TRUE(active_rom->ReadByte(kDungeonRoom0HeaderPc + 1).ok());
  EXPECT_EQ(*active_rom->ReadByte(kDungeonRoom0HeaderPc + 1), kBackupPalette);
  EXPECT_EQ(dungeon->rooms().GetIfMaterialized(0), room_before);
  EXPECT_EQ(room_before->palette(), kBackupPalette);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetViewerForRoom(dungeon, 0),
            viewer_before);
  EXPECT_EQ(viewer_before->mutable_show_grid(), overlay_toggle_before);
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  ASSERT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayManagerPanel(dungeon),
            overlay_panel_before);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayGridBinding(dungeon),
            overlay_toggle_before);
  EXPECT_EQ(viewer_before->rom(), active_rom);
  EXPECT_EQ(viewer_before->rooms(), &dungeon->rooms());
  auto object_editor_after =
      DungeonEditorV2ReloadTestPeer::GetObjectEditor(dungeon);
  EXPECT_EQ(object_editor_after.get(), object_editor_before.get());
  EXPECT_EQ(object_editor_after->GetMutableRoom(), room_before);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetRegularEntrance(dungeon, 0),
            entrance_before);
  EXPECT_EQ(entrance_before->room_, kBackupEntranceRoom);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetSpawnPoint(dungeon, 0),
            spawn_before);
  EXPECT_EQ(spawn_before->room_id, kBackupSpawnRoom);

  // Desktop/full asset loading reconstructs the dungeon panels and editor
  // system before applying the same in-place room/viewer refresh. Exercise
  // that path explicitly so the replacement panels cannot retain stale
  // bindings after restore.
  object_editor_before.reset();
  ASSERT_OK(active_rom->WriteByte(kDungeonRoom0HeaderPc + 1, kEditedPalette));
  ASSERT_OK(active_rom->WriteShort(zelda3::kEntranceRoom, kEditedEntranceRoom));
  ASSERT_OK(
      active_rom->WriteShort(zelda3::kDungeonSpawnRoom, kEditedSpawnRoom));
  ASSERT_OK(manager->SaveRom());
  AppConfig full_mode_config;
  full_mode_config.startup_editor = "dungeon";
  manager->SetStartupLoadHints(full_mode_config);
  manager->SetAssetLoadMode(AssetLoadMode::kFull);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));

  EXPECT_EQ(dungeon->rooms().GetIfMaterialized(0), room_before);
  EXPECT_EQ(room_before->palette(), kBackupPalette);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetViewerForRoom(dungeon, 0),
            viewer_before);
  auto* const full_mode_overlay_panel =
      DungeonEditorV2ReloadTestPeer::GetOverlayManagerPanel(dungeon);
  ASSERT_NE(full_mode_overlay_panel, nullptr);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayGridBinding(dungeon),
            overlay_toggle_before);
  auto full_mode_object_editor =
      DungeonEditorV2ReloadTestPeer::GetObjectEditor(dungeon);
  ASSERT_NE(full_mode_object_editor, nullptr);
  EXPECT_EQ(full_mode_object_editor->GetMutableRoom(), room_before);
  EXPECT_EQ(entrance_before->room_, kBackupEntranceRoom);
  EXPECT_EQ(spawn_before->room_id, kBackupSpawnRoom);

  // A full reload can skip an already-initialized dungeon editor when another
  // startup surface is active. Its refreshed state must remain marked loaded,
  // otherwise the next activation reconstructs the preserved panels again.
  auto* const full_mode_object_editor_ptr = full_mode_object_editor.get();
  full_mode_object_editor.reset();
  ASSERT_OK(active_rom->WriteByte(kDungeonRoom0HeaderPc + 1, kEditedPalette));
  ASSERT_OK(active_rom->WriteShort(zelda3::kEntranceRoom, kEditedEntranceRoom));
  ASSERT_OK(
      active_rom->WriteShort(zelda3::kDungeonSpawnRoom, kEditedSpawnRoom));
  ASSERT_OK(manager->SaveRom());
  AppConfig inactive_dungeon_config;
  inactive_dungeon_config.startup_editor = "assembly";
  manager->SetStartupLoadHints(inactive_dungeon_config);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));

  auto* const restored_session =
      manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(restored_session, nullptr);
  const size_t dungeon_index = EditorTypeIndex(EditorType::kDungeon);
  EXPECT_TRUE(restored_session->editor_initialized[dungeon_index]);
  EXPECT_TRUE(restored_session->editor_assets_loaded[dungeon_index]);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayManagerPanel(dungeon),
            full_mode_overlay_panel);
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayManagerPanel(dungeon),
            full_mode_overlay_panel);
  auto inactive_full_mode_object_editor =
      DungeonEditorV2ReloadTestPeer::GetObjectEditor(dungeon);
  EXPECT_EQ(inactive_full_mode_object_editor.get(),
            full_mode_object_editor_ptr);
  EXPECT_EQ(inactive_full_mode_object_editor->GetMutableRoom(), room_before);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayGridBinding(dungeon),
            overlay_toggle_before);
  EXPECT_EQ(room_before->palette(), kBackupPalette);
  EXPECT_EQ(entrance_before->room_, kBackupEntranceRoom);
  EXPECT_EQ(spawn_before->room_id, kBackupSpawnRoom);
}

TEST(EditorManagerBackupRestoreTest,
     RestoreRejectsDirtySessionAndAllowsManagedSizeChange) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_guards");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  const auto backup_path = temp_dir / "oracle-copy_backup_manual.sfc";
  const auto corrupt_backup_path = temp_dir / "oracle-copy_backup_corrupt.sfc";
  const auto expanded_backup_path =
      temp_dir / "oracle-copy_backup_size-change.sfc";
  const auto unrelated_path = temp_dir / "unrelated.sfc";
  WriteTestRom(rom_path, "RESTORE GUARDS");
  std::filesystem::copy_file(rom_path, backup_path);
  std::filesystem::copy_file(rom_path, unrelated_path);
  {
    std::ofstream corrupt(corrupt_backup_path,
                          std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(corrupt.is_open());
    corrupt.put('\0');
    ASSERT_TRUE(corrupt.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);
  constexpr uint32_t kPcOffset = 0x1234;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, 0xA5));

  const auto dirty_status = manager->RestoreRomBackup(backup_path.string());
  EXPECT_EQ(dirty_status.code(), absl::StatusCode::kFailedPrecondition)
      << dirty_status;
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), 0xA5);
  active_rom->ClearDirty();

  const auto unrelated_status =
      manager->RestoreRomBackup(unrelated_path.string());
  EXPECT_EQ(unrelated_status.code(), absl::StatusCode::kInvalidArgument)
      << unrelated_status;
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(active_rom->size(), 512u * 1024u);

  const std::string title_before_corrupt_restore = active_rom->title();
  const auto corrupt_status =
      manager->RestoreRomBackup(corrupt_backup_path.string());
  EXPECT_EQ(corrupt_status.code(), absl::StatusCode::kInvalidArgument)
      << corrupt_status;
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(active_rom->size(), 512u * 1024u);
  EXPECT_EQ(active_rom->title(), title_before_corrupt_restore);
  EXPECT_FALSE(active_rom->dirty());

  std::vector<uint8_t> expanded_data(1024 * 1024, 0x00);
  const std::string expanded_title = "RESTORE EXPANDED";
  for (size_t i = 0; i < expanded_title.size(); ++i) {
    expanded_data[0x7FC0 + i] = static_cast<uint8_t>(expanded_title[i]);
  }
  {
    std::ofstream out(expanded_backup_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(expanded_data.data()),
              static_cast<std::streamsize>(expanded_data.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->RestoreRomBackup(expanded_backup_path.string()));
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(active_rom->size(), 1024u * 1024u);
  EXPECT_NE(active_rom->title().find(expanded_title), std::string::npos);
  EXPECT_TRUE(active_rom->dirty());
}

TEST(EditorManagerBackupRestoreTest,
     RestoreRejectsProjectBuildOutputBackingPath) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_build_output");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto dev_rom_path = temp_dir / "oracle-dev.sfc";
  const auto build_rom_path = temp_dir / "oracle-build.sfc";
  WriteTestRom(dev_rom_path, "RESTORE DEV");
  WriteTestRom(build_rom_path, "RESTORE BUILD");

  ASSERT_OK(manager->OpenRomOrProject(build_rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());

  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "Backup Restore Build Output";
  project->filepath = (temp_dir / "project.yaze").string();
  project->rom_filename = dev_rom_path.filename().string();
  project->build_target = build_rom_path.filename().string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;

  const auto restore_status = manager->RestoreRomBackup(backups.front().path);

  EXPECT_EQ(restore_status.code(), absl::StatusCode::kFailedPrecondition)
      << restore_status;
  EXPECT_NE(std::string(restore_status.message()).find("build output"),
            std::string::npos);
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kEdited);
  EXPECT_FALSE(active_rom->dirty());
  EXPECT_FALSE(manager->IsRomBackupRestorePending());
  EXPECT_EQ(ReadByteAt(build_rom_path, kPcOffset), kEdited);
}

TEST(EditorManagerBackupRestoreTest,
     DiscardPendingRomBackupRestoreReloadsBackingWithoutWriting) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_discard");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  WriteTestRom(rom_path, "RESTORE DISCARD");
  {
    std::ofstream labels(rom_path.string() + ".labels",
                         std::ios::out | std::ios::trunc);
    ASSERT_TRUE(labels.is_open());
    labels << "[rooms]\n0=On-disk room label\n";
    ASSERT_TRUE(labels.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);
  active_rom->resource_label()->EditLabel("rooms", "0", "In-memory room label");

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kOriginal = 0x00;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());
  const std::string backing_hash = manager->GetCurrentRomHash();
  const size_t session_id = manager->GetCurrentSessionId();

  const auto no_restore_status = manager->DiscardPendingRomBackupRestore();
  EXPECT_EQ(no_restore_status.code(), absl::StatusCode::kFailedPrecondition)
      << no_restore_status;
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);

  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kOriginal);
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
  EXPECT_NE(manager->GetCurrentRomHash(), backing_hash);

  auto* const session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->backup_restore_pending);
  ASSERT_TRUE(active_rom->dirty());

  ASSERT_OK(manager->DiscardPendingRomBackupRestore());

  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(manager->GetCurrentSessionId(), session_id);
  EXPECT_EQ(active_rom->filename(),
            std::filesystem::absolute(rom_path).string());
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kEdited);
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
  EXPECT_FALSE(active_rom->dirty());
  EXPECT_FALSE(session->backup_restore_pending);
  EXPECT_EQ(manager->GetCurrentRomHash(), backing_hash);
  EXPECT_EQ(active_rom->resource_label()->GetLabel("rooms", "0"),
            "In-memory room label");
}

TEST(EditorManagerBackupRestoreTest,
     DiscardPendingRomBackupRestoreRejectsPendingDungeonMetadata) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir =
      MakeTempFilePath("yaze_backup_restore_discard_pending_room");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  WriteTestRom(rom_path, "DISCARD PENDING ROOM");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kOriginal = 0x00;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());

  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));

  auto* const session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->backup_restore_pending);
  const std::string staged_hash = manager->GetCurrentRomHash();

  auto* const game_data = manager->GetCurrentGameData();
  ASSERT_NE(game_data, nullptr);
  game_data->pit_damage_table.MarkDirty();
  ASSERT_TRUE(game_data->pit_damage_table.dirty());
  auto* const dungeon =
      manager->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
          EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  ASSERT_EQ(dungeon->PendingRoomCount(), 0);
  ASSERT_TRUE(dungeon->HasPendingDungeonChanges());

  const auto discard_status = manager->DiscardPendingRomBackupRestore();

  EXPECT_EQ(discard_status.code(), absl::StatusCode::kFailedPrecondition)
      << discard_status;
  EXPECT_NE(std::string(discard_status.message())
                .find("pending graphics, screen, dungeon, or palette edits"),
            std::string::npos);
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kOriginal);
  EXPECT_EQ(manager->GetCurrentRomHash(), staged_hash);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_TRUE(session->backup_restore_pending);
  EXPECT_TRUE(game_data->pit_damage_table.dirty());
  EXPECT_TRUE(dungeon->HasPendingDungeonChanges());
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
}

TEST(EditorManagerBackupRestoreTest,
     DiscardPendingRomBackupRestoreRejectsPendingPaletteWrite) {
  FeatureFlagsGuard guard;
  PaletteManagerGuard palette_guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir =
      MakeTempFilePath("yaze_backup_restore_discard_pending_palette");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  WriteTestRom(rom_path, "DISCARD PENDING PALETTE");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kOriginal = 0x00;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());

  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));

  auto* const session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->backup_restore_pending);
  const std::string staged_hash = manager->GetCurrentRomHash();

  auto* const game_data = manager->GetCurrentGameData();
  ASSERT_NE(game_data, nullptr);
  auto* const group = game_data->palette_groups.get_group("dungeon_main");
  ASSERT_NE(group, nullptr);
  group->clear();
  gfx::SnesPalette palette;
  palette.AddColor(gfx::SnesColor(0x0100));
  group->AddPalette(palette);
  gfx::PaletteManager::Get().Initialize(game_data);
  ASSERT_OK(gfx::PaletteManager::Get().SetColor("dungeon_main", 0, 0,
                                                gfx::SnesColor(0x1111)));
  ASSERT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges(game_data));

  const auto discard_status = manager->DiscardPendingRomBackupRestore();

  EXPECT_EQ(discard_status.code(), absl::StatusCode::kFailedPrecondition)
      << discard_status;
  EXPECT_NE(std::string(discard_status.message())
                .find("pending graphics, screen, dungeon, or palette edits"),
            std::string::npos);
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kOriginal);
  EXPECT_EQ(manager->GetCurrentRomHash(), staged_hash);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_TRUE(session->backup_restore_pending);
  EXPECT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges(game_data));
  EXPECT_EQ(gfx::PaletteManager::Get().GetColor("dungeon_main", 0, 0).snes(),
            0x1111);
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
}

TEST(EditorManagerBackupRestoreTest,
     DiscardPendingRomBackupRestoreFailureKeepsStagedState) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_discard_failure");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  const auto moved_rom_path = temp_dir / "oracle-copy-moved.sfc";
  WriteTestRom(rom_path, "DISCARD FAILURE");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kOriginal = 0x00;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());

  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));
  auto* const session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->backup_restore_pending);
  const std::string staged_hash = manager->GetCurrentRomHash();
  const std::string staged_title = active_rom->title();
  const size_t staged_size = active_rom->size();

  std::filesystem::rename(rom_path, moved_rom_path);
  const auto discard_status = manager->DiscardPendingRomBackupRestore();

  EXPECT_FALSE(discard_status.ok()) << discard_status;
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(active_rom->filename(),
            std::filesystem::absolute(rom_path).string());
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kOriginal);
  EXPECT_EQ(active_rom->title(), staged_title);
  EXPECT_EQ(active_rom->size(), staged_size);
  EXPECT_EQ(manager->GetCurrentRomHash(), staged_hash);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_TRUE(session->backup_restore_pending);
  EXPECT_EQ(ReadByteAt(moved_rom_path, kPcOffset), kEdited);
}

TEST(EditorManagerBackupRestoreTest,
     SingleSessionCloseDoesNotOfferImpossibleRestoreDiscard) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_single_close");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  WriteTestRom(rom_path, "RESTORE CLOSE");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kOriginal = 0x00;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());

  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));
  auto* const session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->backup_restore_pending);

  manager->CloseCurrentSession();

  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kOriginal);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_TRUE(session->backup_restore_pending);
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
}

TEST(EditorManagerRomWritePolicyTest,
     ReadOnlyBlocksSaveAndSaveAsForConfiguredEditableSource) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  const auto path = MakeTempFilePath("yaze_readonly_project.sfc");
  const auto out = MakeTempFilePath("yaze_readonly_refused.sfc");
  ScopedFileCleanup cleanup{path};
  ScopedFileCleanup out_cleanup{out};
  WriteTestRom(path);
  const auto size_before = std::filesystem::file_size(path);
  const auto byte_before = ReadByteAt(path, 0x1234);
  ASSERT_OK(manager->OpenRomOrProject(path.string()));
  DisableRomWritesForTest();
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "ReadOnlyReference";
  project->filepath = (path.parent_path() / "readonly.yaze").string();
  project->rom_filename = path.string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kReadOnly;
  project->rom_metadata.expected_hash.clear();
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, byte_before ^ 0xFF));
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(manager->SaveRomAs(out.string()).code(),
            absl::StatusCode::kPermissionDenied);
  EXPECT_FALSE(std::filesystem::exists(out));
  EXPECT_EQ(ReadByteAt(path, 0x1234), byte_before);
  EXPECT_EQ(std::filesystem::file_size(path), size_before);
  EXPECT_FALSE(manager->IsRomWriteConfirmPending());
}

TEST(EditorManagerRomWritePolicyTest,
     SaveRomBlocksOnHashMismatchWhenPolicyBlock) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const std::filesystem::path rom_path =
      MakeTempFilePath("yaze_rom_write_policy_block.sfc");
  ScopedFileCleanup cleanup{rom_path};

  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  const std::string title = "YAZE TEST ROM";
  for (size_t i = 0; i < title.size() && (0x7FC0 + i) < rom_data.size(); ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(rom_data.data()),
              static_cast<std::streamsize>(rom_data.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "RomWritePolicyBlock";
  project->filepath = (rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kBlock;

  ASSERT_FALSE(manager->GetCurrentRomHash().empty());
  project->rom_metadata.expected_hash = "deadbeef";
  ASSERT_TRUE(manager->IsRomHashMismatch());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);

  constexpr uint32_t kPcOffset = 0x1234;
  const uint8_t original = rom_data[kPcOffset];
  const uint8_t mutated = static_cast<uint8_t>(original ^ 0xFF);
  ASSERT_OK(rom->WriteByte(static_cast<int>(kPcOffset), mutated));

  auto status = manager->SaveRom();
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_FALSE(manager->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadByteAt(rom_path, static_cast<std::streamoff>(kPcOffset)),
            original);
}

TEST(EditorManagerRomWritePolicyTest,
     EditableProjectTargetBypassesHashMismatchChecks) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const std::filesystem::path dev_rom_path =
      MakeTempFilePath("yaze_project_dev_target.sfc");
  const std::filesystem::path build_rom_path =
      MakeTempFilePath("yaze_project_build_target.sfc");
  ScopedFileCleanup dev_cleanup{dev_rom_path};
  ScopedFileCleanup build_cleanup{build_rom_path};
  WriteTestRom(dev_rom_path, "YAZE DEV TARGET");
  WriteTestRom(build_rom_path, "YAZE BUILD OUT");

  ASSERT_OK(manager->OpenRomOrProject(dev_rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "EditableProjectTarget";
  project->filepath = (dev_rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_filename = dev_rom_path.filename().string();
  project->build_target = build_rom_path.filename().string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  ASSERT_TRUE(
      project->hack_manifest
          .LoadFromString(absl::StrFormat(R"json(
{
  "manifest_version": 2,
  "hack_name": "Editable Project Target",
  "build_pipeline": {
    "dev_rom": "%s",
    "patched_rom": "%s"
  }
}
)json",
                                          dev_rom_path.filename().string(),
                                          build_rom_path.filename().string()))
          .ok());

  ASSERT_FALSE(manager->GetCurrentRomHash().empty());
  project->rom_metadata.expected_hash = "deadbeef";
  EXPECT_FALSE(manager->IsRomHashMismatch());
}

TEST(EditorManagerRomWritePolicyTest,
     SaveRomBlocksWhenLoadedRomMatchesProjectBuildOutput) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const std::filesystem::path dev_rom_path =
      MakeTempFilePath("yaze_build_output_editable.sfc");
  const std::filesystem::path build_rom_path =
      MakeTempFilePath("yaze_build_output_loaded.sfc");
  ScopedFileCleanup dev_cleanup{dev_rom_path};
  ScopedFileCleanup build_cleanup{build_rom_path};
  WriteTestRom(dev_rom_path, "YAZE DEV TARGET");
  WriteTestRom(build_rom_path, "YAZE BUILD OUT");

  ASSERT_OK(manager->OpenRomOrProject(build_rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "BuildOutputLoaded";
  project->filepath = (build_rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_filename = dev_rom_path.filename().string();
  project->build_target = build_rom_path.filename().string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  ASSERT_TRUE(
      project->hack_manifest
          .LoadFromString(absl::StrFormat(R"json(
{
  "manifest_version": 2,
  "hack_name": "Build Output Loaded",
  "build_pipeline": {
    "dev_rom": "%s",
    "patched_rom": "%s"
  }
}
)json",
                                          dev_rom_path.filename().string(),
                                          build_rom_path.filename().string()))
          .ok());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_TRUE(rom->is_loaded());

  constexpr uint32_t kPcOffset = 0x1234;
  const uint8_t original =
      ReadByteAt(build_rom_path, static_cast<std::streamoff>(kPcOffset));
  const uint8_t mutated = static_cast<uint8_t>(original ^ 0xFF);
  ASSERT_OK(rom->WriteByte(static_cast<int>(kPcOffset), mutated));

  auto status = manager->SaveRom();
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_FALSE(manager->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadByteAt(build_rom_path, static_cast<std::streamoff>(kPcOffset)),
            original);
}

TEST(EditorManagerRomWritePolicyTest,
     SaveRomAsPreservesTargetAcrossWriteConfirmation) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto source_path = MakeTempFilePath("yaze_save_as_confirm_source.sfc");
  const auto target_path = MakeTempFilePath("yaze_save_as_confirm_target.sfc");
  ScopedFileCleanup source_cleanup{source_path};
  ScopedFileCleanup target_cleanup{target_path};
  WriteTestRom(source_path);

  ASSERT_OK(manager->OpenRomOrProject(source_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "SaveAsConfirmation";
  project->filepath = (source_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kMutated = 0xA5;
  ASSERT_OK(rom->WriteByte(kPcOffset, kMutated));

  auto status = manager->SaveRomAs(target_path.string());
  EXPECT_EQ(status.code(), absl::StatusCode::kCancelled) << status;
  EXPECT_TRUE(manager->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadByteAt(source_path, kPcOffset), 0x00);
  EXPECT_FALSE(std::filesystem::exists(target_path));

  manager->ConfirmRomWrite();
  auto resumed = manager->ResumePendingRomSave();
  ASSERT_OK(resumed);

  EXPECT_EQ(ReadByteAt(source_path, kPcOffset), 0x00);
  EXPECT_EQ(ReadByteAt(target_path, kPcOffset), kMutated);
  EXPECT_EQ(rom->filename(), target_path.string());
}

TEST(EditorManagerRomWritePolicyTest, SaveRomAsCannotTargetProjectBuildOutput) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto dev_rom_path = MakeTempFilePath("yaze_save_as_policy_dev.sfc");
  const auto build_rom_path = MakeTempFilePath("yaze_save_as_policy_build.sfc");
  ScopedFileCleanup dev_cleanup{dev_rom_path};
  ScopedFileCleanup build_cleanup{build_rom_path};
  WriteTestRom(dev_rom_path, "YAZE DEV TARGET");
  WriteTestRom(build_rom_path, "YAZE BUILD OUT");

  ASSERT_OK(manager->OpenRomOrProject(dev_rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "SaveAsBuildOutputPolicy";
  project->filepath = (dev_rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_filename = dev_rom_path.filename().string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash.clear();
  ASSERT_OK(project->hack_manifest.LoadFromString(absl::StrFormat(
      R"json({
        "manifest_version": 2,
        "hack_name": "Save As Build Output Policy",
        "build_pipeline": {
          "dev_rom": "%s",
          "patched_rom": "%s"
        }
      })json",
      dev_rom_path.filename().string(), build_rom_path.filename().string())));

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  constexpr uint32_t kPcOffset = 0x1234;
  ASSERT_OK(rom->WriteByte(kPcOffset, 0xA5));

  auto status = manager->SaveRomAs(build_rom_path.string());
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_EQ(ReadByteAt(dev_rom_path, kPcOffset), 0x00);
  EXPECT_EQ(ReadByteAt(build_rom_path, kPcOffset), 0x00);
  EXPECT_EQ(rom->filename(), dev_rom_path.string());
}

TEST(EditorManagerRomWritePolicyTest, SaveRomAsRefreshesLifecycleHashAndPath) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto source_path = MakeTempFilePath("yaze_save_as_hash_source.sfc");
  const auto target_path = MakeTempFilePath("yaze_save_as_hash_target.sfc");
  ScopedFileCleanup source_cleanup{source_path};
  ScopedFileCleanup target_cleanup{target_path};
  WriteTestRom(source_path);

  ASSERT_OK(manager->OpenRomOrProject(source_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "SaveAsLifecycleRefresh";
  project->filepath = (source_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_filename = source_path.string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  project->rom_metadata.expected_hash = manager->GetCurrentRomHash();
  const std::string expected_hash = project->rom_metadata.expected_hash;
  EXPECT_FALSE(manager->IsRomHashMismatch());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager->SaveRomAs(target_path.string()));

  EXPECT_EQ(rom->filename(), target_path.string());
  // Our Save As retains the canonical editing-source exemption, while the
  // baseline hash follows committed bytes and the project expectation stays put.
  EXPECT_FALSE(manager->IsRomHashMismatch());
  EXPECT_NE(manager->GetCurrentRomHash(), expected_hash);
  EXPECT_EQ(project->rom_metadata.expected_hash, expected_hash);
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(target_path.string()));
  EXPECT_EQ(manager->GetCurrentRomHash(),
            util::ComputeRomHash(reopened.data(), reopened.size()));
}

TEST(EditorManagerRomWritePolicyTest,
     FailedResumeConsumesHashConfirmationBypass) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto source_path = MakeTempFilePath("yaze_resume_failure_source.sfc");
  const auto target_path = MakeTempFilePath("yaze_resume_failure_target.sfc");
  ScopedFileCleanup source_cleanup{source_path};
  ScopedFileCleanup target_cleanup{target_path};
  WriteTestRom(source_path);

  ASSERT_OK(manager->OpenRomOrProject(source_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "ResumeFailureConsumesBypass";
  project->filepath = (source_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";
  project->hack_manifest.Clear();
  project->hack_manifest_file =
      (source_path.parent_path() / "missing-save-manifest.json").string();

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(0x1234, 0xA5));

  EXPECT_TRUE(absl::IsCancelled(manager->SaveRomAs(target_path.string())));
  manager->ConfirmRomWrite();
  const auto failed_resume = manager->ResumePendingRomSave();
  EXPECT_EQ(failed_resume.code(), absl::StatusCode::kFailedPrecondition)
      << failed_resume;

  // Removing the downstream failure must not let the next, unrelated save
  // inherit the prior confirmation.
  project->hack_manifest_file.clear();
  const auto retry = manager->SaveRom();
  EXPECT_TRUE(absl::IsCancelled(retry)) << retry;
  EXPECT_TRUE(manager->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadByteAt(source_path, 0x1234), 0x00);
  EXPECT_FALSE(std::filesystem::exists(target_path));
}

TEST(EditorManagerRomWritePolicyTest,
     EnabledPotScopeWithoutEditsDoesNotAddUnloadedRoomPrompt) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto source_path = MakeTempFilePath("yaze_prompt_cancel_source.sfc");
  const auto target_path = MakeTempFilePath("yaze_prompt_cancel_target.sfc");
  ScopedFileCleanup source_cleanup{source_path};
  ScopedFileCleanup target_cleanup{target_path};
  WriteTestRom(source_path);

  ASSERT_OK(manager->OpenRomOrProject(source_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().dungeon.kSavePotItems = true;
  ASSERT_NE(manager->GetCurrentEditorSet()->GetEditor(EditorType::kDungeon),
            nullptr);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "LaterPromptCancelConsumesBypass";
  project->filepath = (source_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(0x1234, 0xA5));

  EXPECT_TRUE(absl::IsCancelled(manager->SaveRomAs(target_path.string())));
  manager->ConfirmRomWrite();
  ASSERT_OK(manager->ResumePendingRomSave());
  EXPECT_FALSE(manager->HasPendingPotItemSaveConfirmation());
  EXPECT_EQ(ReadByteAt(source_path, 0x1234), 0x00);
  EXPECT_EQ(ReadByteAt(target_path, 0x1234), 0xA5);
}

TEST(EditorManagerRomWritePolicyTest,
     PendingSaveAsCannotResumeAfterSessionSwitch) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto source_a = MakeTempFilePath("yaze_session_a.sfc");
  const auto source_b = MakeTempFilePath("yaze_session_b.sfc");
  const auto target_a = MakeTempFilePath("yaze_session_a_target.sfc");
  ScopedFileCleanup cleanup_a{source_a};
  ScopedFileCleanup cleanup_b{source_b};
  ScopedFileCleanup cleanup_target{target_a};
  WriteTestRom(source_a, "YAZE SESSION A");
  WriteTestRom(source_b, "YAZE SESSION B");

  ASSERT_OK(manager->OpenRomOrProject(source_a.string()));
  const size_t session_a = manager->GetCurrentSessionIndex();
  ASSERT_OK(manager->OpenRomOrProject(source_b.string()));
  const size_t session_b = manager->GetCurrentSessionIndex();
  const std::string session_b_hash = manager->GetCurrentRomHash();
  ASSERT_NE(session_a, session_b);

  manager->SwitchToSession(session_a);
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "PendingSaveSessionBinding";
  project->filepath = (source_a.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";

  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  EXPECT_TRUE(absl::IsCancelled(manager->SaveRomAs(target_a.string())));
  EXPECT_TRUE(manager->IsRomWriteConfirmPending());

  manager->SwitchToSession(session_b);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_EQ(manager->GetCurrentSessionIndex(), session_b);
  EXPECT_EQ(manager->GetCurrentRomHash(), session_b_hash);

  // Simulate a stale confirmation callback after the session switch. It must
  // not serialize session B or write it to session A's Save As target.
  manager->ConfirmRomWrite();
  const auto stale_resume = manager->ResumePendingRomSave();
  EXPECT_EQ(stale_resume.code(), absl::StatusCode::kFailedPrecondition)
      << stale_resume;
  EXPECT_FALSE(std::filesystem::exists(target_a));
  EXPECT_EQ(ReadByteAt(source_a, 0x1234), 0x00);
  EXPECT_EQ(ReadByteAt(source_b, 0x1234), 0x00);
}

TEST(GraphicsSaveStoplossTest,
     CleanSaveDoesNotMaterializeTheLazyGraphicsEditor) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_path = MakeTempFilePath("yaze_clean_graphics_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteTestRom(rom_path, "CLEAN GRAPHICS SAVE");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveGraphicsSheet = true;

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kGraphics), nullptr);
  EXPECT_FALSE(editor_set->HasPendingGraphicsChanges());
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kGraphics), nullptr);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kGraphics), nullptr);
}

TEST(EditorManagerRomWritePolicyTest,
     CleanSavePreservesContextBoundUnloadedOverworldEditor) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_path = MakeTempFilePath("yaze_clean_lazy_editor_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteTestRom(rom_path, "CLEAN LAZY EDITOR SAVE");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* dungeon_editor = editor_set->GetEditor(EditorType::kDungeon);
  ASSERT_NE(dungeon_editor, nullptr);
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kDungeon),
            dungeon_editor);
  // Project context binding may create the editor without loading its assets.
  auto* const overworld_editor = static_cast<OverworldEditor*>(
      editor_set->GetExistingEditor(EditorType::kOverworld));
  ASSERT_NE(overworld_editor, nullptr);
  EXPECT_FALSE(overworld_editor->overworld().is_loaded());
  const auto original_bytes = manager->GetCurrentRom()->vector();
  const auto original_hash = util::ComputeFileSha1Hex(rom_path.string());

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kDungeon),
            dungeon_editor);
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kOverworld),
            overworld_editor);
  EXPECT_FALSE(overworld_editor->overworld().is_loaded());
  EXPECT_EQ(manager->GetCurrentRom()->vector(), original_bytes);
  EXPECT_EQ(util::ComputeFileSha1Hex(rom_path.string()), original_hash);
}

TEST(EditorManagerRomWritePolicyTest,
     UnrelatedRomSaveAsSkipsContextBoundUnloadedOverworld) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  const auto source = MakeTempFilePath("yaze_unrelated_lazy_save_source.sfc");
  const auto destination =
      MakeTempFilePath("yaze_unrelated_lazy_save_copy.sfc");
  ScopedFileCleanup source_cleanup{source};
  ScopedFileCleanup destination_cleanup{destination};
  WriteTestRom(source, "UNRELATED LAZY SAVE");
  const auto source_hash = util::ComputeFileSha1Hex(source.string());
  ASSERT_OK(manager->OpenRomOrProject(source.string()));
  DisableRomWritesForTest();
  // Keep this unrelated save scope enabled. A context-only editor has no
  // loaded item model to publish, and must not try to read or write it.
  core::FeatureFlags::get().overworld.kSaveOverworldItems = true;
  auto* const editors = manager->GetCurrentEditorSet();
  ASSERT_NE(editors, nullptr);
  auto* const overworld = static_cast<OverworldEditor*>(
      editors->GetExistingEditor(EditorType::kOverworld));
  ASSERT_NE(overworld, nullptr);
  ASSERT_FALSE(overworld->overworld().is_loaded());
  auto* const rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(0x120, 0xA5));
  const auto edited = rom->vector();

  ASSERT_OK(manager->SaveRomAs(destination.string()));

  EXPECT_EQ(editors->GetExistingEditor(EditorType::kOverworld), overworld);
  EXPECT_FALSE(overworld->overworld().is_loaded());
  EXPECT_TRUE(core::FeatureFlags::get().overworld.kSaveOverworldItems);
  EXPECT_EQ(rom->vector(), edited);
  EXPECT_FALSE(rom->dirty());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(destination.string()));
  EXPECT_EQ(reopened.vector(), edited);
  EXPECT_EQ(util::ComputeFileSha1Hex(source.string()), source_hash);
}

TEST(GraphicsSaveStoplossTest,
     PendingSheetsBlockOrRollBackBeforeAnythingReachesDisk) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path = MakeTempFilePath("yaze_pending_graphics_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteTestRom(rom_path, "PENDING GRAPHICS");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, 0x20);
  ASSERT_TRUE(editor_set->HasPendingGraphicsChanges());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_FALSE(rom->dirty());
  EXPECT_TRUE(manager->session_coordinator()->IsSessionModified(
      manager->GetCurrentSessionIndex()));

  manager->Quit();
  EXPECT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->CancelPendingUnsavedSessionAction();

  const bool screen_existed =
      editor_set->GetExistingEditor(EditorType::kScreen) != nullptr;
  const bool dungeon_existed =
      editor_set->GetExistingEditor(EditorType::kDungeon) != nullptr;
  const bool overworld_existed =
      editor_set->GetExistingEditor(EditorType::kOverworld) != nullptr;

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kPendingRomByte = 0xA5;
  ASSERT_OK(rom->WriteByte(kPcOffset, kPendingRomByte));

  // Disabled: blocked before any serializer runs. Enabled: the Graphics
  // editor joins the coordinated save, sheet 0x20 is not loaded, so its save
  // fails and the whole transaction rolls back. The Arena is process-global;
  // clear the sheet so an earlier test cannot leave it loaded.
  auto& arena_sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(0x20);
  ScopedGraphicsSheetRestore restore_sheet(&arena_sheet);
  arena_sheet = gfx::Bitmap();
  ASSERT_FALSE(arena_sheet.is_active());
  for (const bool graphics_scope_enabled : {false, true}) {
    core::FeatureFlags::get().kSaveGraphicsSheet = graphics_scope_enabled;
    const auto status = manager->SaveRom();

    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
    EXPECT_NE(std::string(status.message())
                  .find(graphics_scope_enabled
                            ? "Graphics save refused for sheet(s) 0x20"
                            : "graphics sheet edits are pending"),
              std::string::npos)
        << status;
    EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), 0x00);
    ASSERT_TRUE(rom->ReadByte(kPcOffset).ok());
    EXPECT_EQ(*rom->ReadByte(kPcOffset), kPendingRomByte);
    EXPECT_TRUE(editor_set->HasPendingGraphicsChanges());
  }

  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kScreen) != nullptr,
            screen_existed);
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kDungeon) != nullptr,
            dungeon_existed);
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kOverworld) != nullptr,
            overworld_existed);
}

TEST(GraphicsSaveStoplossTest,
     PaletteOnlyBindingReloadPreservesGroupAndGraphicsEditsWhenRemoved) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  auto fixture = test::BuildOracleGfxSheetTestRom();
  fixture.bytes.resize(0x240000, 0);
  const auto path = MakeTempFilePath("yaze_palette_only_reload.sfc");
  ScopedFileCleanup cleanup{path};
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              fixture.bytes.size());
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(path.string()));
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  auto* project = manager->GetCurrentProject();
  project->rom_address_overrides.addresses = {
      {core::RomAddressKey::kOverworldAuxPaletteExtensionPc, 0x22F900},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionCount, 32},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionAbi, 1}};
  session->project_context = *project;
  ASSERT_OK(manager->EnsureGameDataLoaded());
  ASSERT_EQ(session->game_data.palette_groups.overworld_aux.size(), 52);
  ASSERT_FALSE(session->HasPendingGfxGroupChanges());
  const auto original = session->game_data.main_blockset_ids[0][0];
  session->game_data.main_blockset_ids[0][0] ^= 1;
  ASSERT_TRUE(session->HasPendingGfxGroupChanges());
  const auto before = session->rom.vector();
  for (bool eager : {true, false}) {
    const auto status =
        eager ? ExpandedGraphicsLoadTestPeer::ReloadEager(*manager)
              : ExpandedGraphicsLoadTestPeer::ReloadLazy(*manager);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(session->game_data.main_blockset_ids[0][0], (original ^ 1));
    EXPECT_EQ(session->rom.vector(), before);
  }
  session->game_data.main_blockset_ids[0][0] = original;
  auto* graphics =
      session->editors.GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, 0x20);
  ASSERT_TRUE(session->editors.HasPendingGraphicsChanges());
  const auto revision = session->game_data.sheet_store.Revision(0x20);
  for (bool remove_binding : {false, true}) {
    if (remove_binding) {
      project->rom_address_overrides.addresses.clear();
      session->project_context = *project;
    }
    for (bool eager : {true, false}) {
      const auto status =
          eager ? ExpandedGraphicsLoadTestPeer::ReloadEager(*manager)
                : ExpandedGraphicsLoadTestPeer::ReloadLazy(*manager);
      EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
      EXPECT_TRUE(session->editors.HasPendingGraphicsChanges());
      EXPECT_EQ(session->game_data.sheet_store.Revision(0x20), revision);
      EXPECT_EQ(session->rom.vector(), before);
      ASSERT_TRUE(session->game_data.overworld_palette_layout);
      EXPECT_TRUE(
          session->game_data.overworld_palette_layout->has_aux_extension());
    }
  }
}

TEST(GraphicsSaveStoplossTest,
     ExpandedLayoutLoadsReadOnlyAndRefusesReloadAndSaveWithoutLosingEdits) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  const auto fixture = test::BuildOracleGfxSheetTestRom();
  const auto rom_path = MakeTempFilePath("yaze_expanded_read_only.sfc");
  const auto save_as = MakeTempFilePath("yaze_expanded_refused.sfc");
  ScopedFileCleanup cleanup{rom_path};
  ScopedFileCleanup target_cleanup{save_as};
  {
    std::ofstream out(rom_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              fixture.bytes.size());
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveGraphicsSheet = true;
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  auto* project = manager->GetCurrentProject();
  project->rom_metadata.expected_hash.clear();
  project->rom_metadata.role = project::RomRole::kDev;
  project->workspace_settings.backup_on_save = false;
  ASSERT_OK(project->hack_manifest.LoadFromString(
      test::ExpandedGfxSheetTestManifest(session->rom)));
  session->project_context = *project;
  const auto baseline = *session->rom_baseline;
  const auto rom_before = session->rom.vector();
  const auto disk_hash = util::ComputeFileSha1Hex(rom_path.string());
  ASSERT_OK(manager->EnsureGameDataLoaded());
  ASSERT_TRUE(session->game_data.gfx_sheet_layout.has_value());
  EXPECT_EQ(session->game_data.diagnostics.sheets.size(), 255u);
  EXPECT_EQ(session->rom.vector(), rom_before);
  auto* graphics = manager->GetCurrentEditorSet()->GetEditorAs<GraphicsEditor>(
      EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  for (uint16_t id : {0x20, 0xFE}) {
    GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, id);
  }
  auto edited = std::vector<uint8_t>(4096, 3);
  ASSERT_OK(session->game_data.sheet_store.WriteSheet(0xFE, edited));
  session
      ->ReloadGraphicsDisplay();  // Rehydrate from decoded store, no ROM reload.
  const auto revision = session->game_data.sheet_store.Revision(0xFE);
  const auto pixels = session->game_data.graphics_buffer;
  auto* display = gfx::Arena::Get().mutable_gfx_sheet(0xFE);
  ASSERT_NE(display, nullptr);
  EXPECT_EQ(display->vector(), edited);
  session->ActivateGraphicsDisplay();
  EXPECT_EQ(gfx::Arena::Get().mutable_gfx_sheet(0xFE), display);
  EXPECT_EQ(graphics->PlanGraphicsSave().status().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(ExpandedGraphicsLoadTestPeer::ReloadEager(*manager).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(session->game_data_loaded);
  EXPECT_TRUE(manager->GetCurrentEditorSet()->HasPendingGraphicsChanges());
  ASSERT_OK(session->rom.WriteByte(0x100, 0xA5));
  const auto dirty_rom = session->rom.vector();
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(manager->SaveRomAs(save_as.string()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(session->rom.vector(), dirty_rom);
  EXPECT_TRUE(session->rom.dirty());
  EXPECT_EQ(session->game_data.graphics_buffer, pixels);
  EXPECT_EQ(session->game_data.sheet_store.Revision(0xFE), revision);
  EXPECT_EQ(util::ComputeFileSha1Hex(rom_path.string()), disk_hash);
  EXPECT_FALSE(std::filesystem::exists(save_as));
  EXPECT_EQ(session->rom_baseline->hashes.sha1, baseline.hashes.sha1);
  EXPECT_EQ(session->rom_baseline->editing_source_path,
            baseline.editing_source_path);
}

TEST(GraphicsSaveStoplossTest,
     CurrentIdentityMalformedDfPreservesEagerAndLazySessionState) {
  using Failure = test::ExpandedDfStreamFailure;
  for (const bool eager : {true, false}) {
    for (const auto failure :
         {Failure::kMalformedCopy, Failure::kTruncated, Failure::kWrongSize}) {
      SCOPED_TRACE(eager ? "eager" : "lazy");
      SCOPED_TRACE(static_cast<int>(failure));
      FeatureFlagsGuard guard;
      ScopedImGuiContext imgui;
      auto renderer = std::make_unique<gfx::NullRenderer>();
      auto manager = std::make_unique<EditorManager>();
      InitializeWithIsolatedSettings(*manager, renderer.get());
      manager->SetAssetLoadMode(AssetLoadMode::kLazy);
      auto fixture = test::BuildOracleGfxSheetTestRom();
      const auto rom_path = MakeTempFilePath("yaze_expanded_bad_df.sfc");
      ScopedFileCleanup cleanup{rom_path};
      {
        std::ofstream out(rom_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
                  fixture.bytes.size());
        ASSERT_TRUE(out.good());
      }
      ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
      DisableRomWritesForTest();
      auto* session = manager->session_coordinator()->GetActiveRomSession();
      ASSERT_NE(session, nullptr);
      auto* project = manager->GetCurrentProject();
      project->rom_metadata.expected_hash.clear();
      project->rom_metadata.role = project::RomRole::kDev;
      ASSERT_OK(project->hack_manifest.LoadFromString(
          test::ExpandedGfxSheetTestManifest(session->rom)));
      session->project_context = *project;
      ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
      auto* graphics = manager->GetCurrentEditorSet()->GetGraphicsEditor();
      ASSERT_NE(graphics, nullptr);
      auto& state = GraphicsEditorSaveStoplossTestPeer::State(graphics);
      ASSERT_TRUE(state.modified_sheets.empty());
      state.current_sheet_id = 0xFE;
      state.current_color_index = 5;
      const std::vector<uint8_t> edited(4096, 3);
      ASSERT_OK(session->game_data.sheet_store.WriteSheet(0xFE, edited));
      session->ReloadGraphicsDisplay();
      auto* const display = gfx::Arena::Get().mutable_gfx_sheet(0xFE);
      ASSERT_NE(display, nullptr);
      ASSERT_EQ(display->vector(), edited);
      const auto pixels = session->game_data.graphics_buffer;
      const auto revision = session->game_data.sheet_store.Revision(0xFE);
      const auto state_revisions = state.arena_revisions;
      const auto diagnostics = session->game_data.diagnostics.ToJson();
      const auto editor_initialized = session->editor_initialized;
      const auto editor_loaded = session->editor_assets_loaded;
      const auto original_layout_sha1 =
          session->game_data.gfx_sheet_layout->rom_sha1;
      const auto baseline = *session->rom_baseline;
      const auto disk_hash = util::ComputeFileSha1Hex(rom_path.string());
      auto& palettes = gfx::PaletteManager::Get();
      ASSERT_TRUE(palettes.IsManaging(&session->game_data));
      const auto palette_revision = palettes.ColorRevision(&session->game_data);
      test::CorruptExpandedDfStream(fixture, failure);
      for (size_t i = 0; i < fixture.bytes.size(); ++i) {
        if (fixture.bytes[i] != session->rom.data()[i])
          ASSERT_OK(session->rom.WriteByte(i, fixture.bytes[i]));
      }
      // Avoid the fixture's main-group table at PC000000..000127, so this
      // control reaches stream decoding rather than the pending-group guard.
      ASSERT_OK(session->rom.WriteByte(0x1000, 0xA5));
      ASSERT_FALSE(session->HasPendingGfxGroupChanges());
      ASSERT_FALSE(session->editors.HasPendingGraphicsChanges());
      const auto dirty_rom = session->rom.vector();
      ASSERT_OK(project->hack_manifest.LoadFromString(
          test::ExpandedGfxSheetTestManifest(session->rom)));
      session->project_context = *project;
      const auto resolved = core::ResolveGfxSheetLayout(session->rom, *project);
      ASSERT_TRUE(resolved.ok()) << resolved.status();
      EXPECT_EQ(resolved->rom_sha1,
                util::ComputeSha1Hex(session->rom.data(), session->rom.size()));
      const auto status =
          eager ? ExpandedGraphicsLoadTestPeer::ReloadEager(*manager)
                : ExpandedGraphicsLoadTestPeer::ReloadLazy(*manager);
      const auto expected_code = failure == Failure::kMalformedCopy
                                     ? absl::StatusCode::kInvalidArgument
                                 : failure == Failure::kTruncated
                                     ? absl::StatusCode::kOutOfRange
                                     : absl::StatusCode::kDataLoss;
      EXPECT_EQ(status.code(), expected_code);
      EXPECT_NE(std::string(status.message()).find("Graphics sheet 0xDF"),
                std::string::npos)
          << status;
      EXPECT_TRUE(session->game_data_loaded);
      EXPECT_EQ(session->editor_initialized, editor_initialized);
      EXPECT_EQ(session->editor_assets_loaded, editor_loaded);
      EXPECT_EQ(session->game_data.graphics_buffer, pixels);
      EXPECT_EQ(session->game_data.sheet_store.Revision(0xFE), revision);
      EXPECT_EQ(session->game_data.gfx_sheet_layout->rom_sha1,
                original_layout_sha1);
      EXPECT_EQ(session->game_data.diagnostics.ToJson(), diagnostics);
      EXPECT_EQ(state.arena_revisions, state_revisions);
      EXPECT_EQ(state.current_sheet_id, 0xFE);
      EXPECT_EQ(state.current_color_index, 5);
      EXPECT_TRUE(state.modified_sheets.empty());
      EXPECT_EQ(gfx::Arena::Get().gfx_sheets_owner(), &session->game_data);
      EXPECT_EQ(gfx::Arena::Get().mutable_gfx_sheet(0xFE), display);
      EXPECT_EQ(display->vector(), edited);
      EXPECT_TRUE(palettes.IsManaging(&session->game_data));
      EXPECT_EQ(palettes.ColorRevision(&session->game_data), palette_revision);
      EXPECT_EQ(session->rom.vector(), dirty_rom);
      EXPECT_TRUE(session->rom.dirty());
      EXPECT_EQ(session->rom_baseline->hashes.sha1, baseline.hashes.sha1);
      EXPECT_EQ(session->rom_baseline->editing_source_path,
                baseline.editing_source_path);
      EXPECT_EQ(util::ComputeFileSha1Hex(rom_path.string()), disk_hash);
    }
  }
}

TEST(GraphicsSaveStoplossTest,
     RepeatedExpandedReplacementRetiresTemporaryPreflightSurfaces) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  const auto fixture = test::BuildOracleGfxSheetTestRom();
  const auto rom_path = MakeTempFilePath("yaze_expanded_replacement.sfc");
  ScopedFileCleanup cleanup{rom_path};
  {
    std::ofstream out(rom_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              fixture.bytes.size());
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  auto* project = manager->GetCurrentProject();
  project->rom_metadata.expected_hash.clear();
  project->rom_metadata.role = project::RomRole::kDev;
  project->rom_filename = rom_path.string();
  ASSERT_OK(project->hack_manifest.LoadFromString(
      test::ExpandedGfxSheetTestManifest(session->rom)));
  session->project_context = *project;
  ASSERT_OK(manager->EnsureGameDataLoaded());
  const auto expected_sha1 =
      util::ComputeSha1Hex(session->rom.data(), session->rom.size());
  const auto disk_sha1 = util::ComputeFileSha1Hex(rom_path.string());
  const auto session_id = session->session_id();
  auto& arena = gfx::Arena::Get();
  const auto active_surfaces =
      arena.GetSurfaceCount() - arena.GetPooledSurfaceCount();
  for (int iteration = 0; iteration < 3; ++iteration) {
    SCOPED_TRACE(iteration);
    Rom replacement;
    ASSERT_OK(replacement.LoadFromFile(rom_path.string()));
    ASSERT_OK(ExpandedGraphicsLoadTestPeer::Replace(
        *manager, std::move(replacement), rom_path.string()));
    ASSERT_EQ(manager->session_coordinator()->GetActiveRomSession(), session);
    EXPECT_EQ(session->session_id(), session_id);
    EXPECT_TRUE(session->game_data_loaded);
    ASSERT_TRUE(session->game_data.gfx_sheet_layout.has_value());
    EXPECT_TRUE(session->game_data.gfx_sheet_layout->explicit_layout);
    EXPECT_EQ(session->game_data.gfx_sheet_layout->rom_sha1, expected_sha1);
    EXPECT_EQ(session->game_data.diagnostics.sheets.size(), 255u);
    EXPECT_EQ(session->rom.vector(), fixture.bytes);
    EXPECT_FALSE(session->rom.dirty());
    EXPECT_EQ(session->rom_baseline->hashes.sha1, expected_sha1);
    EXPECT_EQ(arena.gfx_sheets_owner(), &session->game_data);
    for (uint16_t id : {0xDF, 0xFE}) {
      const std::vector<uint8_t> expected(4096, static_cast<uint8_t>(id & 7));
      EXPECT_EQ(session->game_data.raw_gfx_sheets[id], expected);
      EXPECT_EQ(session->game_data.gfx_bitmaps[id].vector(), expected);
      const auto pixels = session->game_data.sheet_store.Sheet(id);
      ASSERT_EQ(pixels.size(), expected.size());
      EXPECT_TRUE(std::equal(pixels.begin(), pixels.end(), expected.begin()));
      ASSERT_NE(arena.mutable_gfx_sheet(id), nullptr);
      EXPECT_EQ(arena.mutable_gfx_sheet(id)->vector(), expected);
    }
    EXPECT_FALSE(session->game_data.sheet_store.HasSheet(0xFF));
    // Pool warmup may retain reusable surfaces. The unpooled population must
    // remain constant on every success; repeated validation cannot accumulate.
    EXPECT_EQ(arena.GetSurfaceCount() - arena.GetPooledSurfaceCount(),
              active_surfaces)
        << "total=" << arena.GetSurfaceCount()
        << " pooled=" << arena.GetPooledSurfaceCount();
    EXPECT_EQ(util::ComputeFileSha1Hex(rom_path.string()), disk_sha1);
  }
}

TEST(GraphicsSaveStoplossTest, EnabledSaveWritesTheEditedSheetToDisk) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  constexpr uint16_t kSheetId = 0x20;
  auto fixture = test::BuildGfxSheetTestRom();
  const std::string title = "GFX WRITEBACK";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  fixture.bytes[0x7FD9] = 0x01;  // US pointer tables
  const auto rom_path = MakeTempFilePath("yaze_graphics_writeback.sfc");
  ScopedFileCleanup cleanup{rom_path};
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              static_cast<std::streamsize>(fixture.bytes.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveGraphicsSheet = true;
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);

  // A smaller edit of the stored sheet, so it fits in place without a
  // manifest-registered free region.
  auto edited = fixture.sheets.at(kSheetId);
  std::fill(edited.begin(), edited.begin() + 0x100, 0x00);
  auto indexed = gfx::SnesTo8bppSheet(edited, /*bpp=*/3);
  auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
  ScopedGraphicsSheetRestore restore_sheet(&sheet);
  sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
               gfx::kTilesheetDepth, indexed);
  ASSERT_TRUE(sheet.is_active());
  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, kSheetId);

  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(editor_set->HasPendingGraphicsChanges());

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  auto readback = zelda3::ReadGfxSheetData(reopened, kSheetId);
  ASSERT_TRUE(readback.ok()) << readback.status();
  EXPECT_EQ(*readback, edited);
  for (uint16_t other = 0; other < zelda3::kGfxSheetCount; ++other) {
    if (other == kSheetId) {
      continue;
    }
    auto data = zelda3::ReadGfxSheetData(reopened, other);
    ASSERT_TRUE(data.ok()) << other;
    EXPECT_EQ(*data, fixture.sheets.at(other)) << "sheet " << other;
  }
}

// Found in review: the Arena is shared by every open ROM, and the pixel
// editor can hold indices up to 15 while a 3bpp sheet stores 0-7. A ROM read
// through Oracle's expanded sheet table would be packed through the vanilla
// arrays. All must refuse the save and leave the ROM on disk unchanged.
TEST(GraphicsSaveStoplossTest, SaveRefusesForeignSheetsAndColorsAboveSeven) {
  enum class Case { kForeignOwner, kColorAboveSeven, kOracleExpandedTable };
  for (const Case refusal : {Case::kForeignOwner, Case::kColorAboveSeven,
                             Case::kOracleExpandedTable}) {
    const bool foreign_owner = refusal == Case::kForeignOwner;
    SCOPED_TRACE(static_cast<int>(refusal));
    FeatureFlagsGuard guard;
    ScopedImGuiContext imgui;

    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;

    constexpr uint16_t kSheetId = 0x20;
    auto fixture = test::BuildGfxSheetTestRom();
    const std::string title = "GFX REFUSAL";
    std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
    fixture.bytes[0x7FD9] = 0x01;  // US pointer tables
    const auto rom_path = MakeTempFilePath("yaze_graphics_refusal.sfc");
    ScopedFileCleanup cleanup{rom_path};
    {
      std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
                static_cast<std::streamsize>(fixture.bytes.size()));
      ASSERT_TRUE(out.good());
    }

    ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
    DisableRomWritesForTest();
    core::FeatureFlags::get().kSaveGraphicsSheet = true;
    auto* project = manager->GetCurrentProject();
    ASSERT_NE(project, nullptr);
    project->workspace_settings.backup_on_save = false;
    project->rom_metadata.expected_hash.clear();

    auto* editor_set = manager->GetCurrentEditorSet();
    ASSERT_NE(editor_set, nullptr);
    auto* graphics =
        editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
    ASSERT_NE(graphics, nullptr);

    auto edited = fixture.sheets.at(kSheetId);
    std::fill(edited.begin(), edited.begin() + 0x100, 0x00);
    auto indexed = gfx::SnesTo8bppSheet(edited, /*bpp=*/3);
    if (refusal == Case::kColorAboveSeven) {
      indexed[0] = 9;
    }
    if (refusal == Case::kOracleExpandedTable) {
      graphics->game_data()->gfx_sheet_table.oracle_expanded = true;
    }
    auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
    ScopedGraphicsSheetRestore restore_sheet(&sheet);
    sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                 gfx::kTilesheetDepth, indexed);
    GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
    GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, kSheetId);

    const void* owner = gfx::Arena::Get().gfx_sheets_owner();
    ASSERT_NE(owner, nullptr);
    int other_rom_game_data = 0;
    if (foreign_owner) {
      gfx::Arena::Get().set_gfx_sheets_owner(&other_rom_game_data);
    }
    const absl::Status status = manager->SaveRom();
    gfx::Arena::Get().set_gfx_sheets_owner(owner);

    EXPECT_FALSE(status.ok());
    const char* expected = "another open ROM";
    if (refusal == Case::kColorAboveSeven) {
      expected = "above index 7";
    } else if (refusal == Case::kOracleExpandedTable) {
      expected = "expanded sheet table";
    }
    EXPECT_THAT(std::string(status.message()), ::testing::HasSubstr(expected));
    std::ifstream in(rom_path, std::ios::binary);
    const std::vector<uint8_t> disk((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    EXPECT_EQ(disk, fixture.bytes);
  }
}

// The Sheet Browser's PNG path end to end: export the Arena sheet, edit one
// pixel, preview and apply the import, then save through the graphics
// write-back and read the sheet back from disk.
void ExpectPngPixelEditSurvivesSave(EditorManager* manager, uint16_t sheet_id,
                                    const std::filesystem::path& rom_path) {
  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  const auto& sheet = gfx::Arena::Get().gfx_sheets()[sheet_id];
  ASSERT_TRUE(sheet.is_active());
  const std::vector<uint8_t> before = sheet.vector();

  const auto palette = zelda3::GrayscaleSheetPalette();
  auto png = ExportSheetPixelsPng(sheet_id, before, palette);
  ASSERT_TRUE(png.ok()) << png.status();
  auto image = util::DecodePng(*png);
  ASSERT_TRUE(image.ok()) << image.status();
  constexpr int kX = 37;
  constexpr int kY = 11;
  const uint8_t new_index = (before[kY * 128 + kX] + 1) % 8;
  image->indices[kY * image->width + kX] = new_index;
  auto edited_png = util::EncodeIndexedPng(image->width, image->height,
                                           image->indices, image->palette);
  ASSERT_TRUE(edited_png.ok());

  auto preview = PreviewSheetPngImport(sheet_id, before, *edited_png, palette);
  ASSERT_TRUE(preview.ok()) << preview.status();
  ASSERT_EQ(preview->changed_tiles.size(), 1u);
  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  ASSERT_TRUE(ApplySheetPngImport(
                  *preview, GraphicsEditorSaveStoplossTestPeer::State(graphics),
                  nullptr)
                  .ok());
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(editor_set->HasPendingGraphicsChanges());

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  auto readback = zelda3::ReadGfxSheetData(reopened, sheet_id);
  ASSERT_TRUE(readback.ok()) << readback.status();
  auto expected = before;
  expected[kY * 128 + kX] = new_index;
  EXPECT_EQ(gfx::SnesTo8bppSheet(*readback, /*bpp=*/3), expected);
}

TEST(GraphicsSaveStoplossTest, PngImportSavesThroughTheGraphicsWriteBack) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  constexpr uint16_t kSheetId = 0x20;
  auto fixture = test::BuildGfxSheetTestRom();
  const std::string title = "GFX PNG IMPORT";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  fixture.bytes[0x7FD9] = 0x01;  // US pointer tables
  const auto rom_path = MakeTempFilePath("yaze_graphics_png_import.sfc");
  ScopedFileCleanup cleanup{rom_path};
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              static_cast<std::streamsize>(fixture.bytes.size()));
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveGraphicsSheet = true;
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  // Lazy mode does not load the sheets; put this ROM's sheet in the Arena
  // and claim it, as a full load does.
  auto* editor_set = manager->GetCurrentEditorSet();
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
  ScopedGraphicsSheetRestore restore_sheet(&sheet);
  sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
               gfx::kTilesheetDepth,
               gfx::SnesTo8bppSheet(fixture.sheets.at(kSheetId), /*bpp=*/3));
  gfx::Arena::Get().set_gfx_sheets_owner(graphics->game_data());

  ExpectPngPixelEditSurvivesSave(manager.get(), kSheetId, rom_path);
}

// Same flow on a scratch copy of an Oracle of Secrets project (never the
// real one): YAZE_TEST_ORACLE_PROJECT_COPY names its .yaze file, whose ROM
// and custom_collision.json are copies. Skipped when unset.
TEST(GraphicsSaveStoplossTest, PngImportOnOracleProjectCopy) {
  const char* project_env = std::getenv("YAZE_TEST_ORACLE_PROJECT_COPY");
  if (project_env == nullptr || *project_env == '\0') {
    GTEST_SKIP() << "YAZE_TEST_ORACLE_PROJECT_COPY is not set";
  }
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kFull);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_OK(manager->OpenRomOrProject(project_env));
  core::FeatureFlags::get().kSaveGraphicsSheet = true;
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  const std::filesystem::path rom_path =
      project->GetAbsolutePath(project->rom_filename);
  ASSERT_TRUE(std::filesystem::exists(rom_path)) << rom_path;

  // Sheet 0x92 (Stalfos): a compressed 3bpp sprite sheet.
  ExpectPngPixelEditSurvivesSave(manager.get(), 0x92, rom_path);
}

// Fills block 0 (16x16) of an indexed sheet with seeded noise in colors 0-7,
// so the sheet no longer compresses into its old slot.
std::vector<uint8_t> WithNoisyBlock0(std::vector<uint8_t> pixels,
                                     uint32_t seed) {
  std::mt19937 rng(seed);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      pixels[y * 128 + x] = static_cast<uint8_t>(rng() % 8);
    }
  }
  return pixels;
}

// Plan, save and reopen a sheet that has to move: the preflight names the
// new address, the save relocates it there, and the reopened ROM decodes the
// edited pixels from that address.
void ExpectRelocatedSheetSurvivesSave(EditorManager* manager, uint16_t sheet_id,
                                      const std::filesystem::path& rom_path,
                                      uint32_t region_begin,
                                      uint32_t region_end) {
  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(sheet_id);
  ASSERT_TRUE(sheet.is_active());
  const auto edited = WithNoisyBlock0(sheet.vector(), /*seed=*/0x5A5A);
  sheet.set_data(edited);
  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, sheet_id);

  // Close the read handle before manager->SaveRom() replaces rom_path below:
  // on Windows an open handle without FILE_SHARE_DELETE blocks the atomic
  // move of the saved ROM into place.
  std::vector<uint8_t> disk_before;
  {
    std::ifstream before_in(rom_path, std::ios::binary);
    disk_before.assign((std::istreambuf_iterator<char>(before_in)),
                       std::istreambuf_iterator<char>());
  }
  auto plan = graphics->PlanGraphicsSave();
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->size(), 1u);
  const GraphicsSavePlanEntry entry = plan->front();
  ASSERT_TRUE(entry.refusal.empty()) << entry.refusal;
  EXPECT_EQ(entry.placement, zelda3::GfxSheetPlacement::kRelocated);
  EXPECT_GE(entry.new_pc, region_begin);
  EXPECT_LT(entry.new_pc, region_end);
  EXPECT_GT(entry.new_stored_size, 0u);
  {
    std::ifstream in(rom_path, std::ios::binary);
    const std::vector<uint8_t> disk((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    EXPECT_EQ(disk, disk_before) << "the plan must not write";
  }

  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(editor_set->HasPendingGraphicsChanges());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  auto pc = zelda3::ReadGfxSheetPc(reopened, sheet_id);
  ASSERT_TRUE(pc.ok()) << pc.status();
  EXPECT_EQ(*pc, entry.new_pc);
  auto readback = zelda3::ReadGfxSheetData(reopened, sheet_id);
  ASSERT_TRUE(readback.ok()) << readback.status();
  EXPECT_EQ(gfx::SnesTo8bppSheet(*readback, /*bpp=*/3), edited);
}

TEST(GraphicsSaveStoplossTest, RelocatedSheetIsPlannedSavedAndReopened) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  constexpr uint16_t kSheetId = 0x20;
  auto fixture = test::BuildGfxSheetTestRom();
  const std::string title = "GFX RELOCATE";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  fixture.bytes[0x7FD9] = 0x01;  // US pointer tables
  const auto rom_path = MakeTempFilePath("yaze_graphics_relocate.sfc");
  ScopedFileCleanup cleanup{rom_path};
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              static_cast<std::streamsize>(fixture.bytes.size()));
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveGraphicsSheet = true;
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  auto* graphics = manager->GetCurrentEditorSet()->GetEditorAs<GraphicsEditor>(
      EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  // Register the fixture's free space, PC 0xE0000-0xF0000, in the manager's
  // project and in the session copy the save policy reads (SaveRom syncs
  // them, so a project file load sets both).
  constexpr char kManifest[] =
      R"json({"manifest_version": 3, "graphics_sheet_regions":
          {"allocation_regions": [{"start": "0x1C8000", "end": "0x1E8000"}]}})json";
  ASSERT_OK(project->hack_manifest.LoadFromString(kManifest));
  ASSERT_NE(graphics->project(), nullptr);
  ASSERT_OK(graphics->project()->hack_manifest.LoadFromString(kManifest));
  auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
  ScopedGraphicsSheetRestore restore_sheet(&sheet);
  sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
               gfx::kTilesheetDepth,
               gfx::SnesTo8bppSheet(fixture.sheets.at(kSheetId), /*bpp=*/3));

  ExpectRelocatedSheetSurvivesSave(manager.get(), kSheetId, rom_path, 0xE0000,
                                   0xF0000);
}

TEST(GraphicsSaveStoplossTest,
     ExpandedRomTableSavesExpandedAndUnclaimedRowsAndWarnsOnlyOnAsmOwned) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  constexpr uint16_t kVanillaSheet = 0x20;
  constexpr uint16_t kExpandedSheet = 0xF7;
  constexpr uint16_t kUnclaimedFreeSheet = 0xF9;
  constexpr uint16_t kAsmOwnedVanillaSheet = 0xB3;
  constexpr uint16_t kAsmOwnedExpandedSheet = 0xDF;
  auto fixture = test::BuildOracleGfxSheetTestRom();
  const auto oracle_tables = test::OracleGfxSheetTables();
  // Leave row $F9 unclaimed ($000000) in bank $23 before opening.
  fixture.bytes[oracle_tables.bank + kUnclaimedFreeSheet] = 0x00;
  fixture.bytes[oracle_tables.high + kUnclaimedFreeSheet] = 0x00;
  fixture.bytes[oracle_tables.low + kUnclaimedFreeSheet] = 0x00;
  const std::string title = "BANK23 SAVE";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  fixture.bytes[0x7FD9] = 0x01;
  const auto rom_path = MakeTempFilePath("yaze_graphics_bank23_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              static_cast<std::streamsize>(fixture.bytes.size()));
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveGraphicsSheet = true;
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  constexpr char kManifest[] =
      R"json({"manifest_version": 3, "graphics_sheet_regions":
          {"allocation_regions": [{"start": "0x1C8000", "end": "0x1E8000"}]}})json";
  ASSERT_OK(project->hack_manifest.LoadFromString(kManifest));

  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  ASSERT_NE(graphics->project(), nullptr);
  ASSERT_OK(graphics->project()->hack_manifest.LoadFromString(kManifest));
  ASSERT_TRUE(graphics->game_data()->gfx_sheet_table.expanded_from_rom_data);
  EXPECT_FALSE(graphics->game_data()->gfx_sheet_table.oracle_expanded);
  EXPECT_TRUE(
      graphics->game_data()->IsUnclaimedGraphicsSheet(kUnclaimedFreeSheet));

  auto& vanilla_sheet =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kVanillaSheet);
  ScopedGraphicsSheetRestore restore_vanilla(&vanilla_sheet);
  const auto vanilla_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kVanillaSheet), /*bpp=*/3),
      /*seed=*/0x1111);
  vanilla_sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                       gfx::kTilesheetDepth, vanilla_edited);

  auto& expanded_sheet =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kExpandedSheet);
  ScopedGraphicsSheetRestore restore_expanded(&expanded_sheet);
  const auto expanded_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kExpandedSheet), /*bpp=*/3),
      /*seed=*/0x2222);
  expanded_sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                        gfx::kTilesheetDepth, expanded_edited);

  auto& unclaimed_sheet =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kUnclaimedFreeSheet);
  ScopedGraphicsSheetRestore restore_unclaimed(&unclaimed_sheet);
  const auto unclaimed_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kExpandedSheet), /*bpp=*/3),
      /*seed=*/0x3333);
  unclaimed_sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                         gfx::kTilesheetDepth, unclaimed_edited);

  gfx::Arena::Get().set_gfx_sheets_owner(graphics->game_data());
  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kVanillaSheet);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kExpandedSheet);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kUnclaimedFreeSheet);

  auto plan = graphics->PlanGraphicsSave();
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->size(), 3u);
  for (const auto& entry : *plan) {
    EXPECT_TRUE(entry.refusal.empty()) << entry.refusal;
    EXPECT_EQ(entry.placement, zelda3::GfxSheetPlacement::kRelocated);
  }

  const size_t toast_before_free = manager->toast_manager()->pending_count();
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(editor_set->HasPendingGraphicsChanges());
  EXPECT_FALSE(
      graphics->game_data()->IsUnclaimedGraphicsSheet(kUnclaimedFreeSheet));
  for (size_t i = toast_before_free;
       i < manager->toast_manager()->pending_count(); ++i) {
    const Toast* toast = manager->toast_manager()->GetPendingToast(i);
    ASSERT_NE(toast, nullptr);
    EXPECT_NE(toast->type, ToastType::kError) << toast->message;
    EXPECT_NE(toast->type, ToastType::kWarning) << toast->message;
  }

  // Now edit two ASM-owned rows ($B3 and $DF): SaveRom must still succeed
  // and persist them, while emitting a non-blocking kWarning toast.
  auto& asm_vanilla =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kAsmOwnedVanillaSheet);
  ScopedGraphicsSheetRestore restore_asm_vanilla(&asm_vanilla);
  const auto asm_vanilla_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kAsmOwnedVanillaSheet), /*bpp=*/3),
      /*seed=*/0x4444);
  asm_vanilla.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                     gfx::kTilesheetDepth, asm_vanilla_edited);

  auto& asm_expanded =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kAsmOwnedExpandedSheet);
  ScopedGraphicsSheetRestore restore_asm_expanded(&asm_expanded);
  const auto asm_expanded_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kAsmOwnedExpandedSheet),
                           /*bpp=*/3),
      /*seed=*/0x5555);
  asm_expanded.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                      gfx::kTilesheetDepth, asm_expanded_edited);

  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kAsmOwnedVanillaSheet);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kAsmOwnedExpandedSheet);

  const size_t toast_before_asm = manager->toast_manager()->pending_count();
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(editor_set->HasPendingGraphicsChanges());
  bool saw_asm_warning_toast = false;
  for (size_t i = toast_before_asm;
       i < manager->toast_manager()->pending_count(); ++i) {
    const Toast* toast = manager->toast_manager()->GetPendingToast(i);
    if (toast && toast->type == ToastType::kWarning &&
        toast->message.find("0xB3") != std::string::npos &&
        toast->message.find("0xDF") != std::string::npos) {
      saw_asm_warning_toast = true;
    }
  }
  EXPECT_TRUE(saw_asm_warning_toast);

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  zelda3::GameData reopened_data;
  ASSERT_OK(zelda3::LoadGameData(reopened, reopened_data));
  EXPECT_TRUE(reopened_data.gfx_sheet_table.expanded_from_rom_data);

  auto vanilla_readback = zelda3::ReadGfxSheetData(reopened, kVanillaSheet);
  ASSERT_TRUE(vanilla_readback.ok()) << vanilla_readback.status();
  EXPECT_EQ(gfx::SnesTo8bppSheet(*vanilla_readback, /*bpp=*/3), vanilla_edited);

  auto expanded_tables = oracle_tables;
  expanded_tables.usable_rows = zelda3::kNumGfxSheets;
  expanded_tables.physical_rows = zelda3::kMaxGfxSheets;
  for (const auto& [sheet_id, expected_pixels] : {
           std::pair{kExpandedSheet, &expanded_edited},
           std::pair{kUnclaimedFreeSheet, &unclaimed_edited},
           std::pair{kAsmOwnedVanillaSheet, &asm_vanilla_edited},
           std::pair{kAsmOwnedExpandedSheet, &asm_expanded_edited},
       }) {
    auto readback =
        zelda3::ReadGfxSheetData(reopened, sheet_id, expanded_tables);
    ASSERT_TRUE(readback.ok()) << sheet_id << ": " << readback.status();
    EXPECT_EQ(gfx::SnesTo8bppSheet(*readback, /*bpp=*/3), *expected_pixels)
        << "sheet 0x" << std::hex << sheet_id;
  }
}

// A sheet that does not read back as edited stops the save: the ROM bytes
// in memory (including the relocation target) and the file on disk stay as
// they were, and the edit stays pending.
TEST(GraphicsSaveStoplossTest,
     VerificationMismatchRestoresTheRomAndWritesNothing) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  constexpr uint16_t kSheetId = 0x20;
  auto fixture = test::BuildGfxSheetTestRom();
  const std::string title = "GFX VERIFY FAIL";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  fixture.bytes[0x7FD9] = 0x01;  // US pointer tables
  const auto rom_path = MakeTempFilePath("yaze_graphics_verify_fail.sfc");
  ScopedFileCleanup cleanup{rom_path};
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              static_cast<std::streamsize>(fixture.bytes.size()));
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveGraphicsSheet = true;
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  auto* editor_set = manager->GetCurrentEditorSet();
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  constexpr char kManifest[] =
      R"json({"manifest_version": 3, "graphics_sheet_regions":
          {"allocation_regions": [{"start": "0x1C8000", "end": "0x1E8000"}]}})json";
  ASSERT_OK(project->hack_manifest.LoadFromString(kManifest));
  ASSERT_NE(graphics->project(), nullptr);
  ASSERT_OK(graphics->project()->hack_manifest.LoadFromString(kManifest));

  auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
  ScopedGraphicsSheetRestore restore_sheet(&sheet);
  sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
               gfx::kTilesheetDepth,
               gfx::SnesTo8bppSheet(fixture.sheets.at(kSheetId), /*bpp=*/3));
  const auto edited = WithNoisyBlock0(sheet.vector(), /*seed=*/0xBEEF);
  sheet.set_data(edited);
  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, kSheetId);

  Rom* const rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  const std::vector<uint8_t> memory_before = rom->vector();
  const bool dirty_before = rom->dirty();

  GraphicsEditorSaveStoplossTestPeer::ForceVerificationMismatch(graphics);
  // The editor restores the bytes itself, not only EditorManager's rollback.
  const absl::Status editor_failed = graphics->Save();
  ASSERT_FALSE(editor_failed.ok());
  EXPECT_NE(std::string(editor_failed.message()).find("nothing was written"),
            std::string::npos)
      << editor_failed;
  EXPECT_EQ(rom->vector(), memory_before);
  EXPECT_EQ(rom->dirty(), dirty_before);

  const absl::Status failed = manager->SaveRom();
  ASSERT_FALSE(failed.ok());
  EXPECT_NE(std::string(failed.message()).find("nothing was written"),
            std::string::npos)
      << failed;
  EXPECT_EQ(rom->vector(), memory_before);
  EXPECT_EQ(rom->dirty(), dirty_before);
  {
    std::ifstream in(rom_path, std::ios::binary);
    const std::vector<uint8_t> disk((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    EXPECT_EQ(disk, fixture.bytes);
  }
  EXPECT_TRUE(editor_set->HasPendingGraphicsChanges());
  EXPECT_EQ(sheet.vector(), edited);

  // With the real check back, the same edit saves.
  GraphicsEditorSaveStoplossTestPeer::RestoreVerification(graphics);
  ASSERT_OK(manager->SaveRom());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  auto readback = zelda3::ReadGfxSheetData(reopened, kSheetId);
  ASSERT_TRUE(readback.ok()) << readback.status();
  EXPECT_EQ(gfx::SnesTo8bppSheet(*readback, /*bpp=*/3), edited);
}

// The same on a scratch copy of the Oracle project (skipped unless
// YAZE_TEST_ORACLE_PROJECT_COPY names its .yaze file): sheet 0x92 grows and
// moves into the manifest's bank $23 region (PC 0x118000-0x120000).
TEST(GraphicsSaveStoplossTest, RelocatedSheetOnOracleProjectCopy) {
  const char* project_env = std::getenv("YAZE_TEST_ORACLE_PROJECT_COPY");
  if (project_env == nullptr || *project_env == '\0') {
    GTEST_SKIP() << "YAZE_TEST_ORACLE_PROJECT_COPY is not set";
  }
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kFull);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_OK(manager->OpenRomOrProject(project_env));
  core::FeatureFlags::get().kSaveGraphicsSheet = true;
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  const std::filesystem::path rom_path =
      project->GetAbsolutePath(project->rom_filename);

  ExpectRelocatedSheetSurvivesSave(manager.get(), 0x92, rom_path, 0x118000,
                                   0x120000);
}

TEST(GfxGroupSaveTest, SpritesetEditSavesAndReopensOrBlocksWhenDisabled) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  auto fixture = test::BuildGfxSheetTestRom();
  const std::string title = "GFX GROUP SAVE";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  fixture.bytes[0x7FD9] = 0x01;  // US tables
  const auto rom_path = MakeTempFilePath("yaze_gfx_group_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              static_cast<std::streamsize>(fixture.bytes.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();
  ASSERT_OK(manager->EnsureGameDataLoaded());
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_FALSE(session->HasPendingGfxGroupChanges());

  // Spriteset 0x0C slot 2 -> sprite value 0x55 (sheet 0xC8).
  constexpr int kSet = 0x0C;
  constexpr uint32_t kSlotPc = 0x5B57 + kSet * 4;
  session->game_data.spriteset_ids[kSet][2] = 0x55;
  EXPECT_TRUE(session->HasPendingGfxGroupChanges());
  EXPECT_TRUE(manager->session_coordinator()->IsSessionModified(
      manager->GetCurrentSessionIndex()));

  core::FeatureFlags::get().kSaveGfxGroups = false;
  auto blocked = manager->SaveRom();
  EXPECT_EQ(blocked.code(), absl::StatusCode::kFailedPrecondition) << blocked;
  EXPECT_NE(std::string(blocked.message()).find("Save Gfx Groups is disabled"),
            std::string::npos);
  EXPECT_EQ(ReadByteAt(rom_path, kSlotPc + 2), 0x00);
  EXPECT_TRUE(session->HasPendingGfxGroupChanges());

  core::FeatureFlags::get().kSaveGfxGroups = true;
  const auto before_preparation = session->rom.vector();
  const bool was_dirty = session->rom.dirty();
  {
    auto prepared =
        EditorManagerProjectSaveBindingTestPeer::PrepareRomSave(*manager);
    ASSERT_TRUE(prepared.ok()) << prepared.status();
    EXPECT_EQ((*prepared)->rom->vector()[kSlotPc + 2], 0x55);
    EXPECT_EQ(ReadByteAt(rom_path, kSlotPc + 2), 0x00);
    EXPECT_FALSE(session->HasPendingGfxGroupChanges());
  }
  // Abandoning the candidate restores ROM bytes and derived model dirtiness.
  EXPECT_EQ(session->rom.vector(), before_preparation);
  EXPECT_EQ(session->rom.dirty(), was_dirty);
  EXPECT_TRUE(session->HasPendingGfxGroupChanges());
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(session->HasPendingGfxGroupChanges());

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  for (int slot = 0; slot < 4; ++slot) {
    EXPECT_EQ(reopened.vector()[kSlotPc + slot],
              session->game_data.spriteset_ids[kSet][slot])
        << "slot " << slot;
  }
  EXPECT_EQ(reopened.vector()[kSlotPc + 2], 0x55);
}

TEST(GraphicsSaveStoplossTest, PixelUndoAndRedoRemarkTheSheetDirty) {
  constexpr uint16_t kSheetId = 0x20;
  constexpr size_t kBytes = zelda3::GraphicsSheetStore::kSheetBytes;
  std::vector<uint8_t> before_data(kBytes, 0x01);
  std::vector<uint8_t> after_data = before_data;
  after_data[3] = 0x05;
  after_data[200] = 0x06;

  auto data = std::make_unique<zelda3::GameData>();
  data->graphics_buffer.assign(223 * kBytes, 0);
  std::copy(after_data.begin(), after_data.end(),
            data->graphics_buffer.begin() + kSheetId * kBytes);
  data->sheet_store.MarkAllSheetsChanged();
  auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
  ScopedGraphicsSheetRestore restore_sheet(&sheet);
  sheet.Create(128, 32, 8, after_data);
  const void* owner = gfx::Arena::Get().gfx_sheets_owner();
  gfx::Arena::Get().set_gfx_sheets_owner(data.get());
  GraphicsEditorState state;
  AttachSheetStore(state, data.get());

  GraphicsPixelEditAction action(
      &state, MakeSheetPixelDiff(kSheetId, before_data, after_data),
      "Edit pixels");

  ASSERT_FALSE(state.HasUnsavedChanges());
  ASSERT_OK(action.Undo());
  EXPECT_EQ(sheet.vector(), before_data);
  EXPECT_TRUE(state.HasUnsavedChanges());
  EXPECT_TRUE(state.modified_sheets.contains(kSheetId));

  state.ClearModifiedSheets();
  ASSERT_OK(action.Redo());
  EXPECT_EQ(sheet.vector(), after_data);
  EXPECT_TRUE(state.HasUnsavedChanges());
  EXPECT_TRUE(state.modified_sheets.contains(kSheetId));
  gfx::Arena::Get().set_gfx_sheets_owner(owner);
}

TEST(ScreenSaveStoplossTest,
     PendingQueryDoesNotMaterializeTheLazyScreenEditor) {
  EditorSet editor_set;

  EXPECT_EQ(editor_set.GetExistingEditor(EditorType::kScreen), nullptr);
  EXPECT_FALSE(editor_set.HasPendingScreenChanges());
  editor_set.InvalidateScreenRomBackedState();
  EXPECT_EQ(editor_set.GetExistingEditor(EditorType::kScreen), nullptr);
}

TEST(ScreenSaveStoplossTest,
     CleanFailedScreenLoadDoesNotBlockUnrelatedRomSave) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_path =
      MakeTempFilePath("yaze_clean_failed_screen_load_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteScreenModelTestRom(rom_path, "FAILED SCREEN LOAD SAVE");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  // Load GameData through a different editor, then make ScreenEditor::Load()
  // fail its palette precondition after it has reset its ROM-backed state.
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  auto* game_data = manager->GetCurrentGameData();
  ASSERT_NE(game_data, nullptr);
  game_data->palette_groups.dungeon_main.clear();

  const auto load_status =
      manager->EnsureEditorAssetsLoaded(EditorType::kScreen);
  EXPECT_EQ(load_status.code(), absl::StatusCode::kFailedPrecondition)
      << load_status;
  EXPECT_NE(std::string(load_status.message()).find("dungeon palette 3"),
            std::string::npos)
      << load_status;

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* screen = static_cast<ScreenEditor*>(
      editor_set->GetExistingEditor(EditorType::kScreen));
  ASSERT_NE(screen, nullptr);
  EXPECT_FALSE(screen->IsRomBackedStateValid());
  EXPECT_FALSE(screen->HasPendingScreenChanges());

  constexpr uint32_t kUnrelatedOffset = 0x1234;
  constexpr uint8_t kUnrelatedValue = 0x5A;
  ASSERT_OK(
      manager->GetCurrentRom()->WriteByte(kUnrelatedOffset, kUnrelatedValue));
  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(ReadByteAt(rom_path, kUnrelatedOffset), kUnrelatedValue);
}

TEST(ScreenSaveStoplossTest,
     RomReplacementRefreshesLoadedScreenInPlaceBeforeEnabledGlobalSave) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_screen_replace_save");
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  ScopedDirectoryCleanup cleanup{temp_dir};
  const auto rom_path = temp_dir / "game.sfc";
  const auto project_path = temp_dir / "game.yaze";
  WriteScreenModelTestRom(rom_path, "BEFORE SCREEN RELOAD");
  WriteTestProject(project_path, rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveDungeonMaps = true;
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->feature_flags = core::FeatureFlags::get();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  session->feature_flags = core::FeatureFlags::get();

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kScreen));
  auto* screen = editor_set->GetEditorAs<ScreenEditor>(EditorType::kScreen);
  ASSERT_NE(screen, nullptr);
  ASSERT_TRUE(screen->IsRomBackedStateValid());
  ASSERT_EQ(ScreenEditorSaveStoplossTestPeer::DungeonMapCount(*screen), 14u);
  ASSERT_FALSE(screen->HasPendingScreenChanges());
  auto* const sheet0_before =
      ScreenEditorSaveStoplossTestPeer::CaptureBitmapOwners(screen).sheet0;

  constexpr uint8_t kReplacementFloorByte = 0x10;
  const auto screen_index = static_cast<size_t>(EditorType::kScreen);
  // Full loading preloads every visible editor. This synthetic ROM has no
  // valid overworld, so limit the preload to the Screen editor under test.
  AppConfig screen_only_config;
  screen_only_config.startup_editor = "screen";
  manager->SetStartupLoadHints(screen_only_config);
  for (const auto mode : {AssetLoadMode::kLazy, AssetLoadMode::kFull}) {
    SCOPED_TRACE(mode == AssetLoadMode::kLazy ? "lazy replacement"
                                              : "full replacement");
    manager->SetAssetLoadMode(mode);
    WriteScreenModelTestRom(rom_path, "AFTER SCREEN RELOAD");
    // This successful-save fixture uses the supported vanilla Tile16 layout.
    WriteByteAt(rom_path, zelda3::kDungeonMapExpCheck, 0xB9);
    WriteByteAt(rom_path, zelda3::kDungeonMapFloors, kReplacementFloorByte);
    for (int dungeon = 0; dungeon < zelda3::kNumDungeons; ++dungeon) {
      WriteWordAt(rom_path, zelda3::kDungeonMapBossRooms + (dungeon * 2),
                  0xFFFF);
    }
    ASSERT_OK(manager->ReloadProjectRom());

    EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kScreen), screen);
    EXPECT_TRUE(screen->IsRomBackedStateValid());
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::DungeonMapCount(*screen), 14u);
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::DungeonFloorCount(*screen, 0),
              1);
    EXPECT_EQ(
        ScreenEditorSaveStoplossTestPeer::CaptureBitmapOwners(screen).sheet0,
        sheet0_before);
    EXPECT_TRUE(session->editor_initialized[screen_index]);
    EXPECT_TRUE(session->editor_assets_loaded[screen_index]);
  }

  // Exercise the visible panel after replacement, including the populated
  // first floor and guarded empty states for the other synthetic dungeons.
  ImGui::NewFrame();
  ImGui::Begin("ScreenReloadDrawSafety");
  ScreenEditorSaveStoplossTestPeer::DrawDungeonMapsEditor(screen);
  ImGui::End();
  ImGui::Render();

  EXPECT_TRUE(core::FeatureFlags::get().kSaveDungeonMaps);
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0x5A));
  ASSERT_OK(manager->SaveRom());

  EXPECT_EQ(ReadByteAt(rom_path, zelda3::kDungeonMapFloors),
            kReplacementFloorByte);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x5A);
}

TEST(ScreenSaveStoplossTest,
     FailedRomReplacementPreservesLoadedScreenAfterAssetFailure) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_screen_replace_rollback");
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  ScopedDirectoryCleanup cleanup{temp_dir};
  const auto rom_path = temp_dir / "game.sfc";
  const auto project_path = temp_dir / "game.yaze";
  WriteScreenModelTestRom(rom_path, "SCREEN ROLLBACK OLD");
  WriteTestProject(project_path, rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kScreen));

  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->game_data_loaded);
  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* screen = editor_set->GetEditorAs<ScreenEditor>(EditorType::kScreen);
  ASSERT_NE(screen, nullptr);
  ASSERT_TRUE(screen->IsRomBackedStateValid());
  auto* const sheet0_before =
      ScreenEditorSaveStoplossTestPeer::CaptureBitmapOwners(screen).sheet0;
  Rom* const rom_before = manager->GetCurrentRom();

  // This ROM passes the 512 KiB file gate but cannot load palettes. A failed
  // replacement must leave the loaded screen usable, including bitmap owners.
  WriteTooSmallForAssetsTestRom(rom_path);
  const auto reload_status = manager->ReloadProjectRom();
  EXPECT_EQ(reload_status.code(), absl::StatusCode::kOutOfRange)
      << reload_status;
  EXPECT_NE(absl::AsciiStrToLower(reload_status.message()).find("palette"),
            std::string::npos)
      << reload_status;

  EXPECT_EQ(manager->GetCurrentRom(), rom_before);
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_NE(manager->GetCurrentRom()->title().find("SCREEN ROLLBACK OLD"),
            std::string::npos);
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kScreen), screen);
  EXPECT_TRUE(screen->IsRomBackedStateValid());
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::DungeonMapCount(*screen), 14u);
  EXPECT_EQ(
      ScreenEditorSaveStoplossTestPeer::CaptureBitmapOwners(screen).sheet0,
      sheet0_before);
  const size_t screen_index = EditorTypeIndex(EditorType::kScreen);
  EXPECT_TRUE(session->editor_initialized[screen_index]);
  EXPECT_TRUE(session->editor_assets_loaded[screen_index]);
  core::FeatureFlags::get().kSaveDungeonMaps = false;
  EXPECT_TRUE(screen->Save().ok());

  ImGui::NewFrame();
  ImGui::Begin("ScreenRollbackDrawSafety");
  ScreenEditorSaveStoplossTestPeer::DrawDungeonMapsEditor(screen);
  ImGui::End();
  ImGui::Render();
}

TEST(ScreenSaveStoplossTest,
     EveryPendingDomainBlocksLifecycleForBothScopeStates) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_path = MakeTempFilePath("yaze_pending_screen_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteTestRom(rom_path, "PENDING SCREEN");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* screen = editor_set->GetEditorAs<ScreenEditor>(EditorType::kScreen);
  ASSERT_NE(screen, nullptr);

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_FALSE(rom->dirty());

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kPendingRomByte = 0xA5;

  enum class PendingDomain {
    kDungeonMap,
    kDungeonMapTile16,
    kTitle,
    kOverworld,
    kOverworldPalette
  };
  for (const PendingDomain domain :
       {PendingDomain::kDungeonMap, PendingDomain::kDungeonMapTile16,
        PendingDomain::kTitle, PendingDomain::kOverworld,
        PendingDomain::kOverworldPalette}) {
    SCOPED_TRACE(static_cast<int>(domain));
    ScreenEditorSaveStoplossTestPeer::ClearPendingChanges(screen);
    switch (domain) {
      case PendingDomain::kDungeonMap:
        ScreenEditorSaveStoplossTestPeer::MarkDungeonMapModified(screen);
        break;
      case PendingDomain::kDungeonMapTile16:
        ScreenEditorSaveStoplossTestPeer::MarkDungeonMapTile16Modified(screen);
        break;
      case PendingDomain::kTitle:
        ScreenEditorSaveStoplossTestPeer::MarkTitleScreenModified(screen);
        break;
      case PendingDomain::kOverworld:
        ScreenEditorSaveStoplossTestPeer::MarkOverworldMapModified(screen);
        break;
      case PendingDomain::kOverworldPalette:
        ScreenEditorSaveStoplossTestPeer::MarkOverworldMapPaletteModified(
            screen);
        break;
    }

    ASSERT_TRUE(editor_set->HasPendingScreenChanges());
    EXPECT_EQ(screen->HasPendingDungeonMapChanges(),
              domain == PendingDomain::kDungeonMap);
    EXPECT_EQ(screen->HasPendingDungeonMapTile16Changes(),
              domain == PendingDomain::kDungeonMapTile16);
    EXPECT_EQ(screen->HasPendingTitleScreenChanges(),
              domain == PendingDomain::kTitle);
    EXPECT_EQ(screen->HasPendingOverworldMapChanges(),
              domain == PendingDomain::kOverworld ||
                  domain == PendingDomain::kOverworldPalette);
    EXPECT_TRUE(manager->session_coordinator()->IsSessionModified(
        manager->GetCurrentSessionIndex()));

    manager->Quit();
    ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
    EXPECT_NE(manager->GetPendingUnsavedSessionActionPrompt().find(
                  "unapplied Screen Editor edits"),
              std::string::npos);
    manager->CancelPendingUnsavedSessionAction();

    const auto autosave_status = manager->AutosaveActiveSession();
    EXPECT_EQ(autosave_status.code(), absl::StatusCode::kFailedPrecondition)
        << autosave_status;
    const bool expects_rom_backed = domain == PendingDomain::kDungeonMap ||
                                    domain == PendingDomain::kDungeonMapTile16;
    EXPECT_NE(std::string(autosave_status.message())
                  .find(expects_rom_backed ? "ROM-backed state is invalid"
                                           : "unsupported domains"),
              std::string::npos);

    auto* session = manager->session_coordinator()->GetActiveRomSession();
    ASSERT_NE(session, nullptr);
    session->backup_restore_pending = true;
    const auto discard_status = manager->DiscardPendingRomBackupRestore();
    EXPECT_EQ(discard_status.code(), absl::StatusCode::kFailedPrecondition)
        << discard_status;
    EXPECT_NE(std::string(discard_status.message())
                  .find("pending graphics, screen, dungeon, or palette edits"),
              std::string::npos);
    EXPECT_TRUE(session->backup_restore_pending);
    session->backup_restore_pending = false;

    ASSERT_OK(rom->WriteByte(kPcOffset, kPendingRomByte));
    for (const bool screen_scope_enabled : {false, true}) {
      core::FeatureFlags::get().kSaveDungeonMaps = screen_scope_enabled;
      const auto save_status = manager->SaveRom();

      EXPECT_EQ(save_status.code(), absl::StatusCode::kFailedPrecondition)
          << save_status;
      const std::string save_message(save_status.message());
      if (domain == PendingDomain::kDungeonMap ||
          domain == PendingDomain::kDungeonMapTile16) {
        // This peer marks map/Tile16 pending without loading valid ROM-backed
        // Screen assets. Enabling map writes must not admit that model.
        EXPECT_NE(save_message.find("ROM-backed state"), std::string::npos);
      } else {
        EXPECT_NE(save_message.find("unsupported domains"), std::string::npos);
      }
      EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), 0x00);
      ASSERT_TRUE(rom->ReadByte(kPcOffset).ok());
      EXPECT_EQ(*rom->ReadByte(kPcOffset), kPendingRomByte);
      EXPECT_TRUE(editor_set->HasPendingScreenChanges());
    }
  }
}

TEST(ScreenSaveStoplossTest, DirectEditorSaveFailsClosedForEveryDomain) {
  ScreenEditor editor;

  const std::array mark_pending = {
      &ScreenEditorSaveStoplossTestPeer::MarkDungeonMapModified,
      &ScreenEditorSaveStoplossTestPeer::MarkDungeonMapTile16Modified,
      &ScreenEditorSaveStoplossTestPeer::MarkTitleScreenModified,
      &ScreenEditorSaveStoplossTestPeer::MarkOverworldMapModified,
      &ScreenEditorSaveStoplossTestPeer::MarkOverworldMapPaletteModified,
  };
  for (const auto mark : mark_pending) {
    ScreenEditorSaveStoplossTestPeer::ClearPendingChanges(&editor);
    mark(&editor);
    const auto status = editor.Save();
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  }
}

class ScreenMapSaveAdmissionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = MakeTempFilePath("yaze_screen_map_save_admission");
    ASSERT_TRUE(std::filesystem::create_directories(root_));
    source_ = root_ / "source.sfc";
    const auto project_path = root_ / "source.yaze";
    WriteAdmissibleScreenMapTestRom(source_, "MAP SAVE ADMISSION");
    WriteTestProject(project_path, source_);
    manager_ = std::make_unique<EditorManager>();
    InitializeWithIsolatedSettings(*manager_, &renderer_);
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager_->user_settings().prefs().backup_before_save = false;
    ASSERT_OK(manager_->OpenRomOrProject(project_path.string()));
    DisableRomWritesForTest();
    core::FeatureFlags::get().kSaveDungeonMaps = true;
    auto* project = manager_->GetCurrentProject();
    ASSERT_NE(project, nullptr);
    project->workspace_settings.backup_on_save = false;
    project->rom_metadata.expected_hash.clear();
    project->feature_flags = core::FeatureFlags::get();
    auto* session = manager_->session_coordinator()->GetActiveRomSession();
    ASSERT_NE(session, nullptr);
    session->feature_flags = core::FeatureFlags::get();
    ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kScreen));
    screen_ = manager_->GetCurrentEditorSet()->GetScreenEditor();
    ASSERT_NE(screen_, nullptr);
    ASSERT_TRUE(screen_->IsRomBackedStateValid());
    ASSERT_EQ(ScreenEditorSaveStoplossTestPeer::DungeonMapCount(*screen_), 14u);
    ASSERT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedFirstMapRoom(screen_),
              0x01);
  }

  void TearDown() override {
    manager_.reset();
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  void EditFirstRoom() {
    ScreenEditorSaveStoplossTestPeer::EditLoadedFirstMapRoom(screen_, 0x02);
    ASSERT_TRUE(screen_->HasPendingDungeonMapChanges());
    ASSERT_TRUE(screen_->CanUndo());
  }

  FeatureFlagsGuard flags_;
  ScopedImGuiContext imgui_;
  gfx::NullRenderer renderer_;
  std::unique_ptr<EditorManager> manager_;
  std::filesystem::path root_;
  std::filesystem::path source_;
  ScreenEditor* screen_ = nullptr;
};

TEST_F(ScreenMapSaveAdmissionTest,
       MapOnlySaveAsReopensAndUndoAfterCommitCanBeSavedAgain) {
  EditFirstRoom();
  const auto source_hash = util::ComputeFileSha1Hex(source_.string());
  const auto destination = root_ / "saved.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  EXPECT_EQ(util::ComputeFileSha1Hex(source_.string()), source_hash);
  EXPECT_EQ(ReadByteAt(destination, zelda3::kDungeonMapDataStart), 0x02);
  EXPECT_FALSE(screen_->HasPendingDungeonMapChanges());
  ASSERT_TRUE(screen_->CanUndo());
  ASSERT_OK(screen_->Undo());
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedFirstMapRoom(screen_),
            0x01);
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  ASSERT_OK(screen_->Redo());
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedFirstMapRoom(screen_),
            0x02);
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  ASSERT_OK(manager_->SaveRom());
  EXPECT_FALSE(screen_->HasPendingDungeonMapChanges());

  manager_.reset();
  auto reopened = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*reopened, &renderer_);
  reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(reopened->OpenRomOrProject(destination.string()));
  ASSERT_OK(reopened->EnsureEditorAssetsLoaded(EditorType::kScreen));
  auto* fresh_screen = reopened->GetCurrentEditorSet()->GetScreenEditor();
  ASSERT_NE(fresh_screen, nullptr);
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedFirstMapRoom(fresh_screen),
            0x02);
}

TEST_F(ScreenMapSaveAdmissionTest,
       DirectSaveKeepsMapPendingUntilCoordinatedFileCommit) {
  EditFirstRoom();
  ASSERT_OK(screen_->Save());
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  EXPECT_TRUE(screen_->CanUndo());
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x01);
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x02);
  EXPECT_FALSE(screen_->HasPendingDungeonMapChanges());
  EXPECT_TRUE(screen_->CanUndo());
}

TEST_F(ScreenMapSaveAdmissionTest,
       FailedFileCommitPreservesMapModelHistoryAndPendingForRetry) {
  EditFirstRoom();
  const auto memory_before = manager_->GetCurrentRom()->vector();
  {
    test::ScopedRomStagingFailure fault;
    const auto failed = manager_->SaveRom();
    EXPECT_FALSE(failed.ok());
    EXPECT_NE(failed.message().find("staging failure injected for testing"),
              absl::string_view::npos)
        << failed;
  }
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x01);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), memory_before);
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedFirstMapRoom(screen_),
            0x02);
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  EXPECT_TRUE(screen_->CanUndo());
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x02);
  EXPECT_FALSE(screen_->HasPendingDungeonMapChanges());
}

TEST_F(ScreenMapSaveAdmissionTest,
       DisabledMixedAndUnfinishedMapEditsAreRefusedBeforeWriting) {
  EditFirstRoom();
  core::FeatureFlags::get().kSaveDungeonMaps = false;
  const auto disabled = manager_->SaveRom();
  EXPECT_EQ(disabled.code(), absl::StatusCode::kFailedPrecondition) << disabled;
  EXPECT_NE(disabled.message().find("disabled"), absl::string_view::npos);
  core::FeatureFlags::get().kSaveDungeonMaps = true;

  // Mixed map + Tile16 edits now save under the same Save Dungeon Maps scope.
  ScreenEditorSaveStoplossTestPeer::MarkDungeonMapTile16Modified(screen_);
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x02);
  EXPECT_FALSE(screen_->HasPendingDungeonMapChanges());
  EXPECT_FALSE(screen_->HasPendingDungeonMapTile16Changes());

  // An unfinished in-progress edit still refuses before writing.
  ScreenEditorSaveStoplossTestPeer::EditLoadedFirstMapRoom(screen_, 0x03);
  ScreenEditorSaveStoplossTestPeer::StartUnfinishedDungeonMapEdit(screen_);
  const auto unfinished = manager_->SaveRom();
  EXPECT_EQ(unfinished.code(), absl::StatusCode::kFailedPrecondition)
      << unfinished;
  EXPECT_NE(unfinished.message().find("Finish the current"),
            absl::string_view::npos);
  ScreenEditorSaveStoplossTestPeer::CancelUnfinishedDungeonMapEdit(screen_);
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x02);
  EXPECT_TRUE(screen_->CanUndo());
}

TEST_F(ScreenMapSaveAdmissionTest,
       ChangedRomRefusesAndManagerRestoresGameDataOwner) {
  EditFirstRoom();
  auto* original_rom = manager_->GetCurrentRom();
  auto* original_data = manager_->GetCurrentGameData();
  const auto memory_before = original_rom->vector();
  const auto source_hash = util::ComputeFileSha1Hex(source_.string());
  Rom other_rom;
  ASSERT_OK(other_rom.LoadFromFile(source_.string()));
  screen_->set_rom(&other_rom);
  const auto wrong_rom = manager_->SaveRom();
  EXPECT_EQ(wrong_rom.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(wrong_rom.message().find("current ROM session"),
            absl::string_view::npos);
  screen_->set_rom(original_rom);
  zelda3::GameData other_data;
  screen_->SetGameData(&other_data);
  const auto wrong_data = screen_->Save();
  EXPECT_EQ(wrong_data.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(wrong_data.message().find("current ROM session"),
            absl::string_view::npos);
  EXPECT_EQ(original_rom->vector(), memory_before);
  EXPECT_EQ(util::ComputeFileSha1Hex(source_.string()), source_hash);
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  EXPECT_TRUE(screen_->CanUndo());
  // Project-save preparation rebinds the active session's dependencies before
  // Screen Editor preflight, repairing the stale GameData pointer above.
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(screen_->game_data(), original_data);
  EXPECT_FALSE(screen_->HasPendingScreenChanges());
}

TEST_F(ScreenMapSaveAdmissionTest,
       ManifestConflictBlocksMapSaveWithAndWithoutBackingFile) {
  EditFirstRoom();
  auto* project = manager_->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  ASSERT_OK(project->hack_manifest.LoadFromString(R"json({
    "manifest_version": 3,
    "protected_regions": {"regions": [
      {"start": "0x0AF039", "end": "0x0AF03A", "module": "Map hook"}
    ]}
  })json"));
  const auto blocked = manager_->SaveRom();
  EXPECT_EQ(blocked.code(), absl::StatusCode::kCancelled) << blocked;
  EXPECT_FALSE(manager_->pending_write_conflicts().empty());
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x01);
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  EXPECT_TRUE(screen_->CanUndo());

  // With the original ROM file absent, diffing cannot identify changed
  // bytes. The preflight map plan must still protect the same ASM-owned cell.
  manager_->ClearPendingWriteConflicts();
  ASSERT_TRUE(std::filesystem::remove(source_));
  const auto destination = root_ / "blocked-without-source.sfc";
  const auto fallback_blocked = manager_->SaveRomAs(destination.string());
  EXPECT_EQ(fallback_blocked.code(), absl::StatusCode::kCancelled)
      << fallback_blocked;
  EXPECT_FALSE(manager_->pending_write_conflicts().empty());
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  EXPECT_TRUE(screen_->CanUndo());
}

TEST(ScreenSaveStoplossTest,
     InvalidStateSaveAndEmptyDungeonDrawMethodsFailClosed) {
  ScopedImGuiContext imgui;
  ScreenEditor editor;

  const auto save_status = editor.Save();
  EXPECT_EQ(save_status.code(), absl::StatusCode::kFailedPrecondition)
      << save_status;
  EXPECT_NE(std::string(save_status.message()).find("ROM-backed state"),
            std::string::npos);

  ImGui::NewFrame();
  ImGui::Begin("EmptyDungeonMapDrawSafety");
  ScreenEditorSaveStoplossTestPeer::DrawEmptyDungeonMapMethods(&editor);
  ImGui::End();
  ImGui::Render();
}

TEST(ScreenSaveStoplossTest,
     DirectTitleAndPauseMapSavesFailWithoutClearingPendingDomains) {
  ScreenEditor editor;

  ScreenEditorSaveStoplossTestPeer::MarkTitleScreenModified(&editor);
  const auto title_status =
      ScreenEditorSaveStoplossTestPeer::SaveTitleScreenToRom(&editor);
  EXPECT_EQ(title_status.code(), absl::StatusCode::kFailedPrecondition)
      << title_status;
  EXPECT_TRUE(editor.HasPendingTitleScreenChanges());

  ScreenEditorSaveStoplossTestPeer::MarkOverworldMapModified(&editor);
  ScreenEditorSaveStoplossTestPeer::MarkOverworldMapPaletteModified(&editor);
  const auto map_status =
      ScreenEditorSaveStoplossTestPeer::SaveOverworldMapToRom(&editor);
  EXPECT_EQ(map_status.code(), absl::StatusCode::kFailedPrecondition)
      << map_status;
  EXPECT_TRUE(
      ScreenEditorSaveStoplossTestPeer::HasPendingOverworldMapTileChanges(
          editor));
  EXPECT_TRUE(
      ScreenEditorSaveStoplossTestPeer::HasPendingOverworldMapPaletteChanges(
          editor));
  EXPECT_TRUE(editor.HasPendingOverworldMapChanges());
}

TEST(ScreenSaveStoplossTest, MutationUndoAndRedoRemarkEachDomainPending) {
  ScreenEditor dungeon_map_editor;
  ScreenEditorSaveStoplossTestPeer::CommitDungeonMapEdit(&dungeon_map_editor);
  ASSERT_TRUE(dungeon_map_editor.HasPendingDungeonMapChanges());

  ScreenEditorSaveStoplossTestPeer::ClearPendingChanges(&dungeon_map_editor);
  ASSERT_OK(dungeon_map_editor.Undo());
  EXPECT_TRUE(dungeon_map_editor.HasPendingDungeonMapChanges());

  ScreenEditorSaveStoplossTestPeer::ClearPendingChanges(&dungeon_map_editor);
  ASSERT_OK(dungeon_map_editor.Redo());
  EXPECT_TRUE(dungeon_map_editor.HasPendingDungeonMapChanges());

  ScreenEditor tile16_editor;
  ScreenEditorSaveStoplossTestPeer::CommitDungeonMapTile16Edit(&tile16_editor);
  ASSERT_TRUE(tile16_editor.HasPendingDungeonMapTile16Changes());

  ScreenEditorSaveStoplossTestPeer::ClearPendingChanges(&tile16_editor);
  ASSERT_OK(tile16_editor.Undo());
  EXPECT_TRUE(tile16_editor.HasPendingDungeonMapTile16Changes());

  ScreenEditorSaveStoplossTestPeer::ClearPendingChanges(&tile16_editor);
  ASSERT_OK(tile16_editor.Redo());
  EXPECT_TRUE(tile16_editor.HasPendingDungeonMapTile16Changes());
}

TEST(ScreenSaveStoplossTest, ReloadResetClearsRomBackedStateAndHistory) {
  ScopedTextureQueueClear texture_queue;
  ::testing::NiceMock<yaze::test::MockRenderer> renderer;
  ScreenEditor editor;
  ScreenEditorSaveStoplossTestPeer::PrimeRomBackedState(&editor);
  ASSERT_TRUE(ScreenEditorSaveStoplossTestPeer::HasReloadResidue(editor));
  const auto owners_before =
      ScreenEditorSaveStoplossTestPeer::CaptureBitmapOwners(&editor);
  ScreenEditorSaveStoplossTestPeer::QueueBitmapOwners(owners_before);

  ScreenEditorSaveStoplossTestPeer::ResetRomBackedStateForLoad(&editor);

  EXPECT_FALSE(ScreenEditorSaveStoplossTestPeer::HasReloadResidue(editor));
  const auto owners_after =
      ScreenEditorSaveStoplossTestPeer::CaptureBitmapOwners(&editor);
  ScreenEditorSaveStoplossTestPeer::ExpectSameBitmapOwners(owners_before,
                                                           owners_after);

  // Process the actual queue after reset. Under ASan this catches any future
  // reset that frees a Bitmap owner still referenced by Arena.
  while (gfx::Arena::Get().HasPendingTextures()) {
    gfx::Arena::Get().ProcessTextureQueue(&renderer);
  }
}

TEST(ScreenSaveStoplossTest,
     RepeatedScreenModelCreateDoesNotAccumulatePaletteState) {
  ScopedImGuiContext imgui;
  ScopedTextureQueueClear texture_queue;

  const auto rom_path = MakeTempFilePath("yaze_screen_model_reload.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteScreenModelTestRom(rom_path);

  Rom rom;
  ASSERT_OK(rom.LoadFromFile(rom_path.string()));
  zelda3::GameData game_data(&rom);
  PopulateTitleScreenTestGameData(&game_data);
  ScreenEditor editor(&rom);

  for (int load = 0; load < 2; ++load) {
    if (load != 0) {
      ScreenEditorSaveStoplossTestPeer::ResetRomBackedStateForLoad(&editor);
    }
    ASSERT_OK(ScreenEditorSaveStoplossTestPeer::CreateTitleScreenModel(
        &editor, &rom, &game_data));
    ASSERT_OK(ScreenEditorSaveStoplossTestPeer::CreateOverworldMapModel(&editor,
                                                                        &rom));
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::TitleScreenPaletteSize(editor),
              64u);
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LightWorldPaletteSize(editor),
              128u);
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::DarkWorldPaletteSize(editor),
              128u);
  }
}

// --- File > Close ROM / Revert to Saved -----------------------------------

TEST(EditorManagerFileLifecycleTest, CloseRomClosesTheOnlyCleanSession) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_close_rom_clean");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "close.sfc";
  WriteTestRom(rom_path, "CLOSE ROM");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  ASSERT_EQ(manager->GetActiveSessionCount(), 1u);
  ASSERT_TRUE(manager->CanCloseRom());

  manager->CloseRom();

  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetActiveSessionCount(), 0u);
  EXPECT_EQ(manager->GetCurrentRom(), nullptr);
  EXPECT_FALSE(manager->CanCloseRom());
  EXPECT_FALSE(manager->CanRevertRom());
}

TEST(EditorManagerFileLifecycleTest, CloseRomAsksBeforeDiscardingEdits) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_close_rom_dirty");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "close_dirty.sfc";
  WriteTestRom(rom_path, "CLOSE DIRTY");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(0x1234, 0xA5));
  ASSERT_TRUE(rom->dirty());

  manager->CloseRom();

  // The confirmation is pending; nothing is closed yet.
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager->GetPendingUnsavedSessionActionContinueLabel(),
            "Close Without Saving");
  EXPECT_EQ(manager->GetPendingUnsavedSessionActionSaveLabel(),
            "Save Work & Close ROM");

  manager->CancelPendingUnsavedSessionAction();
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);

  manager->CloseRom();
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_EQ(manager->GetActiveSessionCount(), 0u);
  EXPECT_EQ(manager->GetCurrentRom(), nullptr);
  // Discarding never touches the file on disk.
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);
}

TEST(EditorManagerFileLifecycleTest,
     RevertRomToSavedDiscardsEditsAfterConfirm) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_revert_rom_dirty");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "revert.sfc";
  WriteTestRom(rom_path, "REVERT DIRTY");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  ASSERT_TRUE(manager->CanRevertRom());
  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(0x1234, 0xA5));

  ASSERT_OK(manager->RevertRomToSaved());
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  // Saving then reloading would be a no-op, so no save button is offered.
  EXPECT_EQ(manager->GetPendingUnsavedSessionActionSaveLabel(), "");
  EXPECT_EQ(manager->GetPendingUnsavedSessionActionContinueLabel(),
            "Discard Edits & Revert");
  // Still the edited bytes while the prompt is up.
  ASSERT_TRUE(manager->GetCurrentRom()->ReadByte(0x1234).ok());
  EXPECT_EQ(*manager->GetCurrentRom()->ReadByte(0x1234), 0xA5);

  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();

  Rom* reverted = manager->GetCurrentRom();
  ASSERT_NE(reverted, nullptr);
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  ASSERT_TRUE(reverted->ReadByte(0x1234).ok());
  EXPECT_EQ(*reverted->ReadByte(0x1234), 0x00);
  EXPECT_FALSE(reverted->dirty());
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);
}

TEST(EditorManagerFileLifecycleTest, RevertCleanRomPicksUpDiskChanges) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_revert_rom_clean");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "revert_clean.sfc";
  WriteTestRom(rom_path, "REVERT CLEAN");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));

  // Another tool (assembler, emulator) rewrote the file on disk.
  WriteByteAt(rom_path, 0x2000, 0x5A);

  // No unsaved work: revert runs immediately without a prompt.
  ASSERT_OK(manager->RevertRomToSaved());
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  Rom* reverted = manager->GetCurrentRom();
  ASSERT_NE(reverted, nullptr);
  ASSERT_TRUE(reverted->ReadByte(0x2000).ok());
  EXPECT_EQ(*reverted->ReadByte(0x2000), 0x5A);
  EXPECT_FALSE(reverted->dirty());
}

// These exercise the product lifecycle with strict hash gating. Serializer
// opt-outs isolate raw-byte edits; the screen-model test retains its existing
// save refusal. Every file and project context belongs to this fixture.
class SessionRomIdentityTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root = MakeTempFilePath("yaze_session_identity");
    ASSERT_TRUE(std::filesystem::create_directories(root));
    a = root / "A.sfc";
    b = root / "B.sfc";
    WriteScreenModelTestRom(a, "IDENTITY A");
    WriteScreenModelTestRom(b, "IDENTITY B");
    manager = std::make_unique<EditorManager>();
    InitializeWithIsolatedSettings(*manager, &renderer);
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    ASSERT_OK(manager->OpenRomOrProject(a.string()));
    StrictProject();
    ASSERT_OK(manager->OpenRomOrProject(b.string()));
    StrictProject();
    Switch(0);
  }

  void TearDown() override {
    manager.reset();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  }

  void StrictProject() {
    DisableRomWritesForTest();
    core::FeatureFlags::get().kSaveAllPalettes = false;
    core::FeatureFlags::get().kSaveGfxGroups = false;
    auto* project = manager->GetCurrentProject();
    project->name = "Strict identity";
    project->filepath =
        (root /
         ("strict-" + std::to_string(manager->GetCurrentSessionId()) + ".yaze"))
            .string();
    // Explicitly avoid the editable-target exemption.
    project->rom_filename = (root / "different-edit-target.sfc").string();
    project->workspace_settings.backup_on_save = false;
    project->feature_flags = core::FeatureFlags::get();
    project->rom_metadata.write_policy = project::RomWritePolicy::kBlock;
    project->rom_metadata.expected_hash = manager->GetCurrentRomHash();
    ASSERT_FALSE(manager->IsRomHashMismatch());
  }

  void Switch(size_t index) {
    manager->SwitchToSession(index);
    if (manager->HasPendingUnsavedSessionAction()) {
      EXPECT_EQ(manager->GetPendingUnsavedSessionActionContinueLabel(),
                "Switch Without Saving");
      manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
    }
    ASSERT_EQ(manager->GetCurrentSessionIndex(), index);
  }

  RomSession* Session() {
    return manager->session_coordinator()->GetActiveRomSession();
  }

  void ExpectBaseline(const RomBaselineIdentity& baseline) {
    ASSERT_TRUE(Session()->rom_baseline.has_value());
    const auto& actual = *Session()->rom_baseline;
    EXPECT_EQ(actual.normalized_path, baseline.normalized_path);
    EXPECT_EQ(actual.editing_source_path, baseline.editing_source_path);
    EXPECT_EQ(actual.hashes.crc32, baseline.hashes.crc32);
    EXPECT_EQ(actual.hashes.legacy_crc32, baseline.hashes.legacy_crc32);
    EXPECT_EQ(actual.hashes.sha1, baseline.hashes.sha1);
    EXPECT_EQ(manager->GetCurrentRomHash(), baseline.hashes.crc32);
  }

  void CheckFailedRevertPreservesScreenModelAndUndo() {

    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kScreen));
    auto* screen = manager->GetCurrentEditorSet()->GetScreenEditor();
    ASSERT_NE(screen, nullptr);
    const auto baseline = *Session()->rom_baseline;
    const auto raw = manager->GetCurrentRom()->vector();
    const uint16_t before =
        ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen);
    ASSERT_NE(before, 0x0123);
    ScreenEditorSaveStoplossTestPeer::EditLoadedBossRoom(screen, 0x0123);
    ASSERT_TRUE(screen->HasPendingScreenChanges());
    ASSERT_TRUE(screen->CanUndo());
    const auto undo_description = screen->GetUndoDescription();
    EXPECT_EQ(manager->GetCurrentRom()->vector(), raw);

    WriteTooSmallForAssetsTestRom(a);
    const auto disk_hash = util::ComputeFileSha1Hex(a.string());
    ASSERT_OK(manager->RevertRomToSaved());
    ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
    manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
    EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
    const auto* toast = manager->toast_manager()->GetPendingToast(
        manager->toast_manager()->pending_count() - 1);
    ASSERT_NE(toast, nullptr);
    EXPECT_EQ(toast->type, ToastType::kError);
    EXPECT_NE(toast->message.find("Revert failed:"), std::string::npos);
    EXPECT_NE(absl::AsciiStrToLower(toast->message).find("palette"),
              std::string::npos);
    ExpectBaseline(baseline);
    EXPECT_EQ(manager->GetCurrentRom()->vector(), raw);
    EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), disk_hash);
    EXPECT_EQ(manager->GetCurrentEditorSet()->GetScreenEditor(), screen);
    EXPECT_TRUE(screen->HasPendingScreenChanges());
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), 0x0123);
    EXPECT_EQ(screen->GetUndoDescription(), undo_description);
    ASSERT_TRUE(screen->CanUndo());
    ASSERT_OK(screen->Undo());
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), before);
    ASSERT_OK(screen->Redo());
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), 0x0123);
  }

  FeatureFlagsGuard flags;
  ScopedImGuiContext imgui;
  gfx::NullRenderer renderer;
  std::unique_ptr<EditorManager> manager;
  std::filesystem::path root, a, b;
};

TEST_F(SessionRomIdentityTest, SwitchedRawEditSavesAndFreshReopens) {
  const auto baseline = *Session()->rom_baseline;
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto bytes = manager->GetCurrentRom()->vector();
  Switch(1);
  Switch(0);
  ExpectBaseline(baseline);
  EXPECT_FALSE(manager->IsRomHashMismatch());
  ASSERT_OK(manager->SaveRom());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(a.string()));
  EXPECT_EQ(reopened.vector(), bytes);
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  EXPECT_EQ(manager->GetCurrentRomHash(),
            util::ComputeRomHash(reopened.data(), reopened.size()));
  EXPECT_EQ(Session()->rom_baseline->normalized_path, a.string());
  EXPECT_EQ(manager->GetCurrentProject()->rom_metadata.expected_hash,
            baseline.hashes.crc32);
}

TEST_F(SessionRomIdentityTest, SwitchedRawEditSaveAsRebindsOnlyAfterCommit) {
  const auto baseline = *Session()->rom_baseline;
  const auto source_hash = util::ComputeFileSha1Hex(a.string());
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto bytes = manager->GetCurrentRom()->vector();
  Switch(1);
  Switch(0);
  ExpectBaseline(baseline);
  const auto destination = root / "saved.sfc";
  ASSERT_OK(manager->SaveRomAs(destination.string()));
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(destination.string()));
  EXPECT_EQ(reopened.vector(), bytes);
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), source_hash);
  const auto committed = *Session()->rom_baseline;
  EXPECT_EQ(committed.normalized_path, destination.string());
  EXPECT_EQ(committed.hashes.crc32,
            util::ComputeRomHash(reopened.data(), reopened.size()));
  EXPECT_EQ(manager->GetCurrentProject()->rom_metadata.expected_hash,
            baseline.hashes.crc32);
  // The committed identity must survive another edit/activation unchanged.
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1235, 0x72));
  Switch(1);
  Switch(0);
  ExpectBaseline(committed);
}

TEST_F(SessionRomIdentityTest,
       EditableSaveAsRetainsSourceAcrossFailureSwitchAndRepeatedSaves) {
  auto* project = manager->GetCurrentProject();
  project->rom_filename = a.string();
  project->build_target = (root / "patched.sfc").string();
  const auto expected_hash = project->rom_metadata.expected_hash;
  const auto project_path = project->filepath;
  const auto source_hash = util::ComputeFileSha1Hex(a.string());
  const auto first = root / "first.sfc";
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager->SaveRomAs(first.string()));
  const auto committed = *Session()->rom_baseline;
  EXPECT_EQ(committed.normalized_path, first.string());
  EXPECT_EQ(committed.editing_source_path, a.string());
  EXPECT_FALSE(manager->IsRomHashMismatch());
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1235, 0x72));
  const auto pending = manager->GetCurrentRom()->vector();
  const auto first_hash = util::ComputeFileSha1Hex(first.string());
  const auto second = root / "second.sfc";
  {
    test::ScopedRomStagingFailure fault;
    const auto failed = manager->SaveRomAs(second.string());
    EXPECT_FALSE(failed.ok());
    EXPECT_NE(failed.message().find("staging failure injected for testing"),
              absl::string_view::npos)
        << failed;
  }
  ExpectBaseline(committed);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), pending);
  EXPECT_TRUE(manager->GetCurrentRom()->dirty());
  EXPECT_FALSE(std::filesystem::exists(second));
  EXPECT_EQ(util::ComputeFileSha1Hex(first.string()), first_hash);
  Switch(1);
  EXPECT_EQ(Session()->rom_baseline->editing_source_path, b.string());
  Switch(0);
  ExpectBaseline(committed);
  EXPECT_FALSE(manager->IsRomHashMismatch());
  ASSERT_OK(manager->SaveRomAs(second.string()));
  EXPECT_EQ(Session()->rom_baseline->editing_source_path, a.string());
  EXPECT_EQ(Session()->rom_baseline->normalized_path, second.string());
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1236, 0x31));
  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(ReadByteAt(second, 0x1236), 0x31);
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), source_hash);
  EXPECT_EQ(project->rom_metadata.expected_hash, expected_hash);
  EXPECT_EQ(project->filepath, project_path);

  // The session's own Save As does not authorize writing a build output.
  const auto saved = *Session()->rom_baseline;
  const auto blocked = manager->SaveRomAs(project->build_target);
  EXPECT_EQ(blocked.code(), absl::StatusCode::kPermissionDenied) << blocked;
  EXPECT_NE(blocked.message().find("build output"), absl::string_view::npos);
  EXPECT_FALSE(std::filesystem::exists(project->build_target));
  ExpectBaseline(saved);
  // Changing the configured editable target also removes this exemption.
  project->rom_filename = (root / "different-edit-target.sfc").string();
  EXPECT_TRUE(manager->IsRomHashMismatch());
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kPermissionDenied);
  ExpectBaseline(saved);
}

TEST_F(SessionRomIdentityTest,
       HashMatchedForeignSaveDoesNotAcquireEditableSource) {
  // StrictProject deliberately configures a different editable target. A hash
  // match permits the first save but must not turn it into a trusted lineage.
  const auto expected_hash =
      manager->GetCurrentProject()->rom_metadata.expected_hash;
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto first = root / "foreign-copy.sfc";
  ASSERT_OK(manager->SaveRomAs(first.string()));
  EXPECT_TRUE(manager->IsRomHashMismatch());
  const auto saved = *Session()->rom_baseline;
  const auto disk_hash = util::ComputeFileSha1Hex(first.string());
  const auto second = root / "refused-copy.sfc";
  EXPECT_EQ(manager->SaveRomAs(second.string()).code(),
            absl::StatusCode::kPermissionDenied);
  EXPECT_FALSE(std::filesystem::exists(second));
  EXPECT_EQ(util::ComputeFileSha1Hex(first.string()), disk_hash);
  ExpectBaseline(saved);
  EXPECT_EQ(manager->GetCurrentProject()->rom_metadata.expected_hash,
            expected_hash);
}

TEST_F(SessionRomIdentityTest, ReloadingSavedCopyResetsEditableSource) {
  ASSERT_OK(manager->EnsureGameDataLoaded());
  manager->GetCurrentProject()->rom_filename = a.string();
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto destination = root / "saved-copy.sfc";
  ASSERT_OK(manager->SaveRomAs(destination.string()));
  EXPECT_EQ(Session()->rom_baseline->editing_source_path, a.string());
  const auto saved = *Session()->rom_baseline;
  // Failed external replacement preserves our own committed lineage.
  WriteTooSmallForAssetsTestRom(destination);
  EXPECT_FALSE(manager->RevertRomToSaved().ok());
  ExpectBaseline(saved);
  // Once different disk bytes are loaded successfully, their source is the
  // replacement file, not the original editable target.
  WriteScreenModelTestRom(destination, "EXTERNAL REPLACEMENT");
  ASSERT_OK(manager->RevertRomToSaved());
  EXPECT_EQ(Session()->rom_baseline->editing_source_path, destination.string());
  EXPECT_TRUE(manager->IsRomHashMismatch());
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kPermissionDenied);
}

TEST_F(SessionRomIdentityTest, TwoDirtySessionsKeepTheirOwnPolicyAndIdentity) {
  auto* a_rom = manager->GetCurrentRom();
  const auto a_baseline = *Session()->rom_baseline;
  ASSERT_OK(a_rom->WriteByte(0x1234, 0xA5));
  Switch(1);
  auto* b_rom = manager->GetCurrentRom();
  const auto b_baseline = *Session()->rom_baseline;
  ASSERT_NE(a_baseline.hashes.crc32, b_baseline.hashes.crc32);
  ASSERT_OK(b_rom->WriteByte(0x1234, 0x72));
  for (int repeat = 0; repeat < 2; ++repeat) {
    Switch(0);
    ExpectBaseline(a_baseline);
    EXPECT_FALSE(manager->IsRomHashMismatch());
    EXPECT_TRUE(a_rom->dirty());
    EXPECT_EQ(a_rom->vector()[0x1234], 0xA5);
    Switch(1);
    ExpectBaseline(b_baseline);
    EXPECT_FALSE(manager->IsRomHashMismatch());
    EXPECT_TRUE(b_rom->dirty());
    EXPECT_EQ(b_rom->vector()[0x1234], 0x72);
  }
  // The pointer-selection entry point is activation too, including same ROM.
  ASSERT_OK(manager->SetCurrentRom(a_rom));
  ExpectBaseline(a_baseline);
  ASSERT_OK(manager->SetCurrentRom(a_rom));
  ExpectBaseline(a_baseline);
  // The frame loop visits both sessions through transient activation.
  ImGui::NewFrame();
  manager->session_coordinator()->UpdateSessions();
  ImGui::Render();
  EXPECT_EQ(manager->GetCurrentRom(), a_rom);
  ExpectBaseline(a_baseline);
  EXPECT_FALSE(manager->IsRomHashMismatch());
  EXPECT_EQ(ReadByteAt(a, 0x1234), 0);
  EXPECT_EQ(ReadByteAt(b, 0x1234), 0);
}

TEST_F(SessionRomIdentityTest, FailedSaveAsKeepsBaselineAndPendingRawBytes) {
  const auto baseline = *Session()->rom_baseline;
  const auto disk_hash = util::ComputeFileSha1Hex(a.string());
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto bytes = manager->GetCurrentRom()->vector();
  Switch(1);
  Switch(0);
  const auto parent_file = root / "not-a-directory";
  std::ofstream(parent_file) << "PRESERVE";
  const auto destination_hash = util::ComputeFileSha1Hex(parent_file.string());
  const auto status = manager->SaveRomAs((parent_file / "fail.sfc").string());
  EXPECT_FALSE(status.ok());
  EXPECT_NE(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_NE(
      std::string(status.message()).find("Could not create temp ROM file"),
      std::string::npos)
      << status;
  ExpectBaseline(baseline);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
  EXPECT_TRUE(manager->GetCurrentRom()->dirty());
  EXPECT_EQ(manager->GetCurrentRom()->filename(), a.string());
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), disk_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(parent_file.string()), destination_hash);
}

TEST_F(SessionRomIdentityTest, FailedRevertRestoresDirtyBytesAndPriorBaseline) {
  ASSERT_OK(manager->EnsureGameDataLoaded());
  const auto baseline = *Session()->rom_baseline;
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto bytes = manager->GetCurrentRom()->vector();
  const auto id = manager->GetCurrentSessionId();
  // Pass file loading, then fail shared-asset validation on the palette table.
  WriteTooSmallForAssetsTestRom(a);
  const auto external_disk_hash = util::ComputeFileSha1Hex(a.string());
  ASSERT_OK(manager->RevertRomToSaved());
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  const auto* toast = manager->toast_manager()->GetPendingToast(
      manager->toast_manager()->pending_count() - 1);
  ASSERT_NE(toast, nullptr);
  EXPECT_EQ(toast->type, ToastType::kError);
  EXPECT_NE(toast->message.find("Revert failed:"), std::string::npos);
  EXPECT_NE(absl::AsciiStrToLower(toast->message).find("palette"),
            std::string::npos);
  EXPECT_EQ(manager->GetCurrentSessionId(), id);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
  EXPECT_TRUE(manager->GetCurrentRom()->dirty());
  EXPECT_EQ(manager->GetCurrentRom()->filename(), a.string());
  EXPECT_TRUE(Session()->game_data_loaded);
  ExpectBaseline(baseline);
  EXPECT_FALSE(manager->IsRomHashMismatch());
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), external_disk_hash);
  Switch(1);
  Switch(0);
  ExpectBaseline(baseline);
}

TEST_F(SessionRomIdentityTest, FailedRevertPreservesScreenModelAndUndo) {
  CheckFailedRevertPreservesScreenModelAndUndo();
}

TEST_F(SessionRomIdentityTest,
       FailedFullLoadRevertPreservesScreenModelAndUndo) {
  manager->SetAssetLoadMode(AssetLoadMode::kFull);
  CheckFailedRevertPreservesScreenModelAndUndo();
}

TEST_F(SessionRomIdentityTest,
       SuccessfulRevertAndSwapCaptureReplacementIdentity) {
  const auto baseline = *Session()->rom_baseline;
  WriteByteAt(a, 0x2000, 0x5A);
  ASSERT_OK(manager->RevertRomToSaved());
  EXPECT_NE(manager->GetCurrentRomHash(), baseline.hashes.crc32);
  EXPECT_EQ(manager->GetCurrentRomHash(),
            util::ComputeRomHash(manager->GetCurrentRom()->data(),
                                 manager->GetCurrentRom()->size()));
  const auto replacement = *Session()->rom_baseline;
  EXPECT_EQ(replacement.normalized_path, a.string());
  EXPECT_EQ(replacement.editing_source_path, a.string());
  Switch(1);
  Switch(0);
  ExpectBaseline(replacement);
  // Capturing does not silently rewrite the project's expected hash.
  EXPECT_EQ(manager->GetCurrentProject()->rom_metadata.expected_hash,
            baseline.hashes.crc32);

  const auto replacement_file = root / "replacement.sfc";
  WriteScreenModelTestRom(replacement_file, "REBOUND IDENTITY");
  const auto source_hash = util::ComputeFileSha1Hex(a.string());
  ASSERT_OK(manager->SwapProjectRom(replacement_file.string()));
  const auto rebound = *Session()->rom_baseline;
  EXPECT_EQ(rebound.normalized_path, replacement_file.string());
  EXPECT_EQ(rebound.editing_source_path, replacement_file.string());
  EXPECT_EQ(rebound.hashes.crc32,
            util::ComputeRomHash(manager->GetCurrentRom()->data(),
                                 manager->GetCurrentRom()->size()));
  EXPECT_NE(rebound.hashes.crc32, replacement.hashes.crc32);
  EXPECT_EQ(manager->GetCurrentProject()->rom_metadata.expected_hash,
            baseline.hashes.crc32);
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), source_hash);
  Switch(1);
  Switch(0);
  ExpectBaseline(rebound);
}

TEST_F(SessionRomIdentityTest,
       CloseToDirtySurvivorAndEmptyDuplicateClearIdentity) {
  const auto baseline = *Session()->rom_baseline;
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  Switch(1);
  manager->CloseCurrentSession();
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  ExpectBaseline(baseline);
  EXPECT_FALSE(manager->IsRomHashMismatch());
  manager->DuplicateCurrentSession();
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);
  EXPECT_FALSE(Session()->rom.is_loaded());
  EXPECT_FALSE(Session()->rom_baseline.has_value());
  EXPECT_TRUE(manager->GetCurrentRomHash().empty());
  manager->CloseCurrentSession();
  ExpectBaseline(baseline);
  manager->CloseRom();
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_EQ(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(manager->GetCurrentRomHash().empty());
  manager->CreateNewSession();
  ASSERT_NE(Session(), nullptr);
  EXPECT_FALSE(Session()->rom_baseline.has_value());
  EXPECT_TRUE(manager->GetCurrentRomHash().empty());
}

TEST_F(SessionRomIdentityTest,
       ModelOnlyEditAndUndoSurviveSwitchAndSaveRefusal) {
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kScreen));
  auto* screen = manager->GetCurrentEditorSet()->GetScreenEditor();
  ASSERT_NE(screen, nullptr);
  // Load a valid model before injecting the unsupported Save layout.
  ASSERT_FALSE(manager->GetCurrentRom()->dirty());
  ASSERT_OK(
      manager->GetCurrentRom()->WriteByte(zelda3::kDungeonMapExpCheck, 0xEA));
  // Fault setup must not turn this model-only scenario into raw ROM work.
  manager->GetCurrentRom()->ClearDirty();
  ASSERT_FALSE(manager->GetCurrentRom()->dirty());
  const auto baseline = *Session()->rom_baseline;
  const auto raw = manager->GetCurrentRom()->vector();
  const uint16_t before =
      ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen);
  ASSERT_NE(before, 0x0123);
  ScreenEditorSaveStoplossTestPeer::EditLoadedBossRoom(screen, 0x0123);
  ASSERT_TRUE(screen->HasPendingScreenChanges());
  ASSERT_TRUE(screen->CanUndo());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  EXPECT_EQ(manager->GetCurrentRom()->vector(), raw);
  core::FeatureFlags::get().kSaveDungeonMaps = true;
  Switch(1);
  Switch(0);
  EXPECT_EQ(manager->GetCurrentEditorSet()->GetScreenEditor(), screen);
  ExpectBaseline(baseline);
  EXPECT_FALSE(manager->IsRomHashMismatch());
  EXPECT_EQ(manager->GetCurrentRom()->vector(), raw);
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), 0x0123);
  ASSERT_OK(screen->Undo());
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), before);
  ASSERT_OK(screen->Redo());
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), 0x0123);
  const auto undo_description = screen->GetUndoDescription();
  // This identity fixture has an unsupported map-layout marker. The failed
  // product save must preserve its edited model and history after switching.
  const auto destination = root / "model-refused.sfc";
  const auto source_hash = util::ComputeFileSha1Hex(a.string());
  const auto failed = manager->SaveRomAs(destination.string());
  EXPECT_EQ(failed.code(), absl::StatusCode::kFailedPrecondition) << failed;
  EXPECT_NE(std::string(failed.message()).find("Unsupported dungeon map"),
            std::string::npos);
  ExpectBaseline(baseline);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), raw);
  EXPECT_TRUE(screen->HasPendingScreenChanges());
  EXPECT_TRUE(screen->CanUndo());
  EXPECT_EQ(screen->GetUndoDescription(), undo_description);
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), 0x0123);
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), source_hash);
  EXPECT_EQ(Session()->rom_baseline->normalized_path, a.string());
  EXPECT_EQ(manager->GetCurrentProject()->rom_metadata.expected_hash,
            baseline.hashes.crc32);
}

// Real coordinator activation with loaded ROMs, not manual Arena owner changes.
class GraphicsSessionActivationTest : public SessionRomIdentityTest {
 protected:
  void SetUp() override {
    SessionRomIdentityTest::SetUp();
    for (size_t i = 0; i < 2; ++i) {
      Switch(i);
      ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
      sessions[i] = Session();
      graphics[i] = manager->GetCurrentEditorSet()->GetEditorAs<GraphicsEditor>(
          EditorType::kGraphics);
      ASSERT_NE(graphics[i], nullptr);
      ASSERT_TRUE(Session()->game_data.sheet_store.HasSheet(0));
      // Distinct fixture colors make cross-session contamination observable.
      Session()->game_data.palette_groups.overworld_main.SetColor(
          0, 0, gfx::SnesColor(uint16_t(i == 0 ? 0x001F : 0x03E0)));
      *graphics[i]->active() = false;
    }
    Switch(0);
  }

  GraphicsEditorState& State(size_t i) {
    return GraphicsEditorSaveStoplossTestPeer::State(graphics[i]);
  }
  RomSession* sessions[2]{};
  GraphicsEditor* graphics[2]{};
};

TEST_F(GraphicsSessionActivationTest, SwitchPreservesPixelsPaletteAndUndo) {
  auto& arena = gfx::Arena::Get();
  ASSERT_EQ(arena.gfx_sheets_owner(), &sessions[0]->game_data);
  auto* sheet_a = arena.mutable_gfx_sheet(0);
  const auto original_a = sheet_a->vector();
  const auto rom_a = sessions[0]->rom.vector();
  const auto rom_b = sessions[1]->rom.vector();
  const auto baseline = *sessions[0]->rom_baseline;
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics[0], 3));
  ASSERT_OK(SetGraphicsPreviewPalette(State(0), 0,
                                      GraphicsPaletteSelection{"ow_main"}));
  Switch(1);
  ASSERT_EQ(arena.gfx_sheets_owner(), &sessions[1]->game_data);
  auto* sheet_b = arena.mutable_gfx_sheet(0);
  EXPECT_NE(sheet_a, sheet_b);
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics[1], 5));
  ASSERT_OK(SetGraphicsPreviewPalette(State(1), 0,
                                      GraphicsPaletteSelection{"ow_main"}));
  for (int repeat = 0; repeat < 3; ++repeat) {
    Switch(0);
    EXPECT_EQ(arena.mutable_gfx_sheet(0), sheet_a);
    EXPECT_EQ(sheet_a->vector()[0], 3);
    const auto* colors = platform::GetSurfacePalette(sheet_a->surface());
    ASSERT_NE(colors, nullptr);
    EXPECT_EQ(colors->colors[1].r, 255);
    EXPECT_EQ(colors->colors[1].g, 0);
    ASSERT_NE(State(0).PreviewPalette(0), nullptr);
    EXPECT_EQ(State(0).PreviewPalette(0)->group, "ow_main");
    ExpectBaseline(baseline);
    ASSERT_OK(graphics[0]->Undo());
    EXPECT_EQ(sheet_a->vector(), original_a);
    ASSERT_OK(graphics[0]->Redo());
    EXPECT_EQ(sheet_a->vector()[0], 3);
    Switch(1);
    EXPECT_EQ(arena.mutable_gfx_sheet(0), sheet_b);
    EXPECT_EQ(sheet_b->vector()[0], 5);
    colors = platform::GetSurfacePalette(sheet_b->surface());
    ASSERT_NE(colors, nullptr);
    EXPECT_EQ(colors->colors[1].g, 255);
    EXPECT_EQ(colors->colors[1].r, 0);
    EXPECT_TRUE(graphics[1]->CanUndo());
  }
  EXPECT_EQ(sessions[0]->game_data.sheet_store.Sheet(0)[0], 3);
  EXPECT_EQ(sessions[1]->game_data.sheet_store.Sheet(0)[0], 5);
  EXPECT_TRUE(graphics[0]->HasPendingGraphicsChanges());
  EXPECT_TRUE(graphics[1]->HasPendingGraphicsChanges());
  EXPECT_EQ(sessions[0]->rom.vector(), rom_a);
  EXPECT_EQ(sessions[1]->rom.vector(), rom_b);
}

TEST_F(GraphicsSessionActivationTest, FrameSwitchesAndCloseKeepCacheOwnership) {
  auto& arena = gfx::Arena::Get();
  auto* sheet_a = arena.mutable_gfx_sheet(0);
  Switch(1);
  auto* sheet_b = arena.mutable_gfx_sheet(0);
  ASSERT_NE(sheet_a, sheet_b);
  // Both queued commands must still address their own live bitmap after the
  // real frame loop visits B and restores A.
  arena.ClearTextureQueue();
  arena.NotifySheetModified(0);
  Switch(0);
  arena.NotifySheetModified(0);
  auto* events = ContentRegistry::Context::event_bus();
  ASSERT_NE(events, nullptr);
  std::vector<size_t> visits;
  const auto observer = events->Subscribe<SessionSwitchedEvent>(
      [&](const SessionSwitchedEvent& event) {
        if (!event.transient)
          return;
        visits.push_back(event.new_index);
        EXPECT_EQ(arena.gfx_sheets_owner(), &event.session->game_data);
        EXPECT_EQ(arena.mutable_gfx_sheet(0),
                  event.new_index == 0 ? sheet_a : sheet_b);
      });
  ImGui::NewFrame();
  manager->session_coordinator()->UpdateSessions();
  ImGui::Render();
  events->Unsubscribe(observer);
  EXPECT_EQ(visits, (std::vector<size_t>{1, 0}));
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0);
  EXPECT_EQ(arena.gfx_sheets_owner(), &sessions[0]->game_data);
  EXPECT_EQ(arena.mutable_gfx_sheet(0), sheet_a);
  EXPECT_TRUE(arena.HasPendingTextureCommand(
      gfx::Arena::TextureCommandType::CREATE, sheet_a));
  EXPECT_TRUE(arena.HasPendingTextureCommand(
      gfx::Arena::TextureCommandType::CREATE, sheet_b));
  manager->session_coordinator()->CloseSessionAllowingEmpty(1);
  EXPECT_EQ(arena.gfx_sheets_owner(), &sessions[0]->game_data);
  EXPECT_EQ(arena.texture_command_queue_size(), 1);
  manager->session_coordinator()->CloseSessionAllowingEmpty(0);
  EXPECT_EQ(arena.gfx_sheets_owner(), nullptr);
  EXPECT_EQ(arena.texture_command_queue_size(), 0);
}

TEST_F(GraphicsSessionActivationTest, QueuedUploadsKeepBothSessionsAlive) {
  class RecordingRenderer : public gfx::NullRenderer {
   public:
    gfx::TextureHandle CreateTexture(int, int) override {
      return reinterpret_cast<gfx::TextureHandle>(++next);
    }
    void UpdateTexture(gfx::TextureHandle texture,
                       const gfx::Bitmap& bitmap) override {
      uploads[texture] = bitmap.vector()[0];
    }
    void DestroyTexture(gfx::TextureHandle texture) override {
      destroyed.push_back(texture);
    }
    uintptr_t next = 0;
    std::map<gfx::TextureHandle, uint8_t> uploads;
    std::vector<gfx::TextureHandle> destroyed;
  } recorder;
  auto& arena = gfx::Arena::Get();
  // Limit this renderer trace to our two explicitly requested sheets.
  arena.ClearTextureQueue();
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics[0], 3));
  auto* sheet_a = arena.mutable_gfx_sheet(0);
  Switch(1);
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics[1], 5));
  auto* sheet_b = arena.mutable_gfx_sheet(0);
  Switch(0);
  arena.ProcessTextureQueue(&recorder);
  const auto texture_a = sheet_a->texture();
  const auto texture_b = sheet_b->texture();
  EXPECT_NE(texture_a, nullptr);
  EXPECT_NE(texture_b, nullptr);
  EXPECT_NE(texture_a, texture_b);
  EXPECT_EQ(recorder.uploads[texture_a], 3);
  EXPECT_EQ(recorder.uploads[texture_b], 5);
  EXPECT_TRUE(recorder.destroyed.empty());
  Switch(1);
  EXPECT_EQ(arena.mutable_gfx_sheet(0)->texture(), texture_b);
  Switch(0);
  EXPECT_EQ(arena.mutable_gfx_sheet(0)->texture(), texture_a);
  manager->session_coordinator()->CloseSessionAllowingEmpty(1);
  // Texture retirement is deferred until the frame has finished drawing.
  EXPECT_TRUE(recorder.destroyed.empty());
  arena.DrainRetiredBitmaps(&recorder);
  EXPECT_EQ(recorder.destroyed, (std::vector<gfx::TextureHandle>{texture_b}));
  manager->session_coordinator()->CloseSessionAllowingEmpty(0);
  arena.DrainRetiredBitmaps(&recorder);
  EXPECT_EQ(recorder.destroyed,
            (std::vector<gfx::TextureHandle>{texture_b, texture_a}));
  EXPECT_EQ(arena.gfx_sheets_owner(), nullptr);
}

// Exercise the registered workspace and real ImGui inputs on disposable ROMs.
class PaletteWorkspaceTest : public SessionRomIdentityTest {
 protected:
  void SetUp() override {
    SessionRomIdentityTest::SetUp();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1440, 1000);
    io.DeltaTime = 1.0f / 60;
    io.ConfigInputTrickleEventQueue = false;
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
    palette = manager->GetCurrentEditorSet()->GetEditorAs<PaletteEditor>(
        EditorType::kPalette);
    ASSERT_NE(palette, nullptr);
    workspace =
        manager->window_manager().GetWindowContent(0, "palette.control_panel");
    ASSERT_NE(workspace, nullptr);
    // Ordinary navigation should not open comparison windows.
    for (const char* id :
         {"palette.ow_main", "palette.ow_animated", "palette.dungeon_main"})
      manager->window_manager().CloseWindow(0, id);
    Frame();
    Frame();
  }
  void TearDown() override {
    gui::WidgetIdRegistry::Instance().Clear();
    SessionRomIdentityTest::TearDown();
  }
  void Frame(float width = 1000) {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    if (visit_sessions_)
      manager->session_coordinator()->UpdateSessions();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, 820), ImGuiCond_Always);
    ImGui::Begin("PaletteWorkspaceTestHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    workspace->Draw(nullptr);
    ImGui::End();
    ImGui::Render();
  }
  std::optional<gui::WidgetIdRegistry::WidgetInfo> Widget(const char* name) {
    for (const auto& [path, item] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets())
      if (item.label == gui::WidgetIdRegistry::NormalizeLabel(name))
        return item;
    return std::nullopt;
  }
  void Click(const char* name, float width = 1000) {
    const auto item = Widget(name);
    ASSERT_TRUE(item) << name;
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent((item->bounds.min_x + item->bounds.max_x) / 2,
                        (item->bounds.min_y + item->bounds.max_y) / 2);
    Frame(width);
    io.AddMouseButtonEvent(0, true);
    Frame(width);
    io.AddMouseButtonEvent(0, false);
    Frame(width);
    Frame(width);
  }
  void EnterColor(const char* value) {
    Click("SNES color");
    auto& io = ImGui::GetIO();
    // AddKeyEvent takes physical modifiers; ImGui swaps Command internally.
    const ImGuiKey command =
        io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    io.AddKeyEvent(command, true);
    io.AddKeyEvent(ImGuiKey_A, true);
    Frame();
    io.AddKeyEvent(ImGuiKey_A, false);
    io.AddKeyEvent(command, false);
    Frame();
    io.AddInputCharactersUTF8(value);
    Frame();
    io.AddKeyEvent(ImGuiKey_Enter, true);
    Frame();
    io.AddKeyEvent(ImGuiKey_Enter, false);
    Frame();
    Frame();
  }
  // Hit the rendered hue wheel, then move it across multiple actual frames.
  void MoveOnWheel(float angle) {
    const auto item = Widget("Palette color picker");
    ASSERT_TRUE(item);
    const float width = ImGui::GetFontSize() * 19;
    const float bar = ImGui::GetFrameHeight();
    const float size = width - bar - ImGui::GetStyle().ItemInnerSpacing.x;
    const ImVec2 center(item->bounds.min_x + (size + bar) * 0.5f,
                        item->bounds.min_y + size * 0.5f);
    ImGui::GetIO().AddMousePosEvent(center.x + size * 0.46f * std::cos(angle),
                                    center.y + size * 0.46f * std::sin(angle));
    Frame();
  }
  void StartWheelDrag() {
    MoveOnWheel(0.5f);
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    Frame();
  }
  void ReleaseWheel() {
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    Frame();
    Frame();
  }
  std::optional<ImU32> SwatchColor(const char* name) {
    auto item = Widget(name);
    if (!item)
      return std::nullopt;
    auto* window = ImGui::FindWindowByName(item->window_name.c_str());
    if (!window)
      return std::nullopt;
    const ImVec2 point(item->bounds.min_x + 7, item->bounds.min_y + 7);
    const auto& draw = *window->DrawList;
    std::optional<ImU32> result;
    for (const auto& cmd : draw.CmdBuffer) {
      for (unsigned i = 0; i + 2 < cmd.ElemCount; i += 3) {
        const auto& a =
            draw.VtxBuffer[cmd.VtxOffset + draw.IdxBuffer[cmd.IdxOffset + i]];
        const auto& b = draw.VtxBuffer[cmd.VtxOffset +
                                       draw.IdxBuffer[cmd.IdxOffset + i + 1]];
        const auto& c = draw.VtxBuffer[cmd.VtxOffset +
                                       draw.IdxBuffer[cmd.IdxOffset + i + 2]];
        if (a.col == b.col && b.col == c.col &&
            ImTriangleContainsPoint(a.pos, b.pos, c.pos, point))
          result = a.col;
      }
    }
    return result;
  }
  bool visit_sessions_ = false;
  PaletteEditor* palette = nullptr;
  WindowContent* workspace = nullptr;
};

TEST_F(PaletteWorkspaceTest, NavigationFitsAndDoesNotMultiplyWindows) {
  const auto before = manager->GetCurrentRom()->vector();
  Click("Dungeon Main");
  EXPECT_FALSE(
      manager->window_manager().IsWindowOpen(0, "palette.dungeon_main"));
  auto* panel = dynamic_cast<DungeonMainPalettePanel*>(
      manager->window_manager().GetWindowContent(0, "palette.dungeon_main"));
  ASSERT_NE(panel, nullptr);
  for (float width : {720.f, 1000.f, 1280.f}) {
    Frame(width);
    Frame(width);
    Click("Palette color 14", width);
    EXPECT_EQ(panel->GetSelectedColorIndex(), 14);
    auto cell = Widget("Palette color 14");
    ASSERT_TRUE(cell);
    EXPECT_LT(cell->bounds.max_x, width + 10);
    for (auto* win : ImGui::GetCurrentContext()->Windows)
      if (win->Active && std::string(win->Name).find(
                             "PaletteWorkspaceTestHost") != std::string::npos)
        EXPECT_LE(win->ScrollMax.x, 0.f) << win->Name;
  }
  palette->JumpToPalette("dungeon_main", 2);
  Frame();
  Frame();
  EXPECT_EQ(panel->GetSelectedPaletteIndex(), 2);
  EXPECT_EQ(panel->GetSelectedColorIndex(), -1);
  EXPECT_FALSE(
      manager->window_manager().IsWindowOpen(0, "palette.dungeon_main"));
  Click("Open comparison window");
  EXPECT_TRUE(
      manager->window_manager().IsWindowOpen(0, "palette.dungeon_main"));
  EXPECT_EQ(manager->GetCurrentRom()->vector(), before);
  const auto preset = LayoutPresets::GetDefaultPreset(EditorType::kPalette);
  EXPECT_EQ(preset.default_visible_panels,
            (std::vector<std::string>{"palette.control_panel"}));
}

TEST_F(PaletteWorkspaceTest, ColorInputUndoAndOriginalUseTheSameModel) {
  Click("Dungeon Main");
  Click("Palette color 3");
  auto& pm = gfx::PaletteManager::Get();
  const auto original = pm.GetColor("dungeon_main", 0, 3);
  const auto bytes = manager->GetCurrentRom()->vector();
  EnterColor("001F");
  ASSERT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  EXPECT_EQ(pm.GetOriginalColor("dungeon_main", 0, 3).snes(), original.snes());
  EXPECT_EQ(SwatchColor("Current palette color"),
            ImGui::GetColorU32(
                gui::ConvertSnesColorToImVec4(gfx::SnesColor(0x001F))));
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), original.snes());
  EXPECT_EQ(SwatchColor("Current palette color"),
            ImGui::GetColorU32(gui::ConvertSnesColorToImVec4(original)));
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  Click("Restore original palette color");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), original.snes());
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
  EnterColor("FFFF");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), original.snes());
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
}

TEST_F(PaletteWorkspaceTest, LegacyAuxiliaryNavigationUsesAllTwentyOneColors) {
  auto& pm = gfx::PaletteManager::Get();
  ASSERT_EQ(Session()->game_data.palette_groups.overworld_aux.size(), 20);
  Click("Overworld Auxiliary");
  ASSERT_TRUE(Widget("Palette record"));
  Click("Palette color 20");
  EnterColor("1234");
  EXPECT_EQ(pm.GetColor("ow_aux", 0, 20).snes(), 0x1234);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("ow_aux", 0, 20).snes(), 0);
  EXPECT_FALSE(manager->window_manager().IsWindowOpen(0, "palette.ow_aux"));
}

TEST_F(PaletteWorkspaceTest,
       BoundAuxiliaryRecordUsesNormalColorHistorySaveAndFreshReopen) {
  auto fixture = test::BuildOracleGfxSheetTestRom();
  fixture.bytes.resize(4 * 1024 * 1024, 0);
  const auto path = root / "bound-aux.sfc";
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              fixture.bytes.size());
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(path.string()));
  StrictProject();
  auto* project = manager->GetCurrentProject();
  project->rom_address_overrides.addresses = {
      {core::RomAddressKey::kOverworldAuxPaletteExtensionPc, 0x22F900},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionCount, 32},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionAbi, 1}};
  Session()->project_context = *project;
  ASSERT_OK(manager->EnsureGameDataLoaded());
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  palette = manager->GetCurrentEditorSet()->GetEditorAs<PaletteEditor>(
      EditorType::kPalette);
  ASSERT_NE(palette, nullptr);
  workspace = manager->window_manager().GetWindowContent(
      manager->GetCurrentSessionId(), "palette.control_panel");
  ASSERT_NE(workspace, nullptr);
  ASSERT_EQ(Session()->game_data.palette_groups.overworld_aux.size(), 52);
  Frame();
  Frame();
  Click("Overworld Auxiliary");
  palette->JumpToPalette("ow_aux", 21);
  Frame();
  Click("Palette color 20");
  auto& pm = gfx::PaletteManager::Get();
  const auto original = pm.GetColor("ow_aux", 21, 20).snes();
  EnterColor("1234");
  ASSERT_EQ(pm.GetColor("ow_aux", 21, 20).snes(), 0x1234);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("ow_aux", 21, 20).snes(), original);
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("ow_aux", 21, 20).snes(), 0x1234);
  auto expected = manager->GetCurrentRom()->vector();
  constexpr uint32_t kColorPc = 0x22F900 + 42 + 40;
  expected[kColorPc] = 0x34;
  expected[kColorPc + 1] = 0x12;
  const auto layout = *Session()->game_data.overworld_palette_layout;
  core::FeatureFlags::get().kSaveAllPalettes = true;
  project->feature_flags = core::FeatureFlags::get();
  Click("Save ROM");
  ASSERT_FALSE(pm.HasUnsavedChanges());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(path.string()));
  EXPECT_EQ(reopened.vector(), expected);
  gfx::PaletteGroupMap groups;
  ASSERT_OK(gfx::LoadAllPalettes(reopened.vector(), groups, layout));
  ASSERT_EQ(groups.overworld_aux.size(), 52);
  EXPECT_EQ(groups.overworld_aux.palette_ref(21)[20].snes(), 0x1234);
}

TEST_F(PaletteWorkspaceTest,
       BoundMainAndAnimatedRecordsUseNormalColorHistorySaveAndFreshReopen) {
  auto fixture = test::BuildOracleGfxSheetTestRom();
  fixture.bytes.resize(4 * 1024 * 1024, 0);
  const auto path = root / "bound-main-anim.sfc";
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              fixture.bytes.size());
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(path.string()));
  StrictProject();
  auto* project = manager->GetCurrentProject();
  project->rom_address_overrides.addresses = {
      {core::RomAddressKey::kOverworldMainPaletteExtensionPc, 0x22F400},
      {core::RomAddressKey::kOverworldMainPaletteExtensionCount, 16},
      {core::RomAddressKey::kOverworldMainPaletteExtensionAbi, 1},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionPc, 0x22F900},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionCount, 32},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionAbi, 1},
      {core::RomAddressKey::kOverworldAnimPaletteExtensionPc, 0x22FE40},
      {core::RomAddressKey::kOverworldAnimPaletteExtensionCount, 16},
      {core::RomAddressKey::kOverworldAnimPaletteExtensionAbi, 1}};
  Session()->project_context = *project;
  ASSERT_OK(manager->EnsureGameDataLoaded());
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  palette = manager->GetCurrentEditorSet()->GetEditorAs<PaletteEditor>(
      EditorType::kPalette);
  ASSERT_NE(palette, nullptr);
  workspace = manager->window_manager().GetWindowContent(
      manager->GetCurrentSessionId(), "palette.control_panel");
  ASSERT_NE(workspace, nullptr);
  ASSERT_EQ(Session()->game_data.palette_groups.overworld_main.size(), 22);
  ASSERT_EQ(Session()->game_data.palette_groups.overworld_animated.size(), 30);

  auto& pm = gfx::PaletteManager::Get();
  Frame();
  Frame();
  Click("Overworld Main");
  palette->JumpToPalette("ow_main", 21);
  Frame();
  Click("Palette color 34");
  const auto main_orig = pm.GetColor("ow_main", 21, 34).snes();
  EnterColor("2345");
  ASSERT_EQ(pm.GetColor("ow_main", 21, 34).snes(), 0x2345);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("ow_main", 21, 34).snes(), main_orig);
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("ow_main", 21, 34).snes(), 0x2345);

  Click("Overworld Animated");
  palette->JumpToPalette("ow_animated", 29);
  Frame();
  Click("Palette color 6");
  const auto anim_orig = pm.GetColor("ow_animated", 29, 6).snes();
  EnterColor("4567");
  ASSERT_EQ(pm.GetColor("ow_animated", 29, 6).snes(), 0x4567);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("ow_animated", 29, 6).snes(), anim_orig);
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("ow_animated", 29, 6).snes(), 0x4567);

  auto expected = manager->GetCurrentRom()->vector();
  constexpr uint32_t kMainPc = 0x22F400 + 15 * 70 + 68;
  constexpr uint32_t kAnimPc = 0x22FE40 + 15 * 14 + 12;
  expected[kMainPc] = 0x45;
  expected[kMainPc + 1] = 0x23;
  expected[kAnimPc] = 0x67;
  expected[kAnimPc + 1] = 0x45;
  const auto layout = *Session()->game_data.overworld_palette_layout;
  core::FeatureFlags::get().kSaveAllPalettes = true;
  project->feature_flags = core::FeatureFlags::get();
  Click("Save ROM");
  ASSERT_FALSE(pm.HasUnsavedChanges());

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(path.string()));
  EXPECT_EQ(reopened.vector(), expected);
  gfx::PaletteGroupMap groups;
  ASSERT_OK(gfx::LoadAllPalettes(reopened.vector(), groups, layout));
  ASSERT_EQ(groups.overworld_main.size(), 22);
  ASSERT_EQ(groups.overworld_animated.size(), 30);
  EXPECT_EQ(groups.overworld_main.palette_ref(21)[34].snes(), 0x2345);
  EXPECT_EQ(groups.overworld_animated.palette_ref(29)[6].snes(), 0x4567);
}

TEST_F(PaletteWorkspaceTest, WheelDragCommitsOneUndoAndKeepsLiveColors) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("001F");
  auto& pm = gfx::PaletteManager::Get();
  pm.ClearHistory();
  const auto bytes = manager->GetCurrentRom()->vector();
  const auto start = pm.GetColor("dungeon_main", 0, 3).snes();
  const auto revision = pm.ColorRevision(&Session()->game_data);
  StartWheelDrag();
  ASSERT_TRUE(pm.HasColorEdit());
  // Render the normal picker in those same frames, retaining ImGui's active ID.
  visit_sessions_ = true;
  Frame();
  EXPECT_TRUE(pm.HasColorEdit());
  EXPECT_EQ(pm.GetUndoStackSize(), 0);
  for (float angle : {1.f, 1.5f, 2.f}) {
    MoveOnWheel(angle);
    EXPECT_EQ(pm.GetUndoStackSize(), 0);
    EXPECT_EQ(SwatchColor("Current palette color"),
              ImGui::GetColorU32(gui::ConvertSnesColorToImVec4(
                  pm.GetColor("dungeon_main", 0, 3))));
  }
  const auto end = pm.GetColor("dungeon_main", 0, 3).snes();
  ASSERT_NE(end, start);
  EXPECT_GT(pm.ColorRevision(&Session()->game_data), revision + 1);
  ReleaseWheel();
  EXPECT_FALSE(pm.HasColorEdit());
  EXPECT_EQ(pm.GetUndoStackSize(), 1);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), start);
  EXPECT_EQ(pm.GetUndoStackSize(), 0);
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), end);
  StartWheelDrag();
  MoveOnWheel(4.f);
  ReleaseWheel();
  EXPECT_EQ(pm.GetUndoStackSize(), 2);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), end);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
}

TEST_F(PaletteWorkspaceTest,
       EscapeCancelsHeldDragAndPreservesRedoAndDirtyState) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("001F");
  EnterColor("03E0");
  Click("Undo palette edit");
  auto& pm = gfx::PaletteManager::Get();
  const auto bytes = manager->GetCurrentRom()->vector();
  const auto undo = pm.GetUndoStackSize();
  const auto redo = pm.GetRedoStackSize();
  const auto dirty = pm.GetModifiedColorCount();
  ASSERT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  StartWheelDrag();
  MoveOnWheel(2.f);
  ASSERT_NE(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
  Frame();
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
  MoveOnWheel(4.f);  // Still held: must not start a replacement gesture.
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  EXPECT_FALSE(pm.HasColorEdit());
  ReleaseWheel();
  EXPECT_EQ(pm.GetUndoStackSize(), undo);
  EXPECT_EQ(pm.GetRedoStackSize(), redo);
  EXPECT_EQ(pm.GetModifiedColorCount(), dirty);
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x03E0);
  // Cancellation must not leave the picker disabled on its next use.
  StartWheelDrag();
  MoveOnWheel(4.f);
  ReleaseWheel();
  EXPECT_EQ(pm.GetUndoStackSize(), undo + 2);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
}

TEST_F(PaletteWorkspaceTest,
       UnchangedGesturePreservesRedoAndCancelRestoresClean) {
  auto& pm = gfx::PaletteManager::Get();
  const auto original = pm.GetColor("dungeon_main", 0, 3);
  ASSERT_OK(pm.SetColor("dungeon_main", 0, 3, gfx::SnesColor(0x1234)));
  pm.Undo();
  ASSERT_FALSE(pm.HasUnsavedChanges());
  ASSERT_TRUE(pm.CanRedo());
  ASSERT_OK(pm.BeginColorEdit("dungeon_main", 0, 3));
  ASSERT_OK(pm.SetColor("dungeon_main", 0, 3, gfx::SnesColor(0x03E0)));
  ASSERT_OK(pm.SetColor("dungeon_main", 0, 3, original));
  pm.CommitColorEdit();
  EXPECT_FALSE(pm.HasUnsavedChanges());
  EXPECT_EQ(pm.GetUndoStackSize(), 0);
  EXPECT_EQ(pm.GetRedoStackSize(), 1);
  ASSERT_OK(pm.BeginColorEdit("dungeon_main", 0, 3, 17));
  ASSERT_OK(pm.SetColor("dungeon_main", 0, 3, gfx::SnesColor(0x001F)));
  pm.CommitColorEdit(18);
  pm.CancelColorEdit(18);
  EXPECT_TRUE(pm.HasColorEdit(17));
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  pm.CancelColorEdit(17);
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), original.snes());
  EXPECT_FALSE(pm.HasUnsavedChanges());
  EXPECT_EQ(pm.GetUndoStackSize(), 0);
  EXPECT_EQ(pm.GetRedoStackSize(), 1);
}

TEST_F(PaletteWorkspaceTest, SessionSwitchCommitsOnlyTheOwningGesture) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("001F");
  auto& pm = gfx::PaletteManager::Get();
  pm.ClearHistory();
  StartWheelDrag();
  MoveOnWheel(2.f);
  const auto end = pm.GetColor("dungeon_main", 0, 3).snes();
  Switch(1);
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  EXPECT_FALSE(pm.HasColorEdit());
  EXPECT_FALSE(pm.CanUndo());
  pm.CancelColorEdit();
  Switch(0);
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), end);
  EXPECT_EQ(pm.GetUndoStackSize(), 1);
  ReleaseWheel();
  pm.Undo();
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
}

TEST_F(PaletteWorkspaceTest, SavingDuringGestureCommitsOneStepAndReopensColor) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("001F");
  auto& pm = gfx::PaletteManager::Get();
  pm.ClearHistory();
  StartWheelDrag();
  MoveOnWheel(2.f);
  const auto end = pm.GetColor("dungeon_main", 0, 3).snes();
  ASSERT_TRUE(pm.HasColorEdit());
  core::FeatureFlags::get().kSaveAllPalettes = true;
  manager->GetCurrentProject()->feature_flags = core::FeatureFlags::get();
  const auto destination = root / "gesture-save.sfc";
  ASSERT_OK(manager->SaveRomAs(destination.string()));
  EXPECT_FALSE(pm.HasColorEdit());
  EXPECT_EQ(pm.GetUndoStackSize(), 1);
  EXPECT_FALSE(pm.HasUnsavedChanges());
  ReleaseWheel();
  EXPECT_EQ(pm.GetUndoStackSize(), 1);
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(destination.string()));
  gfx::PaletteGroupMap groups;
  ASSERT_OK(gfx::LoadAllPalettes(reopened.vector(), groups));
  EXPECT_EQ(groups.dungeon_main.palette_ref(0)[3].snes(), end);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  EXPECT_TRUE(pm.HasUnsavedChanges());
}

TEST_F(PaletteWorkspaceTest,
       SaveButtonCommitsAndFreshPaletteLoaderReadsTheEdit) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("1234");
  auto& pm = gfx::PaletteManager::Get();
  ASSERT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x1234);
  auto before = manager->GetCurrentRom()->vector();
  const auto ranges = pm.GetModifiedColorWriteRanges();
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  ASSERT_EQ(ranges->size(), 1);
  ASSERT_EQ((*ranges)[0].second - (*ranges)[0].first, 2);
  before[(*ranges)[0].first] = 0x34;
  before[(*ranges)[0].first + 1] = 0x12;
  core::FeatureFlags::get().kSaveAllPalettes = true;
  manager->GetCurrentProject()->feature_flags = core::FeatureFlags::get();
  const auto save_toast_begin = manager->toast_manager()->pending_count();
  Click("Save ROM");
  for (size_t i = save_toast_begin;
       i < manager->toast_manager()->pending_count(); ++i) {
    const auto* toast = manager->toast_manager()->GetPendingToast(i);
    EXPECT_NE(toast->type, ToastType::kError) << toast->message;
  }
  ASSERT_FALSE(pm.HasUnsavedChanges());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(a.string()));
  EXPECT_EQ(reopened.vector(), before);
  gfx::PaletteGroupMap groups;
  ASSERT_OK(gfx::LoadAllPalettes(reopened.vector(), groups));
  EXPECT_EQ(groups.dungeon_main.palette_ref(0)[3].snes(), 0x1234);
  EXPECT_FALSE(pm.HasUnsavedChanges());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
}

TEST_F(PaletteWorkspaceTest, DiscardConfirmationCancelPreservesPendingEdit) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("1234");
  Click("Palette tools");
  Click("Discard palette changes");
  ASSERT_TRUE(Widget("Cancel discard"));
  Click("Cancel discard");
  EXPECT_EQ(gfx::PaletteManager::Get().GetColor("dungeon_main", 0, 3).snes(),
            0x1234);
  EXPECT_TRUE(palette->CanUndo());
}

TEST_F(PaletteWorkspaceTest, DisabledSavePreservesColorAndDisk) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("1234");
  const auto disk_hash = util::ComputeFileSha1Hex(a.string());
  const auto bytes = manager->GetCurrentRom()->vector();
  Click("Save ROM");
  bool refusal_shown = false;
  for (size_t i = 0; i < manager->toast_manager()->pending_count(); ++i) {
    const auto* toast = manager->toast_manager()->GetPendingToast(i);
    refusal_shown |=
        toast->type == ToastType::kError &&
        toast->message.find("palette saving is disabled") != std::string::npos;
  }
  EXPECT_TRUE(refusal_shown);
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), disk_hash);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
  EXPECT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges());
  EXPECT_TRUE(palette->CanUndo());
}

TEST_F(PaletteWorkspaceTest, FailedFileWriteRestoresBaselineAndAllowsRetry) {
  auto* dungeon_before =
      manager->GetCurrentEditorSet()->GetExistingEditor(EditorType::kDungeon);
  Click("Dungeon Main");
  Click("Palette color 3");
  auto& pm = gfx::PaletteManager::Get();
  const auto original = pm.GetOriginalColor("dungeon_main", 0, 3).snes();
  EnterColor("1234");
  const auto disk_hash = util::ComputeFileSha1Hex(a.string());
  const auto bytes = manager->GetCurrentRom()->vector();
  const auto baseline = *Session()->rom_baseline;
  // Force the new Palette transaction, not Dungeon's existing palette path.
  core::FeatureFlags::get().kSaveAllPalettes = true;
  manager->GetCurrentProject()->feature_flags = core::FeatureFlags::get();
  const auto parent_file = root / "not-a-directory";
  std::ofstream(parent_file) << "PRESERVE";
  const auto status = manager->SaveRomAs((parent_file / "fail.sfc").string());
  EXPECT_NE(
      std::string(status.message()).find("Could not create temp ROM file"),
      std::string::npos)
      << status;
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), disk_hash);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
  ExpectBaseline(baseline);
  EXPECT_TRUE(pm.HasUnsavedChanges());
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x1234);
  EXPECT_EQ(pm.GetOriginalColor("dungeon_main", 0, 3).snes(), original);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), original);
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x1234);
  Click("Save ROM");
  EXPECT_FALSE(pm.HasUnsavedChanges());
  EXPECT_EQ(
      manager->GetCurrentEditorSet()->GetExistingEditor(EditorType::kDungeon),
      dungeon_before);
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(a.string()));
  gfx::PaletteGroupMap groups;
  ASSERT_OK(gfx::LoadAllPalettes(reopened.vector(), groups));
  EXPECT_EQ(groups.dungeon_main.palette_ref(0)[3].snes(), 0x1234);
}

TEST_F(PaletteWorkspaceTest,
       OpenGroupPanelFloatingPinsAndOpensWithoutSwitchingEditor) {
  auto* const editor_before = manager->GetCurrentEditor();
  EXPECT_FALSE(manager->window_manager().IsWindowOpen(0, "palette.ow_main"));
  EXPECT_FALSE(manager->window_manager().IsWindowPinned(0, "palette.ow_main"));

  ASSERT_OK(palette->OpenGroupPanelFloating("ow_main", 2, 3));
  EXPECT_EQ(manager->GetCurrentEditor(), editor_before);
  EXPECT_TRUE(manager->window_manager().IsWindowOpen(0, "palette.ow_main"));
  EXPECT_TRUE(manager->window_manager().IsWindowPinned(0, "palette.ow_main"));
  auto* panel = dynamic_cast<OverworldMainPalettePanel*>(
      manager->window_manager().GetWindowContent(0, "palette.ow_main"));
  ASSERT_NE(panel, nullptr);
  EXPECT_EQ(panel->GetSelectedPaletteIndex(), 2);
  EXPECT_EQ(panel->GetSelectedColorIndex(), 3);

  EXPECT_EQ(palette->OpenGroupPanelFloating("nonexistent_group", 0).code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(EditorManagerRomWritePolicyTest,
     PrivateDraftProjectsDefaultBlockToWarnWhilePreservingReadOnly) {
  ScopedImGuiContext imgui;
  const auto temp_dir = MakeTempFilePath("yaze_private_draft_policy");
  ScopedDirectoryCleanup cleanup{temp_dir};
  std::filesystem::create_directories(temp_dir);

  const auto rom_path = temp_dir / "game.sfc";
  const auto source_yaze = temp_dir / "project.yaze";
  const auto cloned_private = temp_dir / "project.scawful.private.yaze";
  const auto readonly_private = temp_dir / "readonly.private.yaze";
  WriteTestRom(rom_path, "PRIVATE DRAFT");

  project::YazeProject source;
  ASSERT_OK(source.Create("SharedBundle", temp_dir.string()));
  source.filepath = source_yaze.string();
  source.rom_filename = rom_path.string();
  source.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_OK(source.Save());

  // Cloning or saving a kBlock descriptor as *.private.yaze defaults to kWarn.
  ASSERT_OK(source.SaveAs(cloned_private.string()));
  EXPECT_EQ(source.rom_metadata.write_policy, project::RomWritePolicy::kWarn);

  project::YazeProject reopened_private;
  // Simulate an external copy from a kBlock bundle descriptor.
  {
    std::ofstream out(cloned_private, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "[project]\nname=CopiedPrivate\n\n[files]\nrom_filename="
        << rom_path.string() << "\n\n[rom]\nwrite_policy=block\n";
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(reopened_private.Open(cloned_private.string()));
  EXPECT_EQ(reopened_private.rom_metadata.write_policy,
            project::RomWritePolicy::kWarn);

  // Explicit read_only must still be preserved on private drafts.
  {
    std::ofstream out(readonly_private, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "[project]\nname=ReadOnlyPrivate\n\n[files]\nrom_filename="
        << rom_path.string() << "\n\n[rom]\nwrite_policy=read_only\n";
    ASSERT_TRUE(out.good());
  }
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager->OpenRomOrProject(readonly_private.string()));
  EXPECT_EQ(manager->GetProjectRomWritePolicy(),
            project::RomWritePolicy::kReadOnly);
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0x5A));
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);
}

TEST(EditorManagerRomWritePolicyTest,
     GuiSaveRoutesBlockManifestConflictThroughSaveAnywayConfirmation) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_block_manifest_save_anyway");
  ScopedDirectoryCleanup cleanup{temp_dir};
  std::filesystem::create_directories(temp_dir);
  const auto rom_path = temp_dir / "dungeon.sfc";
  WriteDungeonHeaderTestRom(rom_path, /*room_palette=*/0x11,
                            /*entrance_room_id=*/0x0001,
                            /*spawn_room_id=*/0x0002);

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().dungeon.kSaveEntrances = true;

  constexpr int kEntranceId = 3;
  const uint32_t entrance_pc =
      static_cast<uint32_t>(zelda3::kEntranceRoom + kEntranceId * 2);
  const uint32_t entrance_snes = PcToSnes(entrance_pc);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "BlockManifestSaveAnyway";
  project->filepath = (temp_dir / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  project->rom_metadata.expected_hash.clear();
  ASSERT_OK(project->hack_manifest.LoadFromString(absl::StrFormat(
      R"json({
        "manifest_version": 3,
        "protected_regions": {
          "total_hooks": 1,
          "regions": [{
            "start": "0x%06X",
            "end": "0x%06X",
            "size": 2,
            "hook_count": 1,
            "module": "EntranceGuard"
          }]
        }
      })json",
      entrance_snes, entrance_snes + 2)));

  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto* entrance =
      DungeonEditorV2ReloadTestPeer::GetRegularEntrance(dungeon, kEntranceId);
  ASSERT_NE(entrance, nullptr);
  const uint16_t original_room = entrance->room_;
  entrance->room_ = 0x0123;
  entrance->MarkDirty();

  const absl::Status paused = manager->SaveRom();
  EXPECT_EQ(paused.code(), absl::StatusCode::kCancelled) << paused;
  EXPECT_TRUE(
      manager->popup_manager()->IsVisible(PopupID::kWriteConflictWarning));
  ASSERT_FALSE(manager->pending_write_conflicts().empty());
  EXPECT_EQ(manager->pending_write_conflicts()[0].address, entrance_snes);
  EXPECT_EQ(manager->pending_write_conflicts()[0].module, "EntranceGuard");
  EXPECT_EQ(ReadByteAt(rom_path, entrance_pc),
            static_cast<uint8_t>(original_room & 0xFF));
  EXPECT_TRUE(entrance->dirty());

  const auto& history = manager->toast_manager()->GetHistory();
  ASSERT_FALSE(history.empty());
  EXPECT_EQ(history.front().type, ToastType::kWarning);
  EXPECT_NE(
      history.front().message.find(absl::StrFormat("$%06X", entrance_snes)),
      std::string::npos);
  EXPECT_NE(history.front().message.find("EntranceGuard"), std::string::npos);

  // Confirming Save Anyway bypasses the manifest block once and writes disk.
  manager->BypassWriteConflictOnce();
  ASSERT_OK(manager->ResumePendingRomSave());
  EXPECT_TRUE(manager->pending_write_conflicts().empty());
  EXPECT_FALSE(entrance->dirty());
  EXPECT_EQ(ReadByteAt(rom_path, entrance_pc), 0x23);
  EXPECT_EQ(ReadByteAt(rom_path, entrance_pc + 1), 0x01);
}

TEST(GraphicsSaveStoplossTest,
     BatchSaveWritesSavableSheetsAndWarnsWithRefusedSheetReasons) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  constexpr uint16_t kSavableSheet = 0x20;
  constexpr uint16_t kReservedSheet = 0x7B;
  auto fixture = test::BuildOracleGfxSheetTestRom();
  const auto rom_path = MakeTempFilePath("yaze_gfx_partial_batch.sfc");
  ScopedFileCleanup cleanup{rom_path};
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              static_cast<std::streamsize>(fixture.bytes.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveGraphicsSheet = true;

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "GraphicsPartialBatch";
  project->filepath = (rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();
  project->graphics_sheets.reserved_sheets = {kReservedSheet};
  ASSERT_OK(project->hack_manifest.LoadFromString(
      R"json({"manifest_version": 3, "graphics_sheet_regions":
          {"allocation_regions": [{"start": "0x1C8000", "end": "0x1E8000"}]}})json"));

  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager->GetCurrentEditorSet()->GetEditorAs<GraphicsEditor>(
      EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  ASSERT_NE(graphics->project(), nullptr);
  graphics->project()->graphics_sheets.reserved_sheets = {kReservedSheet};
  ASSERT_OK(graphics->project()->hack_manifest.LoadFromString(
      R"json({"manifest_version": 3, "graphics_sheet_regions":
          {"allocation_regions": [{"start": "0x1C8000", "end": "0x1E8000"}]}})json"));

  auto& savable_sheet =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kSavableSheet);
  ScopedGraphicsSheetRestore restore_savable(&savable_sheet);
  const auto savable_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kSavableSheet), /*bpp=*/3),
      /*seed=*/0x4242);
  savable_sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                       gfx::kTilesheetDepth, savable_edited);

  auto& reserved_sheet =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kReservedSheet);
  ScopedGraphicsSheetRestore restore_reserved(&reserved_sheet);
  const auto reserved_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kReservedSheet), /*bpp=*/3),
      /*seed=*/0x7B7B);
  reserved_sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                        gfx::kTilesheetDepth, reserved_edited);

  gfx::Arena::Get().set_gfx_sheets_owner(graphics->game_data());
  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kSavableSheet);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kReservedSheet);

  ASSERT_OK(manager->SaveRom());

  const auto& remaining_modified =
      GraphicsEditorSaveStoplossTestPeer::State(graphics).modified_sheets;
  EXPECT_EQ(remaining_modified.count(kSavableSheet), 0u);
  EXPECT_EQ(remaining_modified.count(kReservedSheet), 1u);

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  auto decoded_savable = zelda3::ReadGfxSheetData(reopened, kSavableSheet,
                                                  test::OracleGfxSheetTables());
  ASSERT_TRUE(decoded_savable.ok()) << decoded_savable.status();
  EXPECT_EQ(*decoded_savable,
            gfx::IndexedToSnesSheet(savable_edited, /*bpp=*/3));

  bool warned_reserved = false;
  for (const auto& entry : manager->toast_manager()->GetHistory()) {
    if (entry.type == ToastType::kWarning &&
        entry.message.find("0x7B") != std::string::npos &&
        entry.message.find("reserved") != std::string::npos) {
      warned_reserved = true;
    }
  }
  EXPECT_TRUE(warned_reserved);
}

TEST(EditorManagerRomWritePolicyTest,
     GuiSaveWithActiveLockLeaseWarnsWithDetailsAndAllowsSaveAnyway) {
#ifdef _WIN32
  // ProjectEditorLock::Acquire is UNIMPLEMENTED on Windows by design.
  GTEST_SKIP() << "editor lock needs macOS or Linux";
#endif
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto temp_dir = MakeTempFilePath("yaze_lock_lease_save_anyway");
  ScopedDirectoryCleanup cleanup{temp_dir};
  std::filesystem::create_directories(temp_dir);
  const auto rom_path = temp_dir / "locked.sfc";
  const auto project_path = temp_dir / "project.yaze";
  const auto lock_path = temp_dir / ".rom-editor.lock";
  const auto lease_path = core::ProjectEditorLock::LeaseSidecarPath(lock_path);
  WriteTestRom(rom_path, "LOCK LEASE TEST");
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "[project]\nname=LockLeaseGuiTest\n\n[files]\nrom_filename="
        << rom_path.string()
        << "\n\n[rom]\nwrite_policy=warn\neditor_lock_file=.rom-editor.lock\n";
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  DisableRomWritesForTest();
  manager->GetCurrentProject()->workspace_settings.backup_on_save = false;
  ASSERT_TRUE(std::filesystem::exists(lock_path));

  {
    std::ofstream lease_out(lease_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(lease_out.is_open());
    lease_out << "{\"token\":\"lease-gui-1\",\"owner\":\"agent-harness\","
                 "\"pid\":4242,\"ttl_seconds\":60,"
                 "\"granted_at\":\"2026-11-27T00:00:00+00:00\","
                 "\"expires_at\":\"2099-01-01T12:34:56+00:00\","
                 "\"expires_epoch_ms\":4102490096000}";
    ASSERT_TRUE(lease_out.good());
  }

  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const absl::Status paused = manager->SaveRom();
  EXPECT_EQ(paused.code(), absl::StatusCode::kCancelled) << paused;
  EXPECT_NE(std::string(paused.message()).find("agent-harness"),
            std::string::npos)
      << paused;
  EXPECT_NE(std::string(paused.message()).find("4242"), std::string::npos)
      << paused;
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);

  const Toast* action_toast = nullptr;
  for (size_t i = 0; i < manager->toast_manager()->pending_count(); ++i) {
    const Toast* candidate = manager->toast_manager()->GetPendingToast(i);
    if (candidate != nullptr && candidate->action_label == "Save Anyway" &&
        candidate->on_action) {
      action_toast = candidate;
    }
  }
  ASSERT_NE(action_toast, nullptr);
  EXPECT_EQ(action_toast->type, ToastType::kWarning);
  EXPECT_NE(action_toast->message.find("agent-harness"), std::string::npos);

  action_toast->on_action();
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0xA5);
  EXPECT_TRUE(core::ProjectEditorLock::ReadActiveLease(lock_path).has_value());
}

TEST(EditorManagerRomWritePolicyTest,
     UnpolledExternalRomWriteBlocksSaveUntilConfirmedForThatDiskRevision) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto temp_dir = MakeTempFilePath("yaze_external_overwrite_guard");
  ScopedDirectoryCleanup cleanup{temp_dir};
  std::filesystem::create_directories(temp_dir);
  const auto rom_path = temp_dir / "external.sfc";
  const auto project_path = temp_dir / "project.yaze";
  WriteTestRom(rom_path, "EXTERNAL GUARD");
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "[project]\nname=ExternalGuardTest\n\n[files]\nrom_filename="
        << rom_path.string() << "\n\n[rom]\nwrite_policy=warn\n";
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  DisableRomWritesForTest();
  manager->GetCurrentProject()->workspace_settings.backup_on_save = false;
  const auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->rom_baseline.has_value());
  ASSERT_FALSE(session->rom_baseline->backing_sha256.empty());

  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));

  // Another writer replaces the file; PollExternalRomChange() never runs, so
  // no watcher flag is set.
  WriteByteAt(rom_path, 0x2000, 0x77);
  ASSERT_FALSE(manager->kept_external_rom_overwrite_prompt_pending());
  ASSERT_FALSE(manager->external_rom_dirty_conflict_pending());
  EXPECT_TRUE(manager->HasExternalRomConflictForDestination(rom_path.string()));

  const absl::Status refused = manager->SaveCurrentSession(false);
  EXPECT_EQ(refused.code(), absl::StatusCode::kFailedPrecondition) << refused;
  EXPECT_EQ(ReadByteAt(rom_path, 0x2000), 0x77);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);

  const absl::Status prompted = manager->SaveRom();
  EXPECT_EQ(prompted.code(), absl::StatusCode::kCancelled) << prompted;
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x2000), 0x77);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);

  // A second external write after the confirmation voids that confirmation.
  manager->ConfirmOverwriteExternalRomSave();
  WriteByteAt(rom_path, 0x3000, 0x66);
  const absl::Status prompted_again = manager->SaveRom();
  EXPECT_EQ(prompted_again.code(), absl::StatusCode::kCancelled)
      << prompted_again;
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x3000), 0x66);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);

  // Confirming the revision now on disk lets exactly one save through.
  manager->ConfirmOverwriteExternalRomSave();
  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0xA5);
  EXPECT_EQ(ReadByteAt(rom_path, 0x2000), 0x00);

  // The approval was single-use: a later external write prompts again.
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1235, 0xB6));
  WriteByteAt(rom_path, 0x4000, 0x55);
  const absl::Status third = manager->SaveRom();
  EXPECT_EQ(third.code(), absl::StatusCode::kCancelled) << third;
  EXPECT_EQ(ReadByteAt(rom_path, 0x4000), 0x55);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1235), 0x00);

  // Policy/writability refusals must precede any overwrite confirmation.
  manager->CancelOverwriteExternalRomSave();
  manager->GetCurrentProject()->rom_metadata.write_policy =
      project::RomWritePolicy::kReadOnly;
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kPermissionDenied);
  EXPECT_FALSE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x4000), 0x55);
}

TEST(EditorManagerRomWritePolicyTest,
     ExternalWriteWhileOverwriteDialogIsOpenInvalidatesConfirmAndReprompts) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto temp_dir = MakeTempFilePath("yaze_external_dialog_race");
  ScopedDirectoryCleanup cleanup{temp_dir};
  std::filesystem::create_directories(temp_dir);
  const auto rom_path = temp_dir / "external.sfc";
  const auto save_as_other_path = temp_dir / "other.sfc";
  const auto project_path = temp_dir / "project.yaze";
  WriteTestRom(rom_path, "DIALOG RACE");
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "[project]\nname=DialogRaceTest\n\n[files]\nrom_filename="
        << rom_path.string() << "\n\n[rom]\nwrite_policy=warn\n";
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  DisableRomWritesForTest();
  manager->GetCurrentProject()->workspace_settings.backup_on_save = false;

  // Revision A is open; local edit dirty in memory.
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));

  // External writer lands revision B -> SaveRom() raises dialog capturing B.
  WriteByteAt(rom_path, 0x2000, 0x77);
  const absl::Status dialog_for_b = manager->SaveRom();
  EXPECT_EQ(dialog_for_b.code(), absl::StatusCode::kCancelled) << dialog_for_b;
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());

  // External writer replaces B -> C while the warning dialog is open (before
  // the user clicks ConfirmOverwriteExternalRomSave).
  WriteByteAt(rom_path, 0x2000, 0x88);
  WriteByteAt(rom_path, 0x3000, 0x66);
  manager->ConfirmOverwriteExternalRomSave();

  // SaveRom() sees disk C != dialog-captured B, refuses overwrite, preserves C,
  // and opens a fresh confirmation prompt for C.
  const absl::Status refused_c = manager->SaveRom();
  EXPECT_EQ(refused_c.code(), absl::StatusCode::kCancelled) << refused_c;
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x2000), 0x88);
  EXPECT_EQ(ReadByteAt(rom_path, 0x3000), 0x66);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);

  // Confirming again now binds to C and allows the save to write cleanly.
  manager->ConfirmOverwriteExternalRomSave();
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0xA5);
  EXPECT_EQ(ReadByteAt(rom_path, 0x2000), 0x00);
  EXPECT_EQ(ReadByteAt(rom_path, 0x3000), 0x00);

  // Save As path bound to dialog capture: external D->E before confirm blocks
  // SaveRomAs(rom_path), while cancel clears state and SaveRomAs(other) keeps
  // E on rom_path untouched.
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1236, 0xC7));
  WriteByteAt(rom_path, 0x2500, 0x44);
  const absl::Status dialog_for_d = manager->SaveRom();
  EXPECT_EQ(dialog_for_d.code(), absl::StatusCode::kCancelled) << dialog_for_d;
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());

  WriteByteAt(rom_path, 0x2500, 0x55);
  manager->ConfirmOverwriteExternalRomSave();
  const absl::Status save_as_refused = manager->SaveRomAs(rom_path.string());
  EXPECT_EQ(save_as_refused.code(), absl::StatusCode::kCancelled)
      << save_as_refused;
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x2500), 0x55);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1236), 0x00);

  // Confirming and then cancelling must clear both pending and approved state.
  manager->ConfirmOverwriteExternalRomSave();
  manager->CancelOverwriteExternalRomSave();
  EXPECT_FALSE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kCancelled);
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());
  manager->CancelOverwriteExternalRomSave();
  EXPECT_FALSE(manager->pending_external_rom_save_overwrite_confirm());

  ASSERT_OK(manager->SaveRomAs(save_as_other_path.string()));
  EXPECT_EQ(ReadByteAt(save_as_other_path, 0x1236), 0xC7);
  EXPECT_EQ(ReadByteAt(rom_path, 0x2500), 0x55);
}

TEST(EditorManagerRomWritePolicyTest,
     Goron0DACopyRoomCartStopSaveReopenBuildAndRun) {
  const char* root_env = std::getenv("YAZE_GORON_SCRATCH_PROJECT");
  if (root_env == nullptr || *root_env == '\0') {
    GTEST_SKIP() << "Set YAZE_GORON_SCRATCH_PROJECT to a scratch "
                    "Oracle-of-Secrets.yazeproj copy";
  }

  namespace fs = std::filesystem;
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  ScopedTextureQueueClear texture_clear;

  const fs::path root(root_env);
  const fs::path descriptor = root / "project.yaze";
  const fs::path rom = root / "rom";
  ASSERT_TRUE(fs::is_regular_file(descriptor)) << descriptor;
  ASSERT_TRUE(fs::is_regular_file(rom)) << rom;

  const auto read_file = [](const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    EXPECT_TRUE(file.is_open()) << path;
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(file), {});
  };
  const auto extract_block_table = [](const std::vector<uint8_t>& bytes) {
    constexpr size_t kBlockTablePc = 0x271DE;
    constexpr size_t kBlockTableLen = 512;
    EXPECT_GT(bytes.size(), kBlockTablePc + kBlockTableLen);
    EXPECT_GT(bytes.size(), static_cast<size_t>(zelda3::kBlocksLength + 2));
    std::vector<uint8_t> table(bytes.begin() + kBlockTablePc,
                               bytes.begin() + kBlockTablePc + kBlockTableLen);
    table.push_back(bytes[zelda3::kBlocksLength]);
    table.push_back(bytes[zelda3::kBlocksLength + 1]);
    return table;
  };
  const auto extract_door_bytes = [](const zelda3::Room& room) {
    std::vector<std::pair<uint8_t, uint8_t>> doors;
    for (const auto& door : room.GetDoors()) {
      doors.emplace_back(door.byte1, door.byte2);
    }
    return doors;
  };

  auto renderer = std::make_unique<gfx::NullRenderer>();
  std::unique_ptr<EditorManager> manager;
  auto open_project = [&]() {
    manager = std::make_unique<EditorManager>();
    InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    ASSERT_OK(manager->OpenRomOrProject(descriptor.string()));
    ASSERT_NE(manager->GetCurrentRom(), nullptr);
    ASSERT_TRUE(fs::equivalent(manager->GetCurrentRom()->filename(), rom));
    ASSERT_NE(manager->GetCurrentProject(), nullptr);
    ASSERT_TRUE(manager->GetCurrentProject()->hack_manifest.loaded());
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
    auto* dungeon = manager->GetCurrentEditorSet()->GetDungeonEditor();
    ASSERT_NE(dungeon, nullptr);
    dungeon->add_room(0xDA);
    auto& room = dungeon->rooms()[0xDA];
    room.EnsureObjectsLoaded();
  };

  ASSERT_NO_FATAL_FAILURE(open_project());
  auto* editor = manager->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(editor, nullptr);
  auto& room = editor->rooms()[0xDA];

  const std::vector<uint8_t> bytes_before = read_file(rom);
  const auto source_sha256 = core::ComputeSourceArtifactFileSha256(rom);
  ASSERT_TRUE(source_sha256.ok()) << source_sha256.status();
  const auto block_table_before = extract_block_table(bytes_before);
  const auto doors_before = extract_door_bytes(room);
  ASSERT_EQ(doors_before.size(), 3u);
  const std::vector<std::pair<uint8_t, uint8_t>> expected_doors = {
      {0x82, 0x38}, {0x80, 0x00}, {0x22, 0x2E}};
  EXPECT_EQ(doors_before, expected_doors);

  const auto exported_before = editor->ExportRoomDocument(0xDA);
  ASSERT_TRUE(exported_before.ok()) << exported_before.status();
  DungeonRoomDocument document = CaptureDungeonRoomDocument(room);
  const size_t initial_object_count = document.contents.objects.size();
  ASSERT_GE(initial_object_count, 90u);

  std::string mode;
  int updated_cart_stops = 0;
  for (auto& object : document.contents.objects) {
    if (object.is_expanded_ && object.expanded_id_ == 1) {
      EXPECT_EQ(object.x_, 52);
      EXPECT_EQ(object.y_, 8);
      object.expanded_flags_ = 3;
      ++updated_cart_stops;
    }
  }
  size_t expected_object_count = initial_object_count;
  if (updated_cart_stops > 0) {
    ASSERT_EQ(updated_cart_stops, 1);
    mode = "mutate-existing";
  } else {
    document.contents.objects.push_back(
        zelda3::RoomObject::MakeExpanded(1, 52, 8, 5, 3));
    expected_object_count = initial_object_count + 1;
    mode = "insert-new";
  }

  const auto json = SerializeDungeonRoomDocument(document);
  ASSERT_TRUE(json.ok()) << json.status();

  // Detached preview must leave both disk ROM and live room model untouched.
  const auto preview =
      editor->PreviewRoomTransfer(0xDA, -1, *json, {kTransferObjects});
  EXPECT_EQ(read_file(rom), bytes_before);
  const auto exported_after_preview = editor->ExportRoomDocument(0xDA);
  ASSERT_TRUE(exported_after_preview.ok()) << exported_after_preview.status();
  EXPECT_EQ(*exported_after_preview, *exported_before);
  ASSERT_TRUE(preview.ok()) << preview.status();
  ASSERT_TRUE(preview->changed());

  // Apply only mutates the live room model; ordinary Save commits to disk.
  ASSERT_OK(editor->ApplyRoomTransfer(*preview));
  EXPECT_TRUE(room.object_stream_dirty());
  EXPECT_EQ(read_file(rom), bytes_before);

  ASSERT_OK(manager->SaveCurrentSession(false));
  EXPECT_FALSE(room.object_stream_dirty());
  const std::vector<uint8_t> saved_bytes = read_file(rom);
  EXPECT_NE(saved_bytes, bytes_before);
  const auto saved_sha256 = core::ComputeSourceArtifactFileSha256(rom);
  ASSERT_TRUE(saved_sha256.ok()) << saved_sha256.status();
  EXPECT_EQ(extract_block_table(saved_bytes), block_table_before);

  // Destroy and reopen on a brand-new EditorManager to verify disk persistence.
  manager.reset();
  gfx::Arena::Get().ClearTextureQueue();
  ASSERT_NO_FATAL_FAILURE(open_project());

  auto* reopened = manager->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(reopened, nullptr);
  auto& fresh = reopened->rooms()[0xDA];
  fresh.EnsureObjectsLoaded();
  EXPECT_EQ(fresh.GetTileObjects().size(), expected_object_count);
  EXPECT_EQ(extract_door_bytes(fresh), doors_before);
  bool found_saved_cart_stop = false;
  for (const auto& obj : fresh.GetTileObjects()) {
    if (obj.is_expanded_ && obj.expanded_id_ == 1 && obj.x_ == 52 &&
        obj.y_ == 8 && obj.size_ == 5 && obj.expanded_flags_ == 3) {
      found_saved_cart_stop = true;
      break;
    }
  }
  EXPECT_TRUE(found_saved_cart_stop);
  const auto idempotent_preview =
      reopened->PreviewRoomTransfer(0xDA, -1, *json, {kTransferObjects});
  ASSERT_TRUE(idempotent_preview.ok()) << idempotent_preview.status();
  EXPECT_FALSE(idempotent_preview->changed());
  EXPECT_EQ(read_file(rom), saved_bytes);

  // BuildCurrentProject must keep the authoring ROM intact and produce a 4 MiB
  // compiled output carrying the edited $0DA CartStop and all 3 doors.
  ASSERT_OK(manager->BuildCurrentProject());
  EXPECT_EQ(read_file(rom), saved_bytes);
  const fs::path compiled_path = root / "source-native/Roms/oos168x.sfc";
  ASSERT_TRUE(fs::is_regular_file(compiled_path)) << compiled_path;
  const std::vector<uint8_t> compiled_bytes = read_file(compiled_path);
  ASSERT_EQ(compiled_bytes.size(), 0x400000U);
  EXPECT_NE(compiled_bytes, saved_bytes);
  const auto compiled_sha256 =
      core::ComputeSourceArtifactFileSha256(compiled_path);
  ASSERT_TRUE(compiled_sha256.ok()) << compiled_sha256.status();

  Rom compiled_rom;
  ASSERT_OK(compiled_rom.LoadFromFile(compiled_path.string()));
  zelda3::Room compiled_room = zelda3::LoadRoomFromRom(&compiled_rom, 0xDA);
  EXPECT_EQ(compiled_room.GetTileObjects().size(), expected_object_count);
  EXPECT_EQ(extract_door_bytes(compiled_room), doors_before);
  bool found_compiled_cart_stop = false;
  for (const auto& obj : compiled_room.GetTileObjects()) {
    if (obj.is_expanded_ && obj.expanded_id_ == 1 && obj.x_ == 52 &&
        obj.y_ == 8 && obj.size_ == 5 && obj.expanded_flags_ == 3) {
      found_compiled_cart_stop = true;
      break;
    }
  }
  EXPECT_TRUE(found_compiled_cart_stop);

  // RunCurrentProject must load every compiled LoROM byte into the emulator
  // while leaving the active editor pointed at the authoring ROM.
  ASSERT_OK(manager->RunCurrentProject());
  auto& memory = manager->emulator().snes().memory();
  for (size_t offset = 0; offset < compiled_bytes.size(); ++offset) {
    const auto bank = static_cast<uint8_t>(offset / 0x8000);
    const auto address = static_cast<uint16_t>(0x8000 | (offset & 0x7fff));
    ASSERT_EQ(memory.cart_read(bank, address), compiled_bytes[offset])
        << "At PC 0x" << std::hex << offset;
  }
  EXPECT_TRUE(fs::equivalent(manager->GetCurrentRom()->filename(), rom));
  EXPECT_EQ(read_file(rom), saved_bytes);

  std::cout << "[GORON_0DA_RECEIPT] mode=" << mode
            << " source_sha256=" << *source_sha256
            << " saved_sha256=" << *saved_sha256
            << " compiled_sha256=" << *compiled_sha256
            << " object_count=" << expected_object_count
            << " door_count=" << doors_before.size()
            << " block_table_unchanged=true"
            << " cart_read_bytes=" << compiled_bytes.size() << "\n";
}

}  // namespace
}  // namespace yaze::editor
