#ifndef YAZE_APP_EDITOR_OVERWORLD_PANELS_TILE16_INVENTORY_PANEL_H_
#define YAZE_APP_EDITOR_OVERWORLD_PANELS_TILE16_INVENTORY_PANEL_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"
#include "zelda3/overworld/tile16_inventory.h"

namespace yaze::editor {

class OverworldEditor;

/**
 * @class Tile16InventoryPanel
 * @brief Live Tile16 frequency inspector, category/catalog filter, $64/$65
 * hazard & ASM-pin auditor, and undoable safe Swap / Replace / Relocate tool.
 */
class Tile16InventoryPanel : public EditorPanel {
 public:
  Tile16InventoryPanel() = default;

  std::string GetId() const override { return "overworld.tile16_inventory"; }
  std::string GetDisplayName() const override { return "Tile16 Inventory"; }
  std::string GetIcon() const override { return ICON_MD_INVENTORY_2; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::EmbeddedTool().WithHost(
        "Overworld toolbar & Tile16 selector");
  }
  int GetPriority() const override { return 24; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  float GetPreferredWidth() const override { return 540.0f; }

  void Draw(bool* p_open) override;

  bool show_details() const { return show_details_; }
  bool show_more_filters() const { return show_more_filters_; }
  bool swap_section_open() const { return swap_section_open_; }
  int swap_tile_a() const { return swap_tile_a_; }
  int swap_tile_b() const { return swap_tile_b_; }

 private:
  void RebuildInventory(OverworldEditor* editor);
  void RebuildFilteredOrder();
  void DrawHeaderSummary(OverworldEditor* editor);
  void DrawFilterControls(OverworldEditor* editor);
  void DrawInventoryTable(OverworldEditor* editor);
  void DrawSwapTool(OverworldEditor* editor);
  void DrawDuplicatesSection(OverworldEditor* editor);
  void DrawMaterialLabelEditor(OverworldEditor* editor);
  int CountActiveAdvancedFilters() const;

  // Cached report & invalidation key
  std::optional<zelda3::Tile16InventoryReport> report_;
  std::string report_error_;
  std::vector<int> filtered_indices_;
  uint64_t cached_usage_gen_ = 0;
  int cached_world_ = -1;
  int cached_map_ = -1;
  bool cached_oost_w1_ = false;
  bool cached_oost_w2_ = false;
  bool cached_catalog_loaded_ = false;
  bool cached_terrain_loaded_ = false;
  bool inventory_dirty_ = true;
  bool filter_dirty_ = true;

  // Query state
  zelda3::Tile16InventoryQuery query_;
  char search_buf_[96] = {};
  char catalog_path_buf_[256] = {};
  std::string catalog_status_;

  // Progressive disclosure toggles
  bool show_details_ = false;
  bool show_more_filters_ = false;
  bool swap_section_open_ = false;
  bool swap_section_open_requested_ = false;
  bool duplicates_section_open_ = false;
  bool label_section_open_ = false;

  // Material label edit buffers (selected Tile16)
  int label_edit_tile_ = -1;
  char label_name_buf_[128] = {};
  char label_category_buf_[64] = {};
  char label_tags_buf_[160] = {};
  char label_entry_id_buf_[96] = {};
  int label_review_idx_ = 0;  // 0=suggested, 1=reviewed
  std::string label_feedback_;
  bool label_feedback_is_error_ = false;

  // Swap / Replace / Relocate state
  int swap_tile_a_ = 0;
  int swap_tile_b_ = 1;
  int swap_mode_idx_ = 0;   // 0=SwapBoth, 1=SwapDefs, 2=Remap, 3=Relocate
  int swap_scope_idx_ = 1;  // 0=SingleMap, 1=CurrentWorld, 2=AllWorlds
  bool clear_source_on_relocate_ = false;
  bool override_safety_guard_ = false;
  std::string swap_feedback_;
  bool swap_feedback_is_error_ = false;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_PANELS_TILE16_INVENTORY_PANEL_H_
