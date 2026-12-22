#ifndef YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_WORKBENCH_H
#define YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_WORKBENCH_H

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "app/editor/overworld/entity/entity.h"
#include "app/editor/overworld/entity/entity_overlap.h"
#include "app/editor/overworld/entity/overworld_door_inspector.h"
#include "app/editor/overworld/entity/sprite_placement_flag_cache.h"
#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/overworld/special_entrance_inspector.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_directory.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_preview_export.h"

namespace yaze {

namespace zelda3 {
class Overworld;
class GameEntity;
}  // namespace zelda3

namespace editor {

class EntityMutationService;
class OverworldEditor;

// How the overworld picker draws one sprite id's thumbnail.
//  kVanilla     - vanilla Sprite::Draw path (layout == nullptr).
//  kOverride    - the project's existing OAM layout owns the art.
//  kUnavailable - the Oracle project redraws this id but no preview layout
//                 exists; never show a different vanilla enemy's art.
enum class SpriteThumbSource { kVanilla, kOverride, kUnavailable };

struct SpriteThumbChoice {
  SpriteThumbSource source = SpriteThumbSource::kVanilla;
  const zelda3::SpriteOamLayout* layout = nullptr;
  std::string reason;
};

// Pure (no ImGui/ROM). `oracle_compatible` is YazeProject::IsOracleCompatible().
// `hack_name` must satisfy the registry's Oracle name match (the caller
// normalises it). Uses the overworld table, so $39 (dungeon-only) stays vanilla.
SpriteThumbChoice ChooseSpriteThumbLayout(int sprite_id, bool oracle_compatible,
                                          std::string_view hack_name,
                                          std::optional<uint16_t> map_id = {});

/**
 * @class OverworldEntityWorkbench
 * @brief Authoritative component for entity editing state and UI.
 *
 * This WindowContent manages the active editing context for overworld entities
 * (items, sprites, entrances, exits). It hosts the property popups and
 * tracks the "currently editing" entity state.
 */
class OverworldEntityWorkbench : public WindowContent {
 public:
  OverworldEntityWorkbench() = default;

