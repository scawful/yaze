#ifndef YAZE_APP_EDITOR_OVERWORLD_ENTITY_H
#define YAZE_APP_EDITOR_OVERWORLD_ENTITY_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "app/editor/overworld/entity/sprite_placement_picker.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/canvas/canvas.h"
#include "imgui/imgui.h"
#include "zelda3/common.h"
#include "zelda3/overworld/diggable_tiles.h"
#include "zelda3/overworld/diggable_tiles_patch.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_directory.h"

namespace yaze {
namespace editor {

/**
 * @brief Check if mouse is hovering over an entity
 * @param entity The entity to check
 * @param canvas_p0 Canvas origin point
 * @param scrolling Canvas scroll offset
 * @param scale Canvas scale factor (default 1.0f)
 * @return true if mouse is over the entity bounds
 */
bool IsMouseHoveringOverEntity(const zelda3::GameEntity& entity,
                               ImVec2 canvas_p0, ImVec2 scrolling,
                               float scale = 1.0f);

/**
 * @brief Check if mouse is hovering over an entity (CanvasRuntime version)
 * @param entity The entity to check
 * @param rt The canvas runtime with geometry info
 * @return true if mouse is over the entity bounds
 */
bool IsMouseHoveringOverEntity(const zelda3::GameEntity& entity,
                               const gui::CanvasRuntime& rt);

/**
 * @brief Move entity to grid-aligned position based on mouse
 * @param entity Entity to move
 * @param canvas_p0 Canvas origin point
 * @param scrolling Canvas scroll offset
 * @param free_movement If true, use 8x8 grid; else 16x16
 * @param scale Canvas scale factor (default 1.0f)
 */
void MoveEntityOnGrid(zelda3::GameEntity* entity, ImVec2 canvas_p0,
                      ImVec2 scrolling, bool free_movement = false,
                      float scale = 1.0f);

enum class ExitDoorType {
  kNone = 0,
  kWooden = 1,
  kBombable = 2,
  kSanctuary = 3,
  kPalace = 4,
};

inline ExitDoorType GetExitDoorType(const zelda3::OverworldExit& exit) {
  if (exit.door_type_2_ != 0) {
    return (exit.door_type_2_ == 1) ? ExitDoorType::kSanctuary
                                    : ExitDoorType::kPalace;
  }
  if (exit.door_type_1_ == 1) {
    return ExitDoorType::kWooden;
  }
  if (exit.door_type_1_ != 0) {
    return ExitDoorType::kBombable;
  }
  return ExitDoorType::kNone;
}

inline void SetExitDoorType(zelda3::OverworldExit& exit, ExitDoorType type) {
  switch (type) {
    case ExitDoorType::kWooden:
      exit.door_type_1_ = 1;
      exit.door_type_2_ = 0;
      break;
    case ExitDoorType::kBombable:
      exit.door_type_1_ = 2;
      exit.door_type_2_ = 0;
      break;
    case ExitDoorType::kSanctuary:
      exit.door_type_1_ = 0;
      exit.door_type_2_ = 1;
      break;
    case ExitDoorType::kPalace:
      exit.door_type_1_ = 0;
      exit.door_type_2_ = 2;
      break;
    case ExitDoorType::kNone:
    default:
      exit.door_type_1_ = 0;
      exit.door_type_2_ = 0;
      break;
  }
}

struct ExitEditorPopupState {
  // Normal door: None = 0, Wooden = 1, Bombable = 2
  int door_type = 0;
  // Fancy door: None = 0, Sanctuary = 1, Palace = 2
  int fancy_door_type = 0;

  int door_overlay_style = 0;
  int x_pos = 0;
  int y_pos = 0;
  uint16_t synced_door_type_1 = 0;
  uint16_t synced_door_type_2 = 0;

  // Special overworld exit properties
  int center_y = 0;
  int center_x = 0;
  int unk1 = 0;
  int unk2 = 0;
  int link_posture = 0;
  int sprite_gfx = 0;
  int bg_gfx = 0;
  int palette = 0;
  int spr_pal = 0;
  int top = 0;
  int bottom = 0;
  int left = 0;
  int right = 0;
  int left_edge_of_map = 0;
  bool special_exit = false;
  bool show_properties = false;

  void SyncDoorOverlayFrom(const zelda3::OverworldExit& exit,
                           const zelda3::Overworld* overworld = nullptr) {
    const auto geom = zelda3::DecodeExitDoorOverlay(exit, overworld);
    door_overlay_style = static_cast<int>(geom.style);
    x_pos = geom.local_tile_x;
    y_pos = geom.local_tile_y;
    door_type = exit.door_type_1_;
    fancy_door_type = exit.door_type_2_;
    synced_door_type_1 = exit.door_type_1_;
    synced_door_type_2 = exit.door_type_2_;
  }

  void ResetFrom(const zelda3::OverworldExit& exit,
                 const zelda3::Overworld* overworld = nullptr) {
    SyncDoorOverlayFrom(exit, overworld);
    center_y = 0;
    center_x = 0;
    unk1 = 0;
    unk2 = 0;
    link_posture = 0;
    sprite_gfx = 0;
    bg_gfx = 0;
    palette = 0;
    spr_pal = 0;
    top = 0;
    bottom = 0;
    left = 0;
    right = 0;
    left_edge_of_map = 0;
    special_exit = false;
    show_properties = false;
  }
};

bool DrawOverworldEntrancePopup(zelda3::OverworldEntrance& entrance,
                                bool allow_hole_toggle = true,
                                const char* hole_lock_reason = nullptr);

bool DrawExitEditorPopup(zelda3::OverworldExit& exit,
                         ExitEditorPopupState* state,
                         const zelda3::Overworld* overworld = nullptr);

bool DrawItemEditorPopup(zelda3::OverworldItem& item);

/**
 * @brief Column IDs for the sprite table.
 *
 */
enum SpriteItemColumnID {
  SpriteItemColumnID_ID,
  SpriteItemColumnID_Name,
  SpriteItemColumnID_Description
};

struct SpriteItem {
  int id;
  std::string name;

