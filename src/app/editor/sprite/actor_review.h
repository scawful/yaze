#ifndef YAZE_APP_EDITOR_SPRITE_ACTOR_REVIEW_H_
#define YAZE_APP_EDITOR_SPRITE_ACTOR_REVIEW_H_
#include <map>
#include <memory>
#include <string>
#include "app/editor/graphics/graphics_preview_image.h"
#include "app/editor/graphics/graphics_scratch_asset.h"
#include "app/editor/overworld/live_proposal.h"
#include "app/editor/sprite/actor_canvas_preview.h"
#include "core/actor_proposal.h"

namespace yaze::editor {
class EditorManager;
class SpriteEditor;
struct ActorReviewEntry {
  core::ActorProposal offered;
  std::optional<std::array<int, 2>> destination;
  LiveProposalDecision placement = LiveProposalDecision::kPending;
  LiveProposalDecision artwork = LiveProposalDecision::kPending;
  std::string notice;
  std::vector<std::string> shared_scenes;
  bool sharing_loaded = false;
  std::optional<GraphicsScratchAsset> source;
  std::optional<ActorCanvasPreview> thumbnail;
  std::optional<std::vector<core::ActorPlacement>> accepted_scene;
  int accepted_instance = -1;
  std::map<std::pair<int, int>, int> applied_pixels;
  std::map<std::pair<int, int>, int> original_pixels;
  std::optional<core::ActorFrame> original_binding;
  bool local_destination = false;
  bool refresh_draft = false;
  uint64_t draft_id = 0;
  std::vector<uint8_t> draft_seed;
  std::vector<uint8_t> draft_baseline;
  std::vector<uint8_t> observed_pixels;
  std::map<int, uint8_t> local_pixels;
  uint64_t observed_revision = 0;
};
class ActorReview {
 public:
  absl::Status Offer(core::ActorProposal proposal);
  absl::Status ValidatePlacement(EditorManager& manager) const;
  absl::Status ShowScene(EditorManager& manager);
  absl::Status SetDestination(std::array<int, 2> destination);
  absl::Status AcceptPlacement(EditorManager& manager);
  absl::Status Artwork(SpriteEditor& sprites, EditorManager& manager,
                       bool accept);
  bool Draw(SpriteEditor& sprites, EditorManager& manager);
  const ActorReviewEntry* Selected() const;

 private:
  std::map<std::string, ActorReviewEntry> entries_;
  std::string selected_;
  std::string rendered_id_;
  uint64_t rendered_revision_ = 0;
  bool rendered_after_ = false;
  bool show_after_ = true;
  std::shared_ptr<ActorCanvasPreview> ghost_ =
      std::make_shared<ActorCanvasPreview>();
};
absl::Status ApplyActorPlacement(const core::ActorProposal& p,
                                 EditorManager& manager);
usage_preview::PreviewImage RenderActorFrame(
    const core::ActorFrame& frame, const GraphicsScratchAsset& art,
    const std::vector<core::ActorPixel>& edits);
}  // namespace yaze::editor
#endif
