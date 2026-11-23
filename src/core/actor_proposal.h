#ifndef YAZE_CORE_ACTOR_PROPOSAL_H_
#define YAZE_CORE_ACTOR_PROPOSAL_H_

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "absl/status/statusor.h"

namespace yaze::core {
inline constexpr std::string_view kActorProposalSchema =
    "yaze.actor_proposal.v1";

// Coordinates use the placement stream's 16px grid. Two packed flag fields on
// overworld rows correspond to subtype and layer on dungeon rows.
struct ActorPlacement {
  int x, y, a, b, key;
  std::optional<uint32_t> placement_id;
  bool operator==(const ActorPlacement&) const = default;
};
struct ActorPixel {
  int x, y, before, after;
  bool operator==(const ActorPixel&) const = default;
};
struct ActorFrame {
  std::string asset, label;
  int page, width, anchor_x, anchor_y;
  std::vector<int> tiles;  // Local 8px tile indices in display order, -1 blank.
  std::vector<int> underlay;  // Optional back layer of the same frame.
  // ROM-backed pages verify the active room/map slot before every edit.
  struct Native {
    int slot, sheet, palette;
    bool operator==(const Native&) const = default;
  };
  std::optional<Native> native;
  bool operator==(const ActorFrame&) const = default;
};
struct ActorProposal {
  std::string id, name, domain;
  int target, phase, sprite_id, instance;
  // Optional properties of a newly inserted actor. Existing rows retain theirs.
  std::array<int, 3> insertion_properties{};
  // All live copies of this type in stream order, captured by the author.
  std::vector<ActorPlacement> expected;
  // Null destination removes an existing instance. instance == -1 adds one.
  std::optional<std::array<int, 2>> destination;
  std::optional<ActorFrame> frame;
  std::vector<ActorPixel> pixels;
  bool HasPlacementChange() const;
};
absl::StatusOr<ActorProposal> ParseActorProposal(std::string_view text);
absl::Status CheckActorPlacement(const ActorProposal& proposal,
                                 const std::vector<ActorPlacement>& live);
absl::Status CheckActorRevision(const ActorProposal& previous,
                                const ActorProposal& next);
}  // namespace yaze::core
#endif
