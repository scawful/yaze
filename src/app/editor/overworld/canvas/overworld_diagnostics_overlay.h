#ifndef YAZE_APP_EDITOR_OVERWORLD_CANVAS_OVERWORLD_DIAGNOSTICS_OVERLAY_H_
#define YAZE_APP_EDITOR_OVERWORLD_CANVAS_OVERWORLD_DIAGNOSTICS_OVERLAY_H_

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/gui/canvas/canvas_types.h"
#include "zelda3/overworld/overworld_collision_audit.h"

namespace yaze {

class Rom;

namespace zelda3 {
class Overworld;
class SpriteRequirementsCatalog;
}  // namespace zelda3

namespace editor {

enum class OverworldDiagnosticRule : uint8_t {
  kSeamMismatch = 0,         // SEAM-001
  kCliffTileTypeLeak = 1,    // CLIFF-TT-001
  kGfxIntegrity = 2,         // GFX-INT-001
  kSpriteSheetMismatch = 3,  // SPR-GFX-001
};

enum class OverworldDiagnosticSeverity : uint8_t {
  kWarning = 0,
  kError = 1,
};

enum class OverworldDiagnosticSubQuad : uint8_t {
  kAll = 0,
  kTopLeft = 1,
  kTopRight = 2,
  kBottomLeft = 3,
  kBottomRight = 4,
  kNorthEdge = 5,
  kSouthEdge = 6,
  kWestEdge = 7,
  kEastEdge = 8,
};

struct OverworldDiagnosticFinding {
  OverworldDiagnosticRule rule = OverworldDiagnosticRule::kSeamMismatch;
  OverworldDiagnosticSeverity severity = OverworldDiagnosticSeverity::kError;
  std::string code;
  int map_id = -1;
  int local_tile_x = 0;
  int local_tile_y = 0;
  int world_tile_x = 0;
  int world_tile_y = 0;
  OverworldDiagnosticSubQuad sub_quad = OverworldDiagnosticSubQuad::kAll;
  int quadrant_index = -1;  // 0=TL, 1=TR, 2=BL, 3=BR, -1=edge/tile
  uint16_t tile16_id = 0;
  uint16_t tile8_id = 0;
  uint8_t tile_type = 0;
  int neighbor_map_id = -1;
  int gfx_slot = -1;
  int gfx_sheet = -1;
  int sprite_id = -1;
  int sprite_phase = -1;  // 0=Beginning, 1=Pendants, 2=Crystals
  std::string summary;
  std::string detail;
};

struct OverworldDiagnosticOptions {
  bool check_seams = true;
  bool check_cliff_leaks = true;
  bool check_gfx_integrity = true;
  bool check_sprite_gfx = true;
  const zelda3::SpriteRequirementsCatalog* sprite_requirements = nullptr;
  zelda3::OverworldCollisionRuleSet collision_rules =
      zelda3::OverworldCollisionRuleSet::Default();
};

struct OverworldMapDiagnosticReport {
  int map_id = -1;
  bool valid = false;
  std::vector<OverworldDiagnosticFinding> findings;
  int seam_count = 0;
  int cliff_count = 0;
  int gfx_count = 0;
  int sprite_gfx_count = 0;
  int error_count = 0;
  int warning_count = 0;
};

struct OverworldDiagnosticHighlight {
  int map_id = -1;
  int local_tile_x = 0;
  int local_tile_y = 0;
  int quadrant_index = -1;

  bool valid() const { return map_id >= 0; }
};

const char* OverworldDiagnosticRuleCode(OverworldDiagnosticRule rule);
const char* OverworldDiagnosticRuleLabel(OverworldDiagnosticRule rule);
const char* OverworldDiagnosticSeverityLabel(
    OverworldDiagnosticSeverity severity);
const char* OverworldDiagnosticSubQuadLabel(
    OverworldDiagnosticSubQuad sub_quad);

/// @brief Compute border seam, cliff TileType leak, and GFX integrity checks
/// for a single overworld map (32x32 Tile16 grid).
OverworldMapDiagnosticReport AnalyzeOverworldMapDiagnostics(
    const zelda3::Overworld& overworld, const Rom* rom, int map_id,
    const OverworldDiagnosticOptions& options = {},
    const zelda3::OverworldMapCollisionAudit* precomputed_audit = nullptr);

/**
 * @brief Opt-in live Overworld canvas overlay rendering SEAM-001, CLIFF-TT-001,
 * and GFX-INT-001 findings with zoom-aware translucent markers and tooltips.
 */
class OverworldDiagnosticsOverlay {
 public:
  OverworldDiagnosticsOverlay() = default;

  bool visible() const { return visible_; }
  void set_visible(bool visible) { visible_ = visible; }
  void Toggle() { visible_ = !visible_; }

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

  bool current_map_only() const { return current_map_only_; }
  void set_current_map_only(bool current_map_only) {
    current_map_only_ = current_map_only;
  }

  bool show_hover_tooltip() const { return show_hover_tooltip_; }
  void set_show_hover_tooltip(bool show) { show_hover_tooltip_ = show; }

  float opacity() const { return opacity_; }
  void set_opacity(float opacity) { opacity_ = opacity; }

  const OverworldDiagnosticHighlight& highlighted_target() const {
    return highlighted_target_;
  }
  void set_highlighted_target(const OverworldDiagnosticHighlight& target) {
    highlighted_target_ = target;
  }
  void ClearHighlight() { highlighted_target_ = {}; }

  const OverworldDiagnosticOptions& options() const { return options_; }
  void set_options(const OverworldDiagnosticOptions& options) {
    options_ = options;
    InvalidateAll();
  }

  uint64_t revision() const { return revision_; }

  void InvalidateAll();
  void InvalidateMap(int map_id);
  void InvalidateMapAndNeighbors(int map_id);

  const OverworldMapDiagnosticReport& GetOrComputeReport(
      const zelda3::Overworld& overworld, const Rom* rom, int map_id);

  bool MatchesOverlayFilter(const OverworldDiagnosticFinding& finding) const;

  void Draw(const gui::CanvasRuntime& rt, const OverworldCanvasLayout& layout,
            int current_world, int current_map_id,
            const zelda3::Overworld& overworld, const Rom* rom);

 private:
  bool visible_ = false;  // Opt-in by default so canvas stays clean.
  bool show_seam_rule_ = true;
  bool show_cliff_rule_ = true;
  bool show_gfx_rule_ = true;
  bool show_sprite_gfx_rule_ = true;
  bool errors_only_ = false;
  bool current_map_only_ = false;
  bool show_hover_tooltip_ = true;
  float opacity_ = 0.34f;

  OverworldDiagnosticHighlight highlighted_target_{};
  OverworldDiagnosticOptions options_{};
  uint64_t revision_ = 1;
  std::unordered_map<int, OverworldMapDiagnosticReport> cache_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_CANVAS_OVERWORLD_DIAGNOSTICS_OVERLAY_H_
