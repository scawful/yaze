#ifndef YAZE_ZELDA3_SPRITE_SPRITE_PREVIEW_LAYOUTS_H
#define YAZE_ZELDA3_SPRITE_SPRITE_PREVIEW_LAYOUTS_H

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "zelda3/sprite/sprite_oam_tables.h"

namespace yaze::zelda3 {

// Static preview poses, each read from the draw routine named beside it.
//
// Tiles are in OAM order (the first entry is in front). tile_id is $000-$1FF
// with $100+ on OBJ page 1; palette is the OBJ palette 0-7. An ID without a
// verified pose is left out, and Sprite::Draw() still handles it.

// Poses for IDs the project has not replaced.
std::span<const SpriteOamLayout> VanillaPreviewLayouts();

// Oracle's two worlds. An unknown location counts as the light world.
enum class SpritePreviewWorld : uint8_t { kEither, kLight, kEon };

// Oracle of Secrets reuses vanilla IDs for its own actors. An entry applies to
// one placement scope and, when the actor's art depends on it, to one subtype,
// one world or the listed rooms (kDungeon) or overworld maps (kOverworld).
struct ProjectSpritePreview {
  static constexpr int kEverySubtype = -1;

  SpritePreviewScope scope = SpritePreviewScope::kAny;
  int subtype = kEverySubtype;
  SpritePreviewWorld world = SpritePreviewWorld::kEither;
  std::vector<uint16_t> places = {};
  SpriteOamLayout layout;
};
std::span<const ProjectSpritePreview> OraclePreviewLayouts();

// The subtype Oracle's own code gives an actor that was placed without one,
// where that depends on the spot. (x, y) is the tile16 position inside the room
// or parent map. Empty when the spot does not decide the look.
std::optional<uint8_t> OracleLookAt(uint8_t sprite_id, SpritePreviewScope scope,
                                    uint16_t place, int x, int y);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_SPRITE_SPRITE_PREVIEW_LAYOUTS_H
