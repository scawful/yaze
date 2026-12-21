#ifndef YAZE_APP_EDITOR_PALETTE_EDITOR_H
#define YAZE_APP_EDITOR_PALETTE_EDITOR_H

#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/editor.h"
#include "app/editor/palette/palette_group_panel.h"

#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_palette.h"
#include "core/palette_catalog.h"
#include "core/palette_preset_library.h"
#include "imgui/imgui.h"
#include "rom/rom.h"

namespace yaze {
namespace editor {

namespace palette_internal {

struct PaletteChange {
  std::string group_name;
  size_t palette_index;
  size_t color_index;
  gfx::SnesColor original_color;
  gfx::SnesColor new_color;
};

class PaletteEditorHistory {
 public:
  void RecordChange(const std::string& group_name, size_t palette_index,
                    size_t color_index, const gfx::SnesColor& original_color,
                    const gfx::SnesColor& new_color) {
    if (recent_changes_.size() >= kMaxHistorySize) {
      recent_changes_.pop_front();
    }

    recent_changes_.push_back(
        {group_name, palette_index, color_index, original_color, new_color});
  }

  gfx::SnesColor RestoreOriginalColor(const std::string& group_name,
                                      size_t palette_index,
                                      size_t color_index) const {
    for (const auto& change : recent_changes_) {
      if (change.group_name == group_name &&
          change.palette_index == palette_index &&
          change.color_index == color_index) {
        return change.original_color;
      }
    }
    return gfx::SnesColor();
  }

  auto size() const { return recent_changes_.size(); }

  gfx::SnesColor& GetModifiedColor(size_t index) {
    return recent_changes_[index].new_color;
  }
  gfx::SnesColor& GetOriginalColor(size_t index) {
    return recent_changes_[index].original_color;
  }

  const std::deque<PaletteChange>& GetRecentChanges() const {
    return recent_changes_;
  }

 private:
  std::deque<PaletteChange> recent_changes_;
  static const size_t kMaxHistorySize = 50;
};
}  // namespace palette_internal

/**
 * @class PaletteEditor
 * @brief Allows the user to view and edit in game palettes.
 */
class PaletteEditor : public Editor {
 public:
  explicit PaletteEditor(Rom* rom = nullptr) : rom_(rom) {
    type_ = EditorType::kPalette;
    custom_palette_.push_back(gfx::SnesColor(0x7FFF));
  }
  ~PaletteEditor() override;

  void SetDependencies(const EditorDependencies& deps) override;
  void Initialize() override;
  absl::Status Load() override;
  absl::Status Update() override;
  absl::Status Cut() override { return absl::OkStatus(); }
  absl::Status Copy() override;
  absl::Status Paste() override;
  absl::Status Undo() override;
  absl::Status Redo() override;
  absl::Status Find() override;
  // Palette history lives in gfx::PaletteManager, not Editor::undo_manager_.
  bool CanUndo() const override;
  bool CanRedo() const override;
  std::string GetUndoDescription() const override;
  std::string GetRedoDescription() const override;
  bool CanCut() const override { return false; }
  bool CanCopy() const override {
    return game_data() != nullptr && !selected_group_.empty();
  }
  bool CanPaste() const override {
    return game_data() != nullptr && !selected_group_.empty();
  }
  bool CanFind() const override { return true; }
  absl::Status Save() override;
  absl::Status BeginSaveTransaction() override;
  void RollbackSaveTransaction() override;
  void CommitSaveTransaction() override;

  void set_rom(Rom* rom) { rom_ = rom; }
  Rom* rom() const { return rom_; }

  // Override to propagate game_data to embedded components
  void SetGameData(zelda3::GameData* game_data) override {
    Editor::SetGameData(game_data);
  }

  /**
   * @brief Jump to a specific palette by group and index
   * @param group_name The palette group name (e.g., "ow_main", "dungeon_main")
   * @param palette_index The palette index within the group
   */
  void JumpToPalette(const std::string& group_name, int palette_index);
  // Reuse the very same palette and color selection without opening a panel.
  PaletteGroupPanel* TabletPanel(const std::string& group) {
    RefreshPanelReferences();
    return GetPanelForGroup(group);
  }
  void SetSelectedGroup(const std::string& group_name) {
    selected_group_ = group_name;
  }

