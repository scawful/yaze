#ifndef YAZE_APP_EDITOR_OVERWORLD_FLIGHT_PATH_OVERLAY_H_
#define YAZE_APP_EDITOR_OVERWORLD_FLIGHT_PATH_OVERLAY_H_

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include "absl/status/status.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/gui/canvas/canvas_types.h"
#include "zelda3/overworld/overworld_flight_path.h"

namespace yaze {
class Rom;
namespace project {
struct YazeProject;
}  // namespace project
namespace zelda3 {
class Overworld;
class Sprite;
}  // namespace zelda3

namespace editor {

class UndoManager;

// Owns project-scoped overworld flight-path spot data, canvas overlay rendering,
// direct canvas handle dragging (home marker + leg endpoint handles), and
// paired anchor-sprite (Sprite $07) Phase 1 / Phase 2 alignment.
class FlightPathOverlay {
 public:
  enum class HandleKind : uint8_t {
    kNone = 0,
    kHome = 1,
    kWaypoint = 2,
  };

  struct HandleRef {
    HandleKind kind = HandleKind::kNone;
    int spot_index = -1;
    int leg_index = -1;

    bool active() const { return kind != HandleKind::kNone; }
    bool operator==(const HandleRef& other) const = default;
  };

  FlightPathOverlay() = default;

  // Synchronizes with the active project's resolved overworld_flight_paths path.
  // Safe to call every frame; reloads only when the resolved path changes.
  void SyncWithProject(const project::YazeProject* project);

  absl::Status LoadFromFile(const std::filesystem::path& path);
  absl::Status Reload();
  absl::Status SaveToFile();
  absl::Status SaveToPath(const std::filesystem::path& path);

  // Replaces in-memory dataset (used by tests and "Create Default" actions).
  void SetData(zelda3::OverworldFlightPathData data, std::string path = {},
               bool mark_dirty = false);
  void Reset();

  // Spot mutation helpers (all mark dirty and keep spot.index sequential).
  int AddSpot(uint8_t parent_map, int home_x, int home_y,
              std::string name = {});
  int DuplicateSpot(int spot_index);
  bool RemoveSpot(int spot_index);
  void ReindexSpots();

  // Draws polylines, home markers, intermediate leg handles, and color-coded
  // landing badges on the Overworld canvas, and processes interactive dragging
  // of home and waypoint handles. Returns true when a flight-path handle owns
  // hover or drag input so callers suppress tile paint / entity drag / pan.
  bool DrawAndInteract(const gui::CanvasRuntime& rt,
                       const OverworldCanvasLayout& layout, int current_world,
                       const zelda3::Overworld& overworld,
                       bool allow_interaction);

  // Aligns paired anchor sprites (default Sprite $07) on Phase 1 and Phase 2
  // to `spot`'s 16px-aligned home coordinate on its parent map. Updates only
  // in-memory Overworld entity state with UndoManager support; never writes ROM.
  static absl::Status AlignAnchorSpritesForSpot(
      zelda3::Overworld& overworld, Rom* rom, UndoManager* undo_manager,
      const zelda3::FlightPathSpot& spot,
      const std::function<void(zelda3::Sprite*)>& notify,
      uint8_t sprite_id = zelda3::kDefaultFlightPathAnchorSpriteId);

  bool visible() const { return visible_; }
  void set_visible(bool visible) {
    visible_ = visible;
    if (!visible_) {
      CancelDrag();
    }
  }
  void ToggleVisible() { set_visible(!visible_); }

  bool snap_to_tile() const { return snap_to_tile_; }
  void set_snap_to_tile(bool snap) { snap_to_tile_ = snap; }

  bool loaded() const { return loaded_; }
  bool dirty() const { return dirty_; }
  void MarkDirty() { dirty_ = true; }

  const std::string& loaded_path() const { return loaded_path_; }
  const std::string& status_message() const { return status_message_; }
  bool status_is_error() const { return status_is_error_; }
  void SetStatus(std::string message, bool is_error = false) {
    status_message_ = std::move(message);
    status_is_error_ = is_error;
  }

  const zelda3::OverworldFlightPathData& data() const { return data_; }
  zelda3::OverworldFlightPathData& mutable_data() { return data_; }

  int selected_spot_index() const { return selected_spot_index_; }
  void set_selected_spot_index(int index);
  int selected_leg_index() const { return selected_leg_index_; }
  void set_selected_leg_index(int index) { selected_leg_index_ = index; }

  zelda3::FlightPathSpot* SelectedSpot();
  const zelda3::FlightPathSpot* SelectedSpot() const;

  bool is_dragging() const { return drag_.active(); }
  bool is_hovered_handle() const { return hovered_.active(); }
  bool IsCapturingPointer() const {
    return visible_ && (drag_.active() || hovered_.active());
  }
  void CancelDrag() {
    drag_ = {};
    hovered_ = {};
  }

  // Testability helper: applies a dragged world position to either a spot's
  // home marker or one of its leg endpoint handles.
  bool ApplyHandlePosition(const HandleRef& handle,
                           const zelda3::FlightPoint& world_pos,
                           const zelda3::Overworld& overworld);

 private:
  static ImVec2 WorldToScreen(const gui::CanvasRuntime& rt,
                              const OverworldCanvasLayout& layout, int world,
                              int wx, int wy);
  static zelda3::FlightPoint ScreenToWorld(const gui::CanvasRuntime& rt,
                                           const OverworldCanvasLayout& layout,
                                           int world, ImVec2 screen_pos,
                                           bool snap_16px);

  bool visible_ = false;
  bool snap_to_tile_ = true;
  bool loaded_ = false;
  bool dirty_ = false;

  std::string bound_project_path_;
  std::string loaded_path_;
  std::optional<std::string> loaded_bytes_;
  std::string status_message_;
  bool status_is_error_ = false;

  zelda3::OverworldFlightPathData data_;
  int selected_spot_index_ = -1;
  int selected_leg_index_ = -1;

  HandleRef hovered_;
  HandleRef drag_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_FLIGHT_PATH_OVERLAY_H_
