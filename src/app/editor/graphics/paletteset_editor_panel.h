#ifndef YAZE_APP_EDITOR_GRAPHICS_PALETTESET_EDITOR_PANEL_H_
#define YAZE_APP_EDITOR_GRAPHICS_PALETTESET_EDITOR_PANEL_H_

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/core/undo_manager.h"
#include "app/gfx/types/snes_palette.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"

namespace yaze {
namespace editor {

/**
 * @class PalettesetEditorPanel
 * @brief Dedicated panel for editing Dungeon and Overworld palette sets.
 *
 * - Dungeon tab (0x00–0x28): resolves paletteset_ids[n][0] through the
 *   two-level kDungeonPalettePointerTable (0xDEC4B) -> word / 180 ->
 *   dungeon_main palette, alongside Sprite Aux 1–3.
 * - Overworld tab (0x00–0x1E legacy + 0x1F–0x7F extended): edits [Aux1, Aux2,
 *   Animated] selectors via OverworldPaletteLayout::ResolvePaletteSetAddress,
 *   supports live BGR555 color editing, shows blast-radius across PaletteSets,
 *   and provides 1-click cloning of Aux palettes into free extended slots.
 */
class PalettesetEditorPanel {
 public:
  enum class Mode { kDungeon = 0, kOverworld = 1 };

  absl::Status Update();

  void SetRom(Rom* rom) { rom_ = rom; }
  Rom* rom() const { return rom_; }
  void SetGameData(zelda3::GameData* data) { game_data_ = data; }
  zelda3::GameData* game_data() const { return game_data_; }
  void SetUndoManager(UndoManager* undo_manager) {
    undo_manager_ = undo_manager;
  }
  void SetOnPaletteChanged(std::function<void()> callback) {
    on_palette_changed_ = std::move(callback);
  }

  uint8_t selected_paletteset() const { return selected_paletteset_; }
  void set_selected_paletteset(uint8_t index) {
    selected_paletteset_ = index < 72 ? index : 71;
  }
  uint8_t selected_overworld_paletteset() const {
    return selected_ow_paletteset_;
  }
  void SelectOverworldPaletteSet(uint8_t index) {
    selected_ow_paletteset_ = index;
    requested_mode_ = Mode::kOverworld;
  }
  void SelectDungeonPaletteSet(uint8_t index) {
    set_selected_paletteset(index);
    requested_mode_ = Mode::kDungeon;
  }
  Mode mode() const { return mode_; }

  // Domain helpers (testable without an ImGui context).
  static absl::StatusOr<int> ResolveDungeonMainPaletteIndex(
      const Rom& rom, const zelda3::GameData& data, uint8_t paletteset_id);
  static uint32_t LegacyOverworldPaletteSetTablePc(
      const zelda3::GameData& data);
  static absl::StatusOr<std::array<uint8_t, 4>> ReadOverworldPaletteSet(
      const Rom& rom, const zelda3::GameData& data, int set_index);

  absl::Status WriteDungeonPalettesetByte(uint8_t paletteset_id, int slot,
                                          uint8_t value);
  absl::Status WriteOverworldPaletteSetByte(int set_index, int slot,
                                            uint8_t value);
  absl::Status SetOverworldPaletteColor(const std::string& group_name,
                                        int palette_idx, int color_idx,
                                        const gfx::SnesColor& new_color);
  std::vector<int> FindOverworldPaletteSetsUsingAux(int aux_index) const;
  std::optional<int> FindFreeOverworldAuxSlot(int exclude_slot = -1) const;
  absl::StatusOr<int> CloneOverworldAuxToFreeSlot(int set_index,
                                                  int aux_slot_0_or_1);

 private:
  void DrawDungeonTab();
  void DrawPalettesetList();
  void DrawPalettesetEditor();

  void DrawOverworldTab();
  void DrawOverworldPalettesetList(int set_count);
  void DrawOverworldPalettesetEditor(int set_count);

  void DrawPalettePreview(gfx::SnesPalette& palette, const char* label);
  void DrawEditableOverworldPaletteGrid(gfx::SnesPalette& palette,
                                        const std::string& group_name,
                                        int palette_idx);
  void DrawPaletteGrid(gfx::SnesPalette& palette, bool editable = false,
                       const std::string& group_name = "",
                       int palette_idx = -1);

  void NotifyPaletteChanged(const std::string& group_name, int palette_idx);

  Mode mode_ = Mode::kDungeon;
  std::optional<Mode> requested_mode_;
  uint8_t selected_paletteset_ = 0;
  uint8_t selected_ow_paletteset_ = 0;
  bool show_all_colors_ = false;
  std::string status_banner_;
  bool status_is_error_ = false;

  Rom* rom_ = nullptr;
  zelda3::GameData* game_data_ = nullptr;
  UndoManager* undo_manager_ = nullptr;
  std::function<void()> on_palette_changed_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_GRAPHICS_PALETTESET_EDITOR_PANEL_H_