  /**
   * @brief Open and pin a specific palette group panel floating beside the
   * active editor without switching editor tabs.
   */
  absl::Status OpenGroupPanelFloating(const std::string& group_name,
                                      int palette_index, int color_index = -1);

  absl::Status ReloadPaletteCatalog();
  absl::Status SavePaletteCatalog();
  const core::PaletteCatalog* palette_catalog() const {
    return palette_catalog_ ? &*palette_catalog_ : nullptr;
  }
  const absl::Status& palette_catalog_status() const { return catalog_status_; }
  bool IsPaletteCatalogDirty() const { return catalog_dirty_; }

  std::string GetPaletteLabel(const std::string& group_name,
                              int palette_index) const;
  std::string GetSubpaletteLabel(const std::string& group_name,
                                 int palette_index, int row) const;
  bool HasCustomPaletteLabel(const std::string& group_name,
                             int palette_index) const;
  bool HasCustomSubpaletteLabel(const std::string& group_name,
                                int palette_index, int row) const;
  absl::Status SetPaletteLabel(const std::string& group_name, int palette_index,
                               const std::string& label);
  absl::Status SetSubpaletteLabel(const std::string& group_name,
                                  int palette_index, int row,
                                  const std::string& label);

  struct PaletteAuditionState {
    bool active = false;
    std::string preset_id;
    std::string group_name;
    int palette_index = -1;
    std::vector<uint16_t> original_snes_colors;
    std::vector<bool> original_modified_flags;
  };

  absl::Status ReloadPalettePresets();
  const core::PalettePresetLibrary& palette_presets() const {
    return preset_library_;
  }
  const PaletteAuditionState& audition_state() const { return audition_; }
  std::pair<std::string, int> ActivePresetTarget() const;
  absl::Status BeginOrUpdatePresetAudition(
      const core::PalettePresetEntry& preset);
  void EndPresetAudition();
  absl::Status ApplyPresetToActiveRow(const core::PalettePresetEntry& preset);
  absl::Status SaveActiveRowAsPreset(const std::string& name,
                                     const std::string& zone,
                                     const std::string& notes);

 private:
  void DrawControlPanel();
  void DrawPaletteCatalog();
  void DrawPalettePresets();
  void RefreshPaletteCatalogIfChanged();
  void RefreshPalettePresetsIfChanged();
  void DrawQuickAccessPanel();
  void DrawCustomPalettePanel();
  void RefreshPanelReferences();
  void ApplyPanelDependencies();

  // Category and search UI methods
  void DrawCategorizedPaletteList();
  void DrawGroupPalettesOrSearchResults();
  void DrawSearchBar();
  bool PassesSearchFilter(const std::string& group_name) const;
  bool PaletteMatchesFilter(const std::string& group_name, int palette_index,
                            std::string_view query,
                            int* matched_row_out = nullptr) const;
  const core::PaletteCatalog* ActiveLabelCatalog() const;
  PaletteGroupPanel* GetPanelForGroup(const std::string& group_name);
  std::string selected_group_ = "ow_main";

  std::optional<core::PaletteCatalog> palette_catalog_;
  core::PaletteCatalog session_label_catalog_;
  bool catalog_dirty_ = false;
  absl::Status catalog_status_;
  const project::YazeProject* catalog_project_ = nullptr;
  std::string catalog_path_;
  std::string catalog_project_file_;
  size_t catalog_session_id_ = static_cast<size_t>(-1);
  char catalog_query_[256] = {};
  int catalog_world_ = 0;
  int catalog_use_ = 0;
  int control_tab_ = 0;  // 0 = Palettes, 1 = Presets, 2 = Catalog

  // Inline rename state for sidebar palette list & Catalog tab
  std::string list_rename_group_;
  int list_rename_index_ = -1;
  bool focus_list_rename_ = false;
  char list_rename_buf_[256] = {};
  std::string catalog_edit_key_;
  int catalog_edit_row_ = -1;
  bool focus_catalog_edit_ = false;
  char catalog_edit_buf_[256] = {};

