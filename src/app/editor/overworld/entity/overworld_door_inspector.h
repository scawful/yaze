#ifndef YAZE_APP_EDITOR_OVERWORLD_ENTITY_OVERWORLD_DOOR_INSPECTOR_H
#define YAZE_APP_EDITOR_OVERWORLD_ENTITY_OVERWORLD_DOOR_INSPECTOR_H

#include <cstdint>
#include <optional>
#include <string>
#include "zelda3/overworld/overworld_exit.h"

#include "absl/status/status.h"
#include "zelda3/overworld/overworld_door_catalog.h"

namespace yaze {
class Rom;
namespace editor {

class OverworldEditor;

/**
 * @brief Interactive viewer/editor for overworld door trigger tiles and
 * Map32UpdateTiles door-opening animation sequences, hosted inside
 * OverworldEntityWorkbench.
 */
class OverworldDoorInspector {
 public:
  void Draw(OverworldEditor& editor);
  void DrawDoorComparison(OverworldEditor& editor,
                          const zelda3::ExitDoorOverlayGeometry& door);

 private:
  void SyncRomState(OverworldEditor& editor);
  void RefreshTriggerScan(OverworldEditor& editor);
  void DrawTriggerScannerTab(OverworldEditor& editor);
  void DrawAnimationEditorTab(OverworldEditor& editor);
  void DrawValidDoorTypesTab(OverworldEditor& editor);
  uint8_t DrawTile16GridPreview(
      OverworldEditor& editor, const uint16_t* tile16_ids, int count,
      bool is_2x1, const zelda3::ExitDoorOverlayGeometry* door = nullptr);

  const Rom* inspected_rom_ = nullptr;
  const uint8_t* inspected_rom_data_ = nullptr;
  std::string inspected_filename_;

  std::optional<zelda3::OverworldDoorCatalog> catalog_;
  absl::Status catalog_status_;

  int last_scanned_map_id_ = -1;
  bool placed_triggers_only_ = false;
  std::optional<zelda3::AreaDoorTriggerScan> trigger_scan_;

  int selected_sequence_index_ = 0;
  int selected_frame_index_ = 0;
  bool animation_playing_ = false;
  float animation_timer_sec_ = 0.0f;
  float animation_interval_sec_ = 0.35f;

  // Working copy staged while editing catalog tables before Undoable commit.
  std::optional<zelda3::OverworldDoorCatalog> edit_snapshot_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_ENTITY_OVERWORLD_DOOR_INSPECTOR_H
