#ifndef YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_WORKBENCH_H
#define YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_WORKBENCH_H

#include <functional>
#include <optional>
#include <string>

#include "app/editor/overworld/entity/entity.h"
#include "app/editor/overworld/entity/overworld_door_inspector.h"
#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/overworld/special_entrance_inspector.h"
#include "zelda3/sprite/sprite.h"

namespace yaze {

namespace zelda3 {
class Overworld;
class GameEntity;
}  // namespace zelda3

namespace editor {

class EntityMutationService;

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
  void OpenContextMenuFor(zelda3::GameEntity* entity);
  void DrawPopups();

  // Pending Insertion State
  void ProcessPendingInsertion(EntityMutationService* mutation_service);

  // Context Menu Content
  // Renders the entity right-click menu. Returns the entity whose property
  // editor should open; the caller opens it after EndPopup so the editor
  // popup ID resolves at the same ID-stack level as its BeginPopupModal.
  zelda3::GameEntity* DrawEntityContextMenu();

 private:
  static constexpr const char* kContextMenuPopupId =
      "##OverworldEntityContextMenu";

  zelda3::GameEntity* editing_entity_ = nullptr;
  zelda3::GameEntity* pending_open_editor_entity_ = nullptr;
  ExitEditorPopupState exit_popup_state_;
  SpriteEditorPopupState sprite_popup_state_;
  std::optional<zelda3::SpecialEntranceInspection> special_entrances_;
  OverworldDoorInspector door_inspector_;
  const Rom* inspected_rom_ = nullptr;
  const uint8_t* inspected_rom_data_ = nullptr;
  std::string inspected_filename_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_WORKBENCH_H
