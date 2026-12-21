#ifndef YAZE_APP_EDITOR_DUNGEON_INSPECTORS_MINECART_RECALL_CHECK_H_
#define YAZE_APP_EDITOR_DUNGEON_INSPECTORS_MINECART_RECALL_CHECK_H_

#include <array>
#include <cstdint>
#include <string_view>

#include "zelda3/dungeon/minecart_object_semantics.h"
#include "zelda3/dungeon/minecart_route_model.h"
#include "zelda3/dungeon/room.h"

namespace yaze::editor::minecart_recall {

// D6CartCircuit_Recall.Docks, verified at $2C87ED in the private builds.
// This contract concerns the authoring source only. Do not infer actor
// availability from placement, or a successful call from the crew flag.
inline constexpr std::string_view kCircuitSha =
    "c0f2ccfd360e4056bb988e9583d91078eea3a62f1d5f0ac4dee915dc686f9c54";

struct Post {
  int room, route, x, y, dock_x, dock_y;
  uint8_t departure;
};

inline constexpr std::array<Post, 4> kPosts{{
    {0xd7, 13, 40, 40, 34, 42, zelda3::kMinecartDirNorth},
    {0xd8, 13, 54, 50, 56, 54, zelda3::kMinecartDirWest},
    {0xd8, 16, 14, 10, 14, 14, zelda3::kMinecartDirEast},
    {0xd8, 16, 50, 16, 52, 14, zelda3::kMinecartDirWest},
}};

// The two header slots are independent of the rail network cache. Read the
// working room directly so an unsaved header edit or Undo takes effect now.
inline bool MissingRecallTag(const zelda3::Room& room) {
  static_assert(static_cast<uint8_t>(zelda3::TagKey::Holes_7) == 0x39);
  return (room.id() == 0xd7 || room.id() == 0xd8) &&
         room.tag1() != zelda3::TagKey::Holes_7 &&
         room.tag2() != zelda3::TagKey::Holes_7;
}

struct Report {
  bool matching_cart = false;
  bool matching_stop = false;
  bool solid_post_override = false;
  bool needs_review() const {
    return !matching_cart || !matching_stop || !solid_post_override;
  }
};

inline Report Inspect(const zelda3::MinecartRoomRouteView& room,
                      const Post& post) {
  Report result;
  if (room.room_id != post.room)
    return result;
  // CallSelected can recover a cart from another plane. It must have the
  // same route, but need not be placed at the requested destination.
  for (const auto& cart : room.docks) {
    if (cart.route_id == post.route)
      result.matching_cart = true;
  }
  const auto& custom = room.custom_collision;
  const int button = post.y * 64 + post.x;
  result.solid_post_override = true;
  for (const int i : {button, button + 1, button + 64, button + 65}) {
    if (!custom.HasOverride(i) || custom.tiles[i] != 0x02)
      result.solid_post_override = false;
  }
  const int target = post.dock_y * 64 + post.dock_x;
  const auto tile = custom.HasOverride(target) && custom.tiles[target] != 0xf5
                        ? custom.tiles[target]
                        : room.RailTileAt(post.dock_x, post.dock_y, 0);
  result.matching_stop =
      tile >= 0xb7 && tile <= 0xba &&
      zelda3::MinecartCollisionTileDirMask(tile) == post.departure;
  return result;
}

}  // namespace yaze::editor::minecart_recall
#endif  // YAZE_APP_EDITOR_DUNGEON_INSPECTORS_MINECART_RECALL_CHECK_H_