  static void SortWithSortSpecs(const ImGuiTableSortSpecs* sort_specs,
                                std::vector<SpriteItem>& items) {
    if (!sort_specs || items.size() <= 1) {
      return;
    }
    std::sort(items.begin(), items.end(),
              [sort_specs](const SpriteItem& a, const SpriteItem& b) {
                return CompareWithSortSpecs(sort_specs, a, b);
              });
  }

  static bool CompareWithSortSpecs(const ImGuiTableSortSpecs* sort_specs,
                                   const SpriteItem& a, const SpriteItem& b) {
    for (int n = 0; n < sort_specs->SpecsCount; n++) {
      const ImGuiTableColumnSortSpecs* sort_spec = &sort_specs->Specs[n];
      int delta = 0;
      switch (sort_spec->ColumnUserID) {
        case SpriteItemColumnID_ID:
          delta = (a.id - b.id);
          break;
        case SpriteItemColumnID_Name:
          delta = a.name.compare(b.name);
          break;
      }
      if (delta != 0)
        return (sort_spec->SortDirection == ImGuiSortDirection_Ascending)
                   ? delta < 0
                   : delta > 0;
    }
    return a.id < b.id;  // Fallback
  }
};

/// Which slice of the sprite catalog the picker lists. Placeable is the
/// default; Here is what the current map already holds (with counts).
enum class SpritePickerView : uint8_t {
  kPlaceable,
  kHere,
  kIncompatible,
  kUnknown,
  kAll,
};

struct SpriteTableState {
  ImGuiTextFilter filter;
  std::vector<SpriteItem> items;
  // Optional context model (not owned). Null keeps the plain id/name table.
  const SpritePickerModel* picker = nullptr;
  SpritePickerView view = SpritePickerView::kPlaceable;
  // Jump to an existing occurrence on the map; unset hides the locate action.
  std::function<void(const SpriteHereEntry&)> locate;
  // Draws a real sprite thumbnail of `size` px and returns true, or returns
  // false when no preview art exists (a neutral placeholder is drawn).
  std::function<bool(int id, float size)> draw_thumbnail;
  // Optional project sprite catalog (not owned) for showing subtype names in
  // row tooltips.
  const std::map<int, zelda3::SpriteDirectoryEntry>* sprite_catalog = nullptr;
};

struct SpriteEditorPopupState {
  int selected_id = 0;
  SpriteTableState table;
  std::string placement_warning;
  // Filled by the host for the sprite being replaced (map, phase, outgoing).
  SpritePickerModel picker;
  // Optional project sprite catalog (not owned) for subtype labels/table.
  const std::map<int, zelda3::SpriteDirectoryEntry>* sprite_catalog = nullptr;
};

/// Concise subtype display string from the project sprite catalog (e.g.
/// "$03  Deku King (MM Royal)"), falling back to "Subtype N" when unlisted.
std::string FormatSpriteSubtypeLabel(const zelda3::SpriteDirectoryEntry* entry,
                                     int subtype);
/// Compact multi-line subtype summary for picker hover tooltips.
std::string FormatSpriteSubtypeTooltipSummary(
    const zelda3::SpriteDirectoryEntry* entry, size_t max_shown = 5);

/// Plain-language name for a placement class, used in headers and tests.
const char* SpritePickerViewLabel(SpritePickerView view);

/// True when `id` belongs in `view` for `model` (id order is the caller's).
bool SpritePickerViewIncludes(const SpritePickerModel& model,
                              SpritePickerView view, int id);

struct DiggableTilesEditorPopupState {
  ImGuiTextFilter filter;
  int patch_mode = 0;  // 0=Vanilla, 1=ZS Compatible, 2=Custom
  zelda3::DiggableTilesPatchConfig patch_config;
  std::string export_message;
  int hook_addr = 0;
  int table_addr = 0;
  int freespace_addr = 0;
  bool custom_addrs_initialized = false;
};

/**
 * @brief Build the 256-row sprite picker list from the project-aware label
 * provider (project/registry labels first, then HMagic or vanilla). Entries
 * are indexed by sprite id and carry no leading "XX " id prefix.
 */
std::vector<SpriteItem> BuildSpriteTableItems(
    const zelda3::ResourceLabelProvider& labels);
void DrawSpriteTable(std::function<void(int)> onSpriteSelect, int& selected_id,
                     SpriteTableState* state);
bool DrawSpriteEditorPopup(zelda3::Sprite& sprite,
                           SpriteEditorPopupState* state);

/**
 * @brief Draw popup dialog for editing diggable tiles configuration.
 *
 * Provides UI for:
 * - Viewing/editing which Map16 tiles are diggable
 * - Auto-detecting diggable tiles from tile types
 * - Exporting ASM patch for the digging routine
 *
 * @param diggable_tiles Pointer to the DiggableTiles instance to edit
 * @param tiles16 Vector of Map16 tile definitions
 * @param all_tiles_types Array of tile type bytes for auto-detection
 * @param state Per-instance popup UI state
 * @return true if changes were saved, false otherwise
 */
bool DrawDiggableTilesEditorPopup(
    zelda3::DiggableTiles* diggable_tiles,
    const std::vector<gfx::Tile16>& tiles16,
    const std::array<uint8_t, 0x200>& all_tiles_types,
    DiggableTilesEditorPopupState* state);

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_ENTITY_H
