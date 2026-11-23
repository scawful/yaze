#ifndef YAZE_ZELDA3_CUTSCENE_ATTRACT_SCENE_EDIT_H_
#define YAZE_ZELDA3_CUTSCENE_ATTRACT_SCENE_EDIT_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "zelda3/cutscene/attract_scene.h"

namespace yaze::zelda3 {

// The basic moves the Scene view offers. Each one becomes one track.
enum class AttractMoveKind {
  kWalk,   // straight line to a target position over a duration
  kWait,   // nothing happens; keeps a gap on the timeline
  kShow,   // hidden until the start time, visible from then on
  kHide,   // hidden from the start time on
  kBlink,  // flicker for the duration, then gone (or then visible)
  kFlip,   // mirror left/right from the start time on
};

const char* AttractMoveKindName(AttractMoveKind kind);

struct AttractMoveRequest {
  std::string actor;
  AttractMoveKind kind = AttractMoveKind::kWalk;
  int start = 0;     // elapsed frames since the card began
  int duration = 0;  // frames; show, hide and flip take none
  // kWalk: where the actor stands when the move ends, in room coordinates.
  int target_x = 0;
  int target_y = 0;
  // kBlink: true flickers in and stays, false flickers out and is gone.
  bool blink_in = false;
};

// What kind of basic move a track is, for the timeline. A track that mixes
// effects (for example a walk that also changes pose) reports the first that
// applies in this order: hide, blink, show, flip, walk, wait.
AttractMoveKind ClassifyAttractTrack(const AttractTrack& track);

// A scene set with its own undo history. It holds no ROM and no room: an edit
// changes this document and nothing else.
//
// Every edit function either changes the document and records one undo step,
// or returns an error and changes nothing.
class AttractSceneDocument {
 public:
  AttractSceneDocument() = default;
  explicit AttractSceneDocument(AttractSceneSet set);

  // Replaces the document, clears the history and marks it saved.
  void Reset(AttractSceneSet set);

  const AttractSceneSet& set() const { return set_; }

  // True while the document differs from the last saved state.
  bool dirty() const { return !(set_ == saved_); }
  void MarkSaved() { saved_ = set_; }

  bool CanUndo() const { return !undo_.empty(); }
  bool CanRedo() const { return !redo_.empty(); }
  // Label of the step Undo/Redo would act on; empty when there is none.
  std::string UndoLabel() const;
  std::string RedoLabel() const;
  bool Undo();
  bool Redo();
  int undo_depth() const { return static_cast<int>(undo_.size()); }

  // The card loads by entrance; `room` is the room that entrance leads to.
  absl::Status SetRoom(int scene, int entrance, int room);
  // Top-left corner of the 256x224 window, in room pixels (0-256 / 0-288).
  absl::Status SetCamera(int scene, int x, int y);
  absl::Status SetLength(int scene, int frames);

  // Adds an actor in `pose` at a room position and returns its new id.
  absl::StatusOr<std::string> AddActor(int scene, std::string_view pose, int x,
                                       int y);
  // Removes the actor and every track that names it.
  absl::Status RemoveActor(int scene, std::string_view actor);
  // Start position, in room coordinates.
  absl::Status MoveActor(int scene, std::string_view actor, int x, int y);
  absl::Status SetActorPose(int scene, std::string_view actor,
                            std::string_view pose);
  absl::Status SetActorShadow(int scene, std::string_view actor, bool shadow);

  // Adds one basic move and returns the index of the new track.
  absl::StatusOr<int> AddMove(int scene, const AttractMoveRequest& request);
  absl::Status RemoveTrack(int scene, int track);
  absl::Status SetTrackTiming(int scene, int track, int start, int end);

 private:
  struct Step {
    std::string label;
    // The document to restore: the state before the edit on the undo stack,
    // the state after it on the redo stack.
    AttractSceneSet state;
  };

  // Checks `next` is a valid document, then makes it current. An edit that
  // leaves the document equal records no step.
  absl::Status Commit(std::string label, AttractSceneSet next);

  AttractSceneSet set_;
  AttractSceneSet saved_;
  std::vector<Step> undo_;
  std::vector<Step> redo_;
};

// Where an actor stands at `frame`, in room coordinates, after every track
// that applies by then. Fails when the scene does not compile.
struct AttractActorPosition {
  int x = 0;
  int y = 0;
  bool hidden = false;
  bool flipped = false;
  std::string pose;
};
absl::StatusOr<AttractActorPosition> AttractActorPositionAt(
    const AttractSceneSet& set, const AttractScene& scene,
    std::string_view actor, int frame);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_CUTSCENE_ATTRACT_SCENE_EDIT_H_
