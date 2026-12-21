#ifndef YAZE_ZELDA3_SPRITE_SPRITE_FRAME_OWNERSHIP_H_
#define YAZE_ZELDA3_SPRITE_SPRITE_FRAME_OWNERSHIP_H_

#include <optional>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"
#include "zelda3/sprite/sprite_requirements.h"

namespace yaze::zelda3 {

struct RoomReachingWorlds;

// Quadrants of a large OBJ wrap on each axis within the same name table.
constexpr int SpriteObjectCell(int tile, int quadrant) {
  return (tile & 0x100) | ((tile + (quadrant & 1)) & 15) |
         ((tile + 16 * (quadrant / 2)) & 0xF0);
}

// OBJ name-table bit included. Positions are screen coordinates only for
// supplied hardware OAM; editor poses use offsets relative to their origin.
struct FramePiece {
  int tile = 0;
  bool large = false;
  std::optional<int> x, y, palette, priority, index;
};

struct FrameOwnershipRequest {
  int room = 0;
  int id = 0;
  std::optional<int> expected_sheet;
  std::vector<FramePiece> pose;
  std::string requirements_path;
  std::string evidence_path;
  std::string pose_source;
  // The room header alone does not identify the world of entry.
  std::optional<uint8_t> saved_world;
};

struct FrameOwnershipReport {
  nlohmann::json data;
  std::string text;
};

// The optional evidence document contains one actor's OAM and a final writer
// per observed 8x8 tile. A verified pair slot comes from the compiled
// cartridge. Only a selected or recorded world can enable it.
absl::StatusOr<FrameOwnershipReport> AnalyzeSpriteFrame(
    const FrameOwnershipRequest& request, const SpriteLocationContext& context,
    const std::vector<uint8_t>& placements,
    const SpriteRequirementsCatalog* catalog,
    const nlohmann::json* evidence = nullptr,
    std::optional<uint8_t> header_spriteset = std::nullopt,
    std::optional<uint8_t> verified_pair_slot = std::nullopt,
    const RoomReachingWorlds* reaching_worlds = nullptr);

absl::StatusOr<FrameOwnershipReport> InspectSpriteFrame(
    Rom& rom, const FrameOwnershipRequest& request);

}  // namespace yaze::zelda3
#endif  // YAZE_ZELDA3_SPRITE_SPRITE_FRAME_OWNERSHIP_H_