  core::PalettePresetLibrary preset_library_;
  absl::Status preset_status_;
  std::string preset_dir_;
  std::string preset_code_root_;
  const project::YazeProject* preset_project_ = nullptr;
  int preset_zone_index_ = 0;
  char preset_query_[256] = {};
  char new_preset_name_[128] = {};
  int new_preset_zone_idx_ = 0;
  char new_preset_custom_zone_[64] = {};
  char new_preset_notes_[256] = {};
  bool live_audition_enabled_ = false;
  std::optional<gfx::SnesColor> current_color_original_;
  std::optional<gfx::SnesColor> custom_edit_original_color_;
  PaletteAuditionState audition_;

  // Legacy methods (for backward compatibility if needed)
  void DrawQuickAccessTab();
  void DrawCustomPalette();
  absl::Status DrawPaletteGroup(int category, bool right_side = false);
  absl::Status EditColorInPalette(gfx::SnesPalette& palette, int index);
  absl::Status ResetColorToOriginal(gfx::SnesPalette& palette, int index,
                                    const gfx::SnesPalette& originalPalette);
  void AddRecentlyUsedColor(const gfx::SnesColor& color);
  absl::Status HandleColorPopup(gfx::SnesPalette& palette, int i, int j, int n);

  absl::Status status_;
  gfx::SnesColor current_color_;

  std::vector<gfx::SnesColor> custom_palette_;
  std::vector<gfx::SnesColor> recently_used_colors_;

  int edit_palette_index_ = -1;

  ImVec4 saved_palette_[256] = {};

  palette_internal::PaletteEditorHistory history_;

  Rom* rom_;

  // Search filter for palette groups
  char search_buffer_[256] = "";
  bool focus_search_ = false;

  // Panel visibility flags (legacy; superseded by WorkspaceWindowManager visibility)
  bool show_control_panel_ = true;
  // Palette panel visibility flags
  bool show_ow_main_panel_ = false;
  bool show_ow_aux_panel_ = false;
  bool show_ow_animated_panel_ = false;
  bool show_dungeon_main_panel_ = false;
  bool show_sprite_panel_ = false;
  bool show_sprites_aux1_panel_ = false;
  bool show_sprites_aux2_panel_ = false;
  bool show_sprites_aux3_panel_ = false;
  bool show_equipment_panel_ = false;
  bool show_hud_panel_ = false;
  bool show_swords_panel_ = false;
  bool show_shields_panel_ = false;
  bool show_grass_panel_ = false;
  bool show_3d_object_panel_ = false;
  bool show_ow_mini_map_panel_ = false;
  bool show_quick_access_ = false;
  bool show_custom_palette_ = false;

  // Palette Panels (formerly Cards)
  // Non-owning references refreshed through WorkspaceWindowManager before use.
  OverworldMainPalettePanel* ow_main_panel_ = nullptr;
  OverworldAuxPalettePanel* ow_aux_panel_ = nullptr;
  OverworldAnimatedPalettePanel* ow_anim_panel_ = nullptr;
  DungeonMainPalettePanel* dungeon_main_panel_ = nullptr;
  SpritePalettePanel* sprite_global_panel_ = nullptr;
  SpritesAux1PalettePanel* sprite_aux1_panel_ = nullptr;
  SpritesAux2PalettePanel* sprite_aux2_panel_ = nullptr;
  SpritesAux3PalettePanel* sprite_aux3_panel_ = nullptr;
  EquipmentPalettePanel* equipment_panel_ = nullptr;
  HudPalettePanel* hud_panel_ = nullptr;
  SwordsPalettePanel* swords_panel_ = nullptr;
  ShieldsPalettePanel* shields_panel_ = nullptr;
  GrassPalettePanel* grass_panel_ = nullptr;
  Object3DPalettePanel* object_3d_panel_ = nullptr;
  OverworldMiniMapPalettePanel* ow_mini_map_panel_ = nullptr;
};

}  // namespace editor
}  // namespace yaze

#endif
