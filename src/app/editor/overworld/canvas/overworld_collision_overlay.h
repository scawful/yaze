#ifndef YAZE_APP_EDITOR_OVERWORLD_CANVAS_OVERWORLD_COLLISION_OVERLAY_H_
#define YAZE_APP_EDITOR_OVERWORLD_CANVAS_OVERWORLD_COLLISION_OVERLAY_H_
#include "zelda3/overworld/oracle_contact.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>

#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/gui/canvas/canvas_types.h"
#include "zelda3/overworld/overworld_collision_audit.h"

namespace yaze {
class Rom;
namespace project {
struct YazeProject;
}  // namespace project
namespace zelda3 {
class Overworld;
}  // namespace zelda3

namespace editor {

// Toggleable Overworld canvas overlay that renders 4-quadrant collision
// categories, $22 stair highlights, OOSOW192 record413 semantic override
// badges, 4-edge neighbor seam mismatch bars, and entrance/exit landing pins.
class OverworldCollisionOverlay {
 public:
  OverworldCollisionOverlay() = default;
  zelda3::OracleContactFocus& contact() { return contact_; }

  void Draw(const gui::CanvasRuntime& rt, const OverworldCanvasLayout& layout,
            int current_world, int current_map_id,
            const zelda3::Overworld& overworld, const Rom* rom);

  // Returns the cached collision audit for `map_id`, computing it on demand.
  const zelda3::OverworldMapCollisionAudit& GetOrComputeAudit(
      const zelda3::Overworld& overworld, const Rom* rom, int map_id);

  void InvalidateCache() { audit_cache_.clear(); }
  void SyncGeneration(uint64_t generation) {
    if (generation != generation_)
      InvalidateCache();
    generation_ = generation;
  }
  void InvalidateMap(int map_id) { audit_cache_.erase(map_id); }

  bool visible() const { return visible_; }
  void set_visible(bool visible) { visible_ = visible; }
  void ToggleVisible() { visible_ = !visible_; }

  bool show_heatmap() const { return show_heatmap_; }
  void set_show_heatmap(bool v) { show_heatmap_ = v; }

  bool show_stairs_highlight() const { return show_stairs_highlight_; }
  void set_show_stairs_highlight(bool v) { show_stairs_highlight_ = v; }

  bool show_record413_markers() const { return show_record413_markers_; }
  void set_show_record413_markers(bool v) { show_record413_markers_ = v; }

  bool show_seam_mismatches() const { return show_seam_mismatches_; }
  void set_show_seam_mismatches(bool v) { show_seam_mismatches_ = v; }

  bool show_endpoint_pins() const { return show_endpoint_pins_; }
  void set_show_endpoint_pins(bool v) { show_endpoint_pins_ = v; }

  bool show_hover_tooltip() const { return show_hover_tooltip_; }
  void set_show_hover_tooltip(bool v) { show_hover_tooltip_ = v; }

  bool current_map_only() const { return current_map_only_; }
  void set_current_map_only(bool v) { current_map_only_ = v; }

  float opacity() const { return opacity_; }
  void set_opacity(float v) { opacity_ = v; }

  const zelda3::OverworldCollisionRuleSet& rules() const { return rules_; }
  zelda3::OverworldCollisionRuleSet& mutable_rules() { return rules_; }
  void SyncRulesWithProject(const project::YazeProject* project);
  const std::string& rules_path() const { return rules_path_; }
  void set_rules_path(std::string path) { rules_path_ = std::move(path); }

 private:
  void DrawMapAudit(ImDrawList* draw_list, ImVec2 map_screen_origin,
                    float scale,
                    const zelda3::OverworldMapCollisionAudit& audit) const;

  bool visible_ = false;
  bool show_heatmap_ = true;
  bool show_stairs_highlight_ = true;
  bool show_record413_markers_ = true;
  bool show_seam_mismatches_ = true;
  bool show_endpoint_pins_ = true;
  bool show_hover_tooltip_ = false;
  bool current_map_only_ = true;
  float opacity_ = 0.36f;

  zelda3::OverworldCollisionRuleSet rules_ =
      zelda3::OverworldCollisionRuleSet::Default();
  std::string bound_project_rules_path_;
  std::string bound_project_file_;
  uint64_t generation_ = 0;
  const project::YazeProject* bound_project_ = nullptr;
  zelda3::OracleContactFocus contact_;
  std::string rules_path_;
  std::unordered_map<int, zelda3::OverworldMapCollisionAudit> audit_cache_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_CANVAS_OVERWORLD_COLLISION_OVERLAY_H_
