#ifndef YAZE_APP_EDITOR_OVERWORLD_PANELS_OVERWORLD_DIAGNOSTICS_PANEL_H_
#define YAZE_APP_EDITOR_OVERWORLD_PANELS_OVERWORLD_DIAGNOSTICS_PANEL_H_

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "app/editor/overworld/canvas/overworld_diagnostics_overlay.h"
#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze::editor {

class OverworldEditor;

enum class OverworldDiagnosticsScope : uint8_t {
  kCurrentMap = 0,
  kCurrentWorld = 1,
  kAllMaps = 2,
};

enum class OverworldDiagnosticsGrouping : uint8_t {
  kByRule = 0,
  kByMap = 1,
};

/**
 * @class OverworldDiagnosticsPanel
 * @brief Collapsible inspector for SEAM-001, CLIFF-TT-001, and GFX-INT-001
 * diagnostics with filtering, grouping, and 1-click canvas jump & center.
 *
 * Self-registers via REGISTER_PANEL macro.
 */
class OverworldDiagnosticsPanel : public EditorPanel {
 public:
  OverworldDiagnosticsPanel() = default;

  std::string GetId() const override;
  std::string GetWorkflowGroup() const override {
    return "Workspace & Analysis";
  }
  std::string GetDisplayName() const override {
    return "Overworld Diagnostics";
  }
  std::string GetIcon() const override { return ICON_MD_TROUBLESHOOT; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  float GetPreferredWidth() const override { return 390.0f; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::Diagnostic().WithHost(
        "Overworld toolbar & Windows menu");
  }

  void Draw(bool* p_open) override;
  void DrawForEditor(OverworldEditor* editor, bool* p_open = nullptr);

  // Query & filter helpers (exposed cleanly for unit verification)
  OverworldDiagnosticsScope scope() const { return scope_; }
  void set_scope(OverworldDiagnosticsScope scope) { scope_ = scope; }

  OverworldDiagnosticsGrouping grouping() const { return grouping_; }
  void set_grouping(OverworldDiagnosticsGrouping grouping) {
    grouping_ = grouping;
  }

  bool show_seam_rule() const { return show_seam_rule_; }
  void set_show_seam_rule(bool show) { show_seam_rule_ = show; }

  bool show_cliff_rule() const { return show_cliff_rule_; }
  void set_show_cliff_rule(bool show) { show_cliff_rule_ = show; }

  bool show_gfx_rule() const { return show_gfx_rule_; }
  void set_show_gfx_rule(bool show) { show_gfx_rule_ = show; }

  bool show_sprite_gfx_rule() const { return show_sprite_gfx_rule_; }
  void set_show_sprite_gfx_rule(bool show) { show_sprite_gfx_rule_ = show; }

  bool errors_only() const { return errors_only_; }
  void set_errors_only(bool errors_only) { errors_only_ = errors_only; }

  std::string search_text() const { return std::string(search_buf_.data()); }
  void set_search_text(const std::string& text);

  bool MatchesFilter(const OverworldDiagnosticFinding& finding) const;
  std::vector<OverworldDiagnosticFinding> CollectFilteredFindings(
      OverworldEditor* editor) const;

  void JumpToFinding(OverworldEditor* editor,
                     const OverworldDiagnosticFinding& finding) const;

 private:
  OverworldDiagnosticsScope scope_ = OverworldDiagnosticsScope::kCurrentMap;
  OverworldDiagnosticsGrouping grouping_ =
      OverworldDiagnosticsGrouping::kByRule;
  bool show_seam_rule_ = true;
  bool show_cliff_rule_ = true;
  bool show_gfx_rule_ = true;
  bool show_sprite_gfx_rule_ = true;
  bool errors_only_ = false;
  std::array<char, 128> search_buf_{};
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_PANELS_OVERWORLD_DIAGNOSTICS_PANEL_H_
