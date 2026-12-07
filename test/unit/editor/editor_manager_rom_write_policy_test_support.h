#ifndef YAZE_TEST_UNIT_EDITOR_EDITOR_MANAGER_ROM_WRITE_POLICY_TEST_SUPPORT_H_
#define YAZE_TEST_UNIT_EDITOR_EDITOR_MANAGER_ROM_WRITE_POLICY_TEST_SUPPORT_H_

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

namespace rom_write_policy_test_support {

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

inline std::filesystem::path MakeTempFilePath(const std::string& basename) {
  const auto nonce = static_cast<uint64_t>(
      std::chrono::high_resolution_clock::now().time_since_epoch().count());
  return std::filesystem::temp_directory_path() /
         (basename + "_" + std::to_string(nonce));
}

using ::yaze::test::InitializeWithIsolatedSettings;

inline uint8_t ReadByteAt(const std::filesystem::path& path,
                          std::streamoff offset) {
  std::ifstream file(path, std::ios::binary);
  EXPECT_TRUE(file.is_open());
  file.seekg(offset, std::ios::beg);
  char b = 0;
  file.read(&b, 1);
  EXPECT_TRUE(file.good());
  return static_cast<uint8_t>(b);
}

inline void WriteByteAt(const std::filesystem::path& path,
                        std::streamoff offset, uint8_t value) {
  std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
  ASSERT_TRUE(file.is_open());
  file.seekp(offset, std::ios::beg);
  file.put(static_cast<char>(value));
  ASSERT_TRUE(file.good());
}

inline void WriteWordAt(const std::filesystem::path& path,
                        std::streamoff offset, uint16_t value) {
  WriteByteAt(path, offset, static_cast<uint8_t>(value & 0xFF));
  WriteByteAt(path, offset + 1, static_cast<uint8_t>(value >> 8));
}

inline void WriteTestRom(const std::filesystem::path& path,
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

inline void WriteScreenModelTestRom(
    const std::filesystem::path& path,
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

inline void WriteAdmissibleScreenMapTestRom(const std::filesystem::path& path,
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

inline void WriteTooSmallForAssetsTestRom(const std::filesystem::path& path) {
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

inline void PopulateTitleScreenTestGameData(zelda3::GameData* game_data) {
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

inline void WriteDungeonHeaderTestRom(const std::filesystem::path& path,
                                      uint8_t room_palette,
                                      uint16_t entrance_room_id,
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

inline void WriteTestProject(const std::filesystem::path& path,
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

inline void DisableRomWritesForTest() {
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

#endif  // defined(YAZE_WITH_JSON)

// Fills block 0 (16x16) of an indexed sheet with seeded noise in colors 0-7,
// so the sheet no longer compresses into its old slot.
inline std::vector<uint8_t> WithNoisyBlock0(std::vector<uint8_t> pixels,
                                            uint32_t seed) {
  std::mt19937 rng(seed);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      pixels[y * 128 + x] = static_cast<uint8_t>(rng() % 8);
    }
  }
  return pixels;
}

}  // namespace rom_write_policy_test_support
}  // namespace yaze::editor

#endif  // YAZE_TEST_UNIT_EDITOR_EDITOR_MANAGER_ROM_WRITE_POLICY_TEST_SUPPORT_H_
