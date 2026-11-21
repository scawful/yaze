#ifndef YAZE_APP_EDITOR_OVERWORLD_CANVAS_OVERWORLD_SPLIT_VIEW_H_
#define YAZE_APP_EDITOR_OVERWORLD_CANVAS_OVERWORLD_SPLIT_VIEW_H_

#include <array>
#include <optional>

#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "zelda3/common.h"

namespace yaze::editor {

enum class OverworldSplitPane : int {
  kLeft = 0,
  kRight = 1,
};

struct OverworldSplitPaneState {
  int world = 0;
  int map_id = 0;
  float zoom = 1.0f;
};

inline constexpr float kMinSplitViewRatio = 0.20f;
inline constexpr float kMaxSplitViewRatio = 0.80f;
inline constexpr float kDefaultSplitViewRatio = 0.50f;

/// State and routing model for Split View (two resizable side-by-side overworld
/// panes with independent worlds, map selections, pan/zoom, presets, and
/// optional zoom linking).
class OverworldSplitViewState {
 public:
  OverworldSplitViewState();

  OverworldSplitPane active_pane() const { return active_pane_; }
  void SetActivePane(OverworldSplitPane pane) { active_pane_ = pane; }

  const OverworldSplitPaneState& pane(OverworldSplitPane p) const {
    return panes_[PaneIndex(p)];
  }
  OverworldSplitPaneState& mutable_pane(OverworldSplitPane p) {
    return panes_[PaneIndex(p)];
  }

  const OverworldSplitPaneState& active_state() const {
    return pane(active_pane_);
  }
  OverworldSplitPaneState& mutable_active_state() {
    return mutable_pane(active_pane_);
  }

  static constexpr OverworldSplitPane OtherPane(OverworldSplitPane p) {
    return p == OverworldSplitPane::kLeft ? OverworldSplitPane::kRight
                                          : OverworldSplitPane::kLeft;
  }

  int PaneWorld(OverworldSplitPane p) const { return pane(p).world; }
  int PaneMap(OverworldSplitPane p) const { return pane(p).map_id; }
  float PaneZoom(OverworldSplitPane p) const { return pane(p).zoom; }

  float split_ratio() const { return split_ratio_; }
  void SetSplitRatio(float ratio);

  bool link_zoom() const { return link_zoom_; }
  void SetLinkZoom(bool enabled);

  /// Sets `p`'s zoom level, and propagates it to the opposite pane when
  /// `link_zoom_` is enabled.
  void SetPaneZoom(OverworldSplitPane p, float zoom);

  /// Switches `p` to `world`, preserving the local map offset where valid
  /// within `displayed_map_count`.
  bool SetPaneWorld(OverworldSplitPane p, int world,
                    int displayed_map_count = zelda3::kExpandedMapCount);

  /// Sets `p`'s selected `map_id` and aligns `p`'s world to it.
  bool SetPaneMap(OverworldSplitPane p, int map_id,
                  int displayed_map_count = zelda3::kExpandedMapCount);

  /// Clamps both panes' worlds and map IDs into `[0, displayed_map_count)`.
  void Normalize(int displayed_map_count);

  /// Quick 1-click presets (`LW | SW` and `DW | SW`).
  void ApplyPresetLightSpecial(
      int displayed_map_count = zelda3::kExpandedMapCount);
  void ApplyPresetDarkSpecial(
      int displayed_map_count = zelda3::kExpandedMapCount);

  bool IsLightSpecialPreset() const {
    return panes_[0].world == 0 && panes_[1].world == 2;
  }
  bool IsDarkSpecialPreset() const {
    return panes_[0].world == 1 && panes_[1].world == 2;
  }

  /// Returns a pane currently displaying `world`, preferring `active_pane_`.
  std::optional<OverworldSplitPane> FindPaneForWorld(int world) const;

  /// Initializes pane selections on first entry into Split View while keeping
  /// the default Left = Light World (0), Right = Special World (2).
  void InitializeOnFirstEnter(int current_world, int current_map,
                              int displayed_map_count, float current_zoom);
  bool initialized() const { return initialized_; }
  void Reset();

 private:
  static constexpr size_t PaneIndex(OverworldSplitPane p) {
    return p == OverworldSplitPane::kLeft ? 0u : 1u;
  }

  std::array<OverworldSplitPaneState, 2> panes_{};
  OverworldSplitPane active_pane_ = OverworldSplitPane::kLeft;
  float split_ratio_ = kDefaultSplitViewRatio;
  bool link_zoom_ = false;
  bool initialized_ = false;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_CANVAS_OVERWORLD_SPLIT_VIEW_H_
