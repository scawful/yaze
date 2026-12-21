#ifndef YAZE_APP_EDITOR_DUNGEON_CASTLE_GUARD_VIEW_H_
#define YAZE_APP_EDITOR_DUNGEON_CASTLE_GUARD_VIEW_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/dungeon/castle_guard_preview.h"
#include "zelda3/sprite/sprite_oam_tables.h"

namespace yaze::project {
struct YazeProject;
}
namespace yaze::gui {
struct CanvasRuntime;
}
namespace yaze::zelda3 {
class Room;
}

namespace yaze::editor {

class DungeonCanvasViewer;

class CastleGuardView {
 public:
  // These are compiler inputs, scoped to the current document. Re-read on
  // project rebind and on the existing external sprite refresh action.
  void Bind(const project::YazeProject* project);
  bool active() const { return active_; }
  bool tagged() const { return tagged_; }
  bool three_samples() const { return three_samples_; }
  bool sight_supported() const { return three_samples_ || beta_jobs_; }
  castle_guard::SightRule sight_rule() const {
    return beta_jobs_ ? castle_guard::SightRule::kStepped
                      : castle_guard::SightRule::kThreeSamples;
  }
  bool native_jobs() const { return three_samples_ || beta_jobs_; }
  const zelda3::SpriteOamLayout& BoundLayout(uint8_t id,
                                             castle_guard::Facing facing) const;
  bool HasGuardSheet(const zelda3::Room& room) const;
  std::span<const uint8_t> page() const { return page_; }
  static const zelda3::SpriteOamLayout& Layout(uint8_t id,
                                               castle_guard::Facing facing);
  void Inspector(DungeonCanvasViewer& viewer, size_t index);
  void Overlay(DungeonCanvasViewer& viewer, const gui::CanvasRuntime& rt,
               const zelda3::Room& room, castle_guard::Guard& pose);

 private:
  castle_guard::Attributes Cover(DungeonCanvasViewer& viewer,
                                 const zelda3::Room& room);
  bool active_ = false;
  bool tagged_ = false;
  bool three_samples_ = false;
  bool beta_jobs_ = false;
  bool step_before_check_ = false;
  bool shared_helmet_ = false;
  int link_layer_ = 0;
  std::vector<uint8_t> page_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_CASTLE_GUARD_VIEW_H_
