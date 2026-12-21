#ifndef YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_OVERLAP_H_
#define YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_OVERLAP_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <vector>

#include "zelda3/overworld/overworld.h"

namespace yaze::editor {

// Only the renderer holds frame-local hover pointers. A menu may outlive a
// vector reallocation, phase switch, or replacement of a row in place.
struct EntityChoice {
  enum class Pool { kEntrances, kHoles, kExits, kItems, kSprites };
  Pool pool;
  size_t row;
  size_t count;
  uintptr_t storage;
  int x, y, map, id, detail, layer;
  std::optional<uint32_t> placement;
  bool operator==(const EntityChoice&) const = default;

  template <class T>
  static EntityChoice Capture(Pool pool, const std::vector<T>& rows,
                              size_t index) {
    const auto& record = rows[index];
    EntityChoice hit{pool,        index,
                     rows.size(), reinterpret_cast<uintptr_t>(rows.data()),
                     record.x_,   record.y_,
                     0,           0,
                     0,           0,
                     std::nullopt};
    if constexpr (std::is_same_v<T, zelda3::Sprite>) {
      hit.map = record.map_id();
      hit.id = record.id();
      hit.detail = record.subtype();
      hit.layer = record.layer();
      hit.placement = record.placement_id();
    } else if constexpr (std::is_same_v<T, zelda3::OverworldItem>) {
      hit.map = record.room_map_id_;
      hit.id = record.id_;
      hit.detail = record.unique_id;
      hit.layer = record.bg2_;
    } else {
      hit.map = record.map_id_;
      hit.detail = record.map_pos_;
      hit.placement = record.authoring_placement_id;
      if constexpr (std::is_same_v<T, zelda3::OverworldExit>) {
        hit.id = record.room_id_;
      } else {
        hit.id = record.entrance_id_;
        hit.layer = record.is_hole_;
      }
    }
    return hit;
  }

  // Match addresses against live vectors without reading the incoming pointer.
  static std::optional<EntityChoice> Find(zelda3::Overworld& world, int phase,
                                          const zelda3::GameEntity* hit) {
    const auto lookup = [hit](Pool pool,
                              auto* rows) -> std::optional<EntityChoice> {
      if (rows) {
        for (size_t i = 0; i < rows->size(); ++i)
          if (&(*rows)[i] == hit)
            return Capture(pool, *rows, i);
      }
      return std::nullopt;
    };
    if (auto h = lookup(Pool::kSprites, world.mutable_sprites(phase)))
      return h;
    if (auto h = lookup(Pool::kItems, world.mutable_all_items()))
      return h;
    if (auto h = lookup(Pool::kEntrances, world.mutable_entrances()))
      return h;
    if (auto h = lookup(Pool::kHoles, world.mutable_holes()))
      return h;
    return lookup(Pool::kExits, world.mutable_exits());
  }

  zelda3::GameEntity* Resolve(zelda3::Overworld& world, int phase) const {
    auto checked = [&]<class T>(std::vector<T>* rows) -> zelda3::GameEntity* {
      if (!rows || row >= rows->size() || Capture(pool, *rows, row) != *this)
        return nullptr;
      auto& record = (*rows)[row];
      if constexpr (std::is_same_v<T, zelda3::Sprite>) {
        if (record.deleted())
          return nullptr;
      } else if constexpr (std::is_same_v<T, zelda3::OverworldExit>) {
        if (record.deleted_)
          return nullptr;
      } else {
        if (record.deleted)
          return nullptr;
      }
      return &record;
    };
    switch (pool) {
      case Pool::kEntrances:
        return checked(world.mutable_entrances());
      case Pool::kHoles:
        return checked(world.mutable_holes());
      case Pool::kExits:
        return checked(world.mutable_exits());
      case Pool::kItems:
        return checked(world.mutable_all_items());
      case Pool::kSprites:
        return checked(world.mutable_sprites(phase));
    }
    return nullptr;
  }
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_OVERLAP_H_
