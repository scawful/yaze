#ifndef YAZE_APP_EDITOR_GRAPHICS_PALETTE_CONTROLS_PANEL_H
#define YAZE_APP_EDITOR_GRAPHICS_PALETTE_CONTROLS_PANEL_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze {
namespace core {
class PaletteCatalog;
}
namespace editor {

// Shared by the pixel strip, the Palette Controls panel and the Sheet
// Browser. kCurrentSheet previews one sheet; kAllSheets sets the browser
// palette on every sheet.
enum class GraphicsPaletteSelectorLayout { kStacked, kInline };
enum class GraphicsPaletteSelectorScope {
  kCurrentSheet,
  kAllSheets,
  kSelectedSheets,
};
void DrawGraphicsPreviewPaletteSelector(
    GraphicsEditorState& state,
    GraphicsPaletteSelectorLayout layout =
        GraphicsPaletteSelectorLayout::kStacked,
    GraphicsPaletteSelectorScope scope =
        GraphicsPaletteSelectorScope::kCurrentSheet);
void DrawGraphicsPreviewPaletteSelector(GraphicsEditorState& state,
                                        GraphicsPaletteSelectorLayout layout,
                                        GraphicsPaletteSelectorScope scope,
                                        const core::PaletteCatalog* catalog);

/**
 * @brief Panel for managing palettes applied to graphics sheets
 *
 * Provides palette group selection, quick presets, and
 * apply-to-sheet functionality.
 */
class PaletteControlsPanel : public WindowContent {
 public:
  explicit PaletteControlsPanel(GraphicsEditorState* state) : state_(state) {}

  // ==========================================================================
  // WindowContent Identity
  // ==========================================================================

  std::string GetId() const override { return "graphics.palette_controls"; }
  std::string GetDisplayName() const override { return "Palette Controls"; }
  std::string GetIcon() const override { return ICON_MD_PALETTE; }
  std::string GetEditorCategory() const override { return "Graphics"; }
  int GetPriority() const override { return 30; }

  // ==========================================================================
  // WindowContent Lifecycle
  // ==========================================================================

  /**
   * @brief Draw the palette controls UI (WindowContent interface)
   */
  void Draw(bool* p_open) override;

  /**
   * @brief Legacy Update method for backward compatibility
   * @return Status of the render operation
   */
  absl::Status Update();

  void SetPaletteCatalog(const core::PaletteCatalog* catalog) {
    catalog_ = catalog;
  }
  void SetPaletteCatalogGetter(
      std::function<const core::PaletteCatalog*()> getter) {
    catalog_getter_ = std::move(getter);
  }

  static std::string FormatPaletteSwatchTooltip(int row_index,
                                                std::string_view row_label,
                                                size_t slot,
                                                uint16_t snes_color);
  static const char* RowStepDisabledReason(int row_index, int row_count,
                                           int delta);

 private:
  const core::PaletteCatalog* EffectiveCatalog() const {
    return catalog_getter_ ? catalog_getter_() : catalog_;
  }
  /**
   * @brief Draw quick preset buttons
   */
  void DrawPresets();

  /**
   * @brief Draw palette group selection
   */
  void DrawPaletteGroupSelector();

  /**
   * @brief Draw the current palette display
   */
  void DrawPaletteDisplay();

  /**
   * @brief Draw apply buttons
   */
  void DrawApplyButtons();

  GraphicsEditorState* state_;
  const core::PaletteCatalog* catalog_ = nullptr;
  std::function<const core::PaletteCatalog*()> catalog_getter_;
  GraphicsPaletteSelectorScope rail_scope_ =
      GraphicsPaletteSelectorScope::kCurrentSheet;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_GRAPHICS_PALETTE_CONTROLS_PANEL_H