  // WindowContent interface
  std::string GetId() const override { return "overworld.entity_workbench"; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  std::string GetDisplayName() const override { return "Entity Properties"; }
  std::string GetIcon() const override { return ICON_MD_EDIT; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::EmbeddedTool().WithHost(
        "Overworld canvas entity context menu");
  }
  void Draw(bool* p_open) override;

  // Authoritative Edit State
  void SetActiveEntity(zelda3::GameEntity* entity);

  // UI Flow Triggers
  void OpenEditorFor(zelda3::GameEntity* entity);
  void OpenContextMenuFor(const std::vector<zelda3::GameEntity*>& hits);
  void DrawPopups();

  // Standalone, dockable sprite browser body (Window > Overworld > Sprites).
  // Same model, thumbnails and in-place replace as the workbench section.
  void DrawSpriteBrowser();

  // Pending Insertion State
  void ProcessPendingInsertion(EntityMutationService* mutation_service);

  // Context Menu Content
  // Renders the entity right-click menu. Returns the entity whose property
  // editor should open; the caller opens it after EndPopup so the editor
  // popup ID resolves at the same ID-stack level as its BeginPopupModal.
  zelda3::GameEntity* DrawEntityContextMenu();

 private:
  // Cache key for a SpritePickerModel: rebuilt only when the replaced sprite,
  // its map/phase, or the map roster changes.
  struct PickerSlot {
    const zelda3::Sprite* outgoing = nullptr;
    int map_id = -1;
    int phase = -1;
    uint64_t roster_hash = 0;
  };
  void RefreshSpritePicker(OverworldEditor& editor,
                           const EntityMutationService& mutator, int map_id,
                           const zelda3::Sprite* outgoing,
                           SpritePickerModel& model, SpriteTableState& table,
                           PickerSlot& slot);
  // Non-modal Here/Placeable picker hosted in the workbench panel beside the
  // canvas; replaces the selected sprite in place through ApplySpriteEdit.
  // `standalone` drops the collapsing header and lets the list fill the
  // window; otherwise it is a section that opens only for a selected sprite.
  void DrawSpritePickerPanel(OverworldEditor& editor,
                             zelda3::GameEntity* active_entity,
                             bool standalone = false);

  static constexpr const char* kContextMenuPopupId =
      "##OverworldEntityContextMenu";

  std::vector<EntityChoice> choices_;
  std::optional<EntityChoice> context_choice_;
  std::optional<EntityChoice> editing_choice_;
  const OverworldEditor* choice_editor_ = nullptr;
  const void* choice_rom_ = nullptr;
  std::string choice_project_;
  int choice_phase_ = -1;
  bool ChoiceContextCurrent(const OverworldEditor& editor) const;
  void BindChoiceContext(const OverworldEditor& editor);
  const std::map<int, zelda3::SpriteDirectoryEntry>* EnsureSpriteCatalog();
  const zelda3::SpriteDirectoryEntry* LookupSpriteCatalogEntry(int sprite_id);
  zelda3::GameEntity* editing_entity_ = nullptr;

  std::map<int, zelda3::SpriteDirectoryEntry> sprite_catalog_;
  std::string sprite_catalog_code_root_;
  std::optional<std::filesystem::file_time_type> sprite_catalog_stamp_;
  std::chrono::steady_clock::time_point next_catalog_check_{};

  zelda3::GameEntity* pending_open_editor_entity_ = nullptr;
  ExitEditorPopupState exit_popup_state_;
  SpriteEditorPopupState sprite_popup_state_;
  PickerSlot popup_picker_slot_;
  SpriteTableState panel_table_;
  SpritePickerModel panel_picker_;
  PickerSlot panel_picker_slot_;
  int panel_selected_id_ = -1;

  // Picker thumbnails are CPU-side indexed pixels drawn through the window
  // draw list (the dungeon sprite panel's approach): no texture queue, so a
  // row is never a white square while a texture is pending.
  struct SpriteThumb {
    zelda3::SpritePreviewStatus status = zelda3::SpritePreviewStatus::kEmpty;
    std::string reason;
    int width = 0;
    int height = 0;
    std::vector<uint8_t> indices;
    uint64_t revision = 0;  // Layout sheet revision; 0 = none/missing art.
  };
  bool DrawPickerThumbnail(OverworldEditor& editor, int map_id, int sprite_id,
                           float size);
  std::unordered_map<int, SpriteThumb> thumb_cache_;
  zelda3::SpritePreviewResourceCache sprite_resources_;
  SpriteThumbnailKeys thumb_keys_;
  uint64_t thumb_key_ = 0;
  bool thumb_key_valid_ = false;
  std::optional<zelda3::SpecialEntranceInspection> special_entrances_;
  OverworldDoorInspector door_inspector_;
  const Rom* inspected_rom_ = nullptr;
  const uint8_t* inspected_rom_data_ = nullptr;
  std::string inspected_filename_;
};

/**
 * @class OverworldSpriteBrowser
 * @brief Listed, dockable sprite browser for the overworld (Placeable / Here /
 * Incompatible / Unknown / All with thumbnails). Draws through the workbench
 * so replace, undo and locate stay on one code path.
 */
class OverworldSpriteBrowser : public WindowContent {
 public:
  std::string GetId() const override { return "overworld.sprite_browser"; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  std::string GetDisplayName() const override { return "Sprites"; }
  std::string GetIcon() const override { return ICON_MD_PETS; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  // Modest: it shares the right column with Tile16 and must not widen it.
  // The filter row wraps, so narrow widths stay usable.
  float GetPreferredWidth() const override { return 300.0f; }
  bool HasExactPreferredWidth() const override { return false; }
  void Draw(bool* p_open) override;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_WORKBENCH_H
