#include "zelda3/cutscene/attract_scene_edit.h"

#include <algorithm>
#include <cstddef>
#include <set>
#include <utility>

#include "absl/strings/str_format.h"
#include "zelda3/cutscene/attract_scene_compile.h"

namespace yaze::zelda3 {

namespace {

constexpr size_t kMaxUndoSteps = 200;
// A room is 512x512 pixels; the camera window must stay inside it.
constexpr int kRoomPixels = 512;
constexpr int kMaxCameraX = kRoomPixels - kAttractViewportWidth;
constexpr int kMaxCameraY = kRoomPixels - kAttractViewportHeight;
constexpr int kMinTrackOffset = -128;
constexpr int kMaxTrackOffset = 127;

absl::Status EditError(const std::string& message) {
  return absl::InvalidArgumentError("attract edit: " + message);
}

absl::StatusOr<AttractScene*> SceneAt(AttractSceneSet& set, int scene) {
  if (scene < 0 || scene >= static_cast<int>(set.scenes.size())) {
    return EditError(absl::StrFormat("there is no scene %d", scene));
  }
  return &set.scenes[scene];
}

absl::StatusOr<AttractActor*> ActorAt(AttractScene& scene,
                                      std::string_view actor) {
  const int index = FindAttractActor(scene, actor);
  if (index < 0) {
    return EditError(absl::StrFormat("scene %s has no actor \"%s\"", scene.id,
                                     std::string(actor)));
  }
  return &scene.actors[index];
}

}  // namespace

const char* AttractMoveKindName(AttractMoveKind kind) {
  switch (kind) {
    case AttractMoveKind::kWalk:
      return "walk";
    case AttractMoveKind::kWait:
      return "wait";
    case AttractMoveKind::kShow:
      return "show";
    case AttractMoveKind::kHide:
      return "hide";
    case AttractMoveKind::kBlink:
      return "blink";
    case AttractMoveKind::kFlip:
      return "flip";
  }
  return "walk";
}

AttractMoveKind ClassifyAttractTrack(const AttractTrack& track) {
  if (track.flags & kAttractTrackHide) {
    return AttractMoveKind::kHide;
  }
  if (track.flags & kAttractTrackBlinkOut) {
    return AttractMoveKind::kBlink;
  }
  if (track.flags & kAttractTrackBlinkIn) {
    // Blink-in over no time never flickers: the actor is hidden, then shown.
    return (track.always || track.start == track.end) ? AttractMoveKind::kShow
                                                      : AttractMoveKind::kBlink;
  }
  if (track.flags & kAttractTrackFlipH) {
    return AttractMoveKind::kFlip;
  }
  if (track.dx != 0 || track.dy != 0) {
    return AttractMoveKind::kWalk;
  }
  return AttractMoveKind::kWait;
}

AttractSceneDocument::AttractSceneDocument(AttractSceneSet set) {
  Reset(std::move(set));
}

void AttractSceneDocument::Reset(AttractSceneSet set) {
  set_ = std::move(set);
  saved_ = set_;
  undo_.clear();
  redo_.clear();
}

std::string AttractSceneDocument::UndoLabel() const {
  return undo_.empty() ? std::string() : undo_.back().label;
}

std::string AttractSceneDocument::RedoLabel() const {
  return redo_.empty() ? std::string() : redo_.back().label;
}

bool AttractSceneDocument::Undo() {
  if (undo_.empty()) {
    return false;
  }
  Step step = std::move(undo_.back());
  undo_.pop_back();
  redo_.push_back({step.label, std::move(set_)});
  set_ = std::move(step.state);
  return true;
}

bool AttractSceneDocument::Redo() {
  if (redo_.empty()) {
    return false;
  }
  Step step = std::move(redo_.back());
  redo_.pop_back();
  undo_.push_back({step.label, std::move(set_)});
  set_ = std::move(step.state);
  return true;
}

absl::Status AttractSceneDocument::Commit(std::string label,
                                          AttractSceneSet next) {
  if (next == set_) {
    return absl::OkStatus();
  }
  // Serializing runs every document rule (value ranges, known actors and
  // poses), so an edit can never leave a document that will not save.
  if (auto text = SerializeAttractScenes(next); !text.ok()) {
    return text.status();
  }
  undo_.push_back({std::move(label), std::move(set_)});
  if (undo_.size() > kMaxUndoSteps) {
    undo_.erase(undo_.begin());
  }
  redo_.clear();
  set_ = std::move(next);
  return absl::OkStatus();
}

absl::Status AttractSceneDocument::SetRoom(int scene, int entrance, int room) {
  AttractSceneSet next = set_;
  auto target = SceneAt(next, scene);
  if (!target.ok()) {
    return target.status();
  }
  (*target)->entrance = entrance;
  (*target)->room = room;
  return Commit(absl::StrFormat("Set room of %s", (*target)->id),
                std::move(next));
}

absl::Status AttractSceneDocument::SetCamera(int scene, int x, int y) {
  AttractSceneSet next = set_;
  auto target = SceneAt(next, scene);
  if (!target.ok()) {
    return target.status();
  }
  if (x < 0 || x > kMaxCameraX || y < 0 || y > kMaxCameraY) {
    return EditError(absl::StrFormat(
        "camera (%d, %d) leaves the room; x is 0-%d and y is 0-%d", x, y,
        kMaxCameraX, kMaxCameraY));
  }
  (*target)->camera_x = x;
  (*target)->camera_y = y;
  return Commit(absl::StrFormat("Move camera of %s", (*target)->id),
                std::move(next));
}

absl::Status AttractSceneDocument::SetLength(int scene, int frames) {
  AttractSceneSet next = set_;
  auto target = SceneAt(next, scene);
  if (!target.ok()) {
    return target.status();
  }
  (*target)->frames = frames;
  return Commit(absl::StrFormat("Set length of %s", (*target)->id),
                std::move(next));
}

absl::StatusOr<std::string> AttractSceneDocument::AddActor(
    int scene, std::string_view pose, int x, int y) {
  AttractSceneSet next = set_;
  auto target = SceneAt(next, scene);
  if (!target.ok()) {
    return target.status();
  }
  if (FindAttractPose(next, pose) < 0) {
    return EditError(
        absl::StrFormat("there is no pose \"%s\"", std::string(pose)));
  }
  if (!next.shadow_pose.empty() && pose == next.shadow_pose) {
    return EditError(absl::StrFormat(
        "\"%s\" is the shadow pose; shadows are added with their actor",
        std::string(pose)));
  }

  // Same naming as the importer: the pose name, then pose_2, pose_3, ...
  std::set<std::string> used;
  for (const auto& actor : (*target)->actors) {
    used.insert(actor.id);
  }
  std::string id(pose);
  for (int suffix = 2; used.count(id) != 0; ++suffix) {
    id = absl::StrFormat("%s_%d", std::string(pose), suffix);
  }

  AttractActor actor;
  actor.id = id;
  actor.pose = std::string(pose);
  actor.x = x;
  actor.y = y;
  actor.shadow = !next.shadow_pose.empty();
  (*target)->actors.push_back(std::move(actor));
  if (auto status = Commit(absl::StrFormat("Add %s", id), std::move(next));
      !status.ok()) {
    return status;
  }
  return id;
}

absl::Status AttractSceneDocument::RemoveActor(int scene,
                                               std::string_view actor) {
  AttractSceneSet next = set_;
  auto target = SceneAt(next, scene);
  if (!target.ok()) {
    return target.status();
  }
  const int index = FindAttractActor(**target, actor);
  if (index < 0) {
    return EditError(absl::StrFormat("scene %s has no actor \"%s\"",
                                     (*target)->id, std::string(actor)));
  }
  auto& actors = (*target)->actors;
  auto& tracks = (*target)->tracks;
  actors.erase(actors.begin() + index);
  tracks.erase(std::remove_if(tracks.begin(), tracks.end(),
                              [&](const AttractTrack& track) {
                                return track.actor == actor;
                              }),
               tracks.end());
  return Commit(absl::StrFormat("Remove %s", std::string(actor)),
                std::move(next));
}

absl::Status AttractSceneDocument::MoveActor(int scene, std::string_view actor,
                                             int x, int y) {
  AttractSceneSet next = set_;
  auto target = SceneAt(next, scene);
  if (!target.ok()) {
    return target.status();
  }
  auto found = ActorAt(**target, actor);
  if (!found.ok()) {
    return found.status();
  }
  (*found)->x = x;
  (*found)->y = y;
  return Commit(absl::StrFormat("Move %s", std::string(actor)),
                std::move(next));
}

absl::Status AttractSceneDocument::SetActorPose(int scene,
                                                std::string_view actor,
                                                std::string_view pose) {
  AttractSceneSet next = set_;
  auto target = SceneAt(next, scene);
  if (!target.ok()) {
    return target.status();
  }
  auto found = ActorAt(**target, actor);
  if (!found.ok()) {
    return found.status();
  }
  if (FindAttractPose(next, pose) < 0) {
    return EditError(
        absl::StrFormat("there is no pose \"%s\"", std::string(pose)));
  }
  (*found)->pose = std::string(pose);
  return Commit(absl::StrFormat("Set pose of %s", std::string(actor)),
                std::move(next));
}

absl::Status AttractSceneDocument::SetActorShadow(int scene,
                                                  std::string_view actor,
                                                  bool shadow) {
  AttractSceneSet next = set_;
  auto target = SceneAt(next, scene);
  if (!target.ok()) {
    return target.status();
  }
  auto found = ActorAt(**target, actor);
  if (!found.ok()) {
    return found.status();
  }
  if (shadow && next.shadow_pose.empty()) {
    return EditError("the scene set names no shadow pose");
  }
  (*found)->shadow = shadow;
  return Commit(absl::StrFormat("%s shadow of %s", shadow ? "Add" : "Remove",
                                std::string(actor)),
                std::move(next));
}

absl::StatusOr<int> AttractSceneDocument::AddMove(
    int scene, const AttractMoveRequest& request) {
  AttractSceneSet next = set_;
  auto target = SceneAt(next, scene);
  if (!target.ok()) {
    return target.status();
  }
  AttractScene& card = **target;
  if (FindAttractActor(card, request.actor) < 0) {
    return EditError(absl::StrFormat("scene %s has no actor \"%s\"", card.id,
                                     request.actor));
  }

  const bool instant = request.kind == AttractMoveKind::kShow ||
                       request.kind == AttractMoveKind::kHide ||
                       request.kind == AttractMoveKind::kFlip;
  const int duration = instant ? 0 : request.duration;
  if (!instant && duration < 1) {
    return EditError(absl::StrFormat("a %s needs a duration of 1 frame or more",
                                     AttractMoveKindName(request.kind)));
  }
  if (request.start < 0 || request.start + duration > card.frames) {
    return EditError(
        absl::StrFormat("frames %d to %d are outside the card (0 to %d)",
                        request.start, request.start + duration, card.frames));
  }

  AttractTrack track;
  track.actor = request.actor;
  track.start = request.start;
  track.end = request.start + duration;
  switch (request.kind) {
    case AttractMoveKind::kWalk: {
      // Track offsets add up, so the offset this walk needs is the distance
      // from where the other tracks leave the actor at the end frame.
      auto at_end =
          AttractActorPositionAt(next, card, request.actor, track.end);
      if (!at_end.ok()) {
        return at_end.status();
      }
      const int dx = request.target_x - at_end->x;
      const int dy = request.target_y - at_end->y;
      if (dx == 0 && dy == 0) {
        return EditError(absl::StrFormat("%s is already at (%d, %d)",
                                         request.actor, request.target_x,
                                         request.target_y));
      }
      if (dx < kMinTrackOffset || dx > kMaxTrackOffset ||
          dy < kMinTrackOffset || dy > kMaxTrackOffset) {
        return EditError(absl::StrFormat(
            "a walk of (%d, %d) pixels is too long; one move covers %d to %d "
            "pixels on each axis. Split it into two moves.",
            dx, dy, kMinTrackOffset, kMaxTrackOffset));
      }
      track.dx = dx;
      track.dy = dy;
      break;
    }
    case AttractMoveKind::kWait:
      break;
    case AttractMoveKind::kShow:
      track.flags = kAttractTrackBlinkIn;
      break;
    case AttractMoveKind::kHide:
      track.flags = kAttractTrackHide;
      break;
    case AttractMoveKind::kBlink:
      track.flags =
          request.blink_in ? kAttractTrackBlinkIn : kAttractTrackBlinkOut;
      break;
    case AttractMoveKind::kFlip:
      track.flags = kAttractTrackFlipH;
      break;
  }

  card.tracks.push_back(std::move(track));
  const int index = static_cast<int>(card.tracks.size()) - 1;
  if (auto status = Commit(
          absl::StrFormat("Add %s for %s", AttractMoveKindName(request.kind),
                          request.actor),
          std::move(next));
      !status.ok()) {
    return status;
  }
  return index;
}

absl::Status AttractSceneDocument::RemoveTrack(int scene, int track) {
  AttractSceneSet next = set_;
  auto target = SceneAt(next, scene);
  if (!target.ok()) {
    return target.status();
  }
  auto& tracks = (*target)->tracks;
  if (track < 0 || track >= static_cast<int>(tracks.size())) {
    return EditError(
        absl::StrFormat("scene %s has no track %d", (*target)->id, track));
  }
  const std::string label =
      absl::StrFormat("Remove %s of %s",
                      AttractMoveKindName(ClassifyAttractTrack(tracks[track])),
                      tracks[track].actor);
  tracks.erase(tracks.begin() + track);
  return Commit(label, std::move(next));
}

absl::Status AttractSceneDocument::SetTrackTiming(int scene, int track,
                                                  int start, int end) {
  AttractSceneSet next = set_;
  auto target = SceneAt(next, scene);
  if (!target.ok()) {
    return target.status();
  }
  auto& tracks = (*target)->tracks;
  if (track < 0 || track >= static_cast<int>(tracks.size())) {
    return EditError(
        absl::StrFormat("scene %s has no track %d", (*target)->id, track));
  }
  if (end < start) {
    return EditError(absl::StrFormat(
        "a track cannot end (%d) before it starts (%d)", end, start));
  }
  if (end > (*target)->frames) {
    return EditError(absl::StrFormat(
        "frame %d is after the end of the card (%d)", end, (*target)->frames));
  }
  tracks[track].always = false;
  tracks[track].start = start;
  tracks[track].end = end;
  return Commit(absl::StrFormat("Retime track of %s", tracks[track].actor),
                std::move(next));
}

absl::StatusOr<AttractActorPosition> AttractActorPositionAt(
    const AttractSceneSet& set, const AttractScene& scene,
    std::string_view actor, int frame) {
  const int actor_index = FindAttractActor(scene, actor);
  if (actor_index < 0) {
    return EditError(absl::StrFormat("scene %s has no actor \"%s\"", scene.id,
                                     std::string(actor)));
  }
  auto compiled = CompileAttractScene(set, scene);
  if (!compiled.ok()) {
    return compiled.status();
  }
  const auto states =
      EvaluateAttractScene(*compiled, AttractTimerForFrame(scene, frame));
  const AttractRecordState& state = states[compiled->actor_record[actor_index]];
  AttractActorPosition position;
  position.x = state.x + scene.camera_x;
  position.y = state.y + scene.camera_y;
  position.hidden = state.hidden;
  position.flipped = (state.flip & 0x40) != 0;
  if (state.pose >= 0 && state.pose < static_cast<int>(set.poses.size())) {
    position.pose = set.poses[state.pose].name;
  }
  return position;
}

}  // namespace yaze::zelda3
