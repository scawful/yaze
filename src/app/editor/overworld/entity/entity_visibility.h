#ifndef YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_VISIBILITY_H_
#define YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_VISIBILITY_H_

#include "zelda3/common.h"
#include "zelda3/overworld/overworld_entrance.h"

namespace yaze::editor {

// Per-type entity visibility filter for the overworld canvas (single, unified,
// split, and Lyra views). Master entity visibility (`show_entities_`) is stored
// independently so toggling master visibility off and back on preserves these
// per-type flags.
struct OverworldEntityVisibility {
  bool sprites = true;
  bool items = true;
  bool entrances = true;
  bool holes = true;
  bool exits = true;
  bool warps = true;  // Bird/flute fly locations and Lyra flight points

  // Text is independent of type visibility, selection and hit testing.
  bool labels = true;

  static constexpr int kTypeCount = 6;

  static constexpr OverworldEntityVisibility All() { return {}; }

  constexpr bool AllEnabled() const {
    return sprites && items && entrances && holes && exits && warps;
  }

  constexpr bool AnyEnabled() const {
    return sprites || items || entrances || holes || exits || warps;
  }

  constexpr int EnabledCount() const {
    return static_cast<int>(sprites) + static_cast<int>(items) +
           static_cast<int>(entrances) + static_cast<int>(holes) +
           static_cast<int>(exits) + static_cast<int>(warps);
  }

  constexpr int HiddenCount() const { return kTypeCount - EnabledCount(); }

  bool IsEntityVisible(const zelda3::GameEntity* entity) const {
    if (!entity) {
      return false;
    }
    switch (entity->entity_type_) {
      case zelda3::GameEntity::EntityType::kSprite:
        return sprites;
      case zelda3::GameEntity::EntityType::kItem:
        return items;
      case zelda3::GameEntity::EntityType::kEntrance: {
        const auto* entrance =
            static_cast<const zelda3::OverworldEntrance*>(entity);
        return entrance->is_hole_ ? holes : entrances;
      }
      case zelda3::GameEntity::EntityType::kExit:
        return exits;
      case zelda3::GameEntity::EntityType::kTransport:
        return warps;
      default:
        return true;
    }
  }

  bool operator==(const OverworldEntityVisibility&) const = default;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_VISIBILITY_H_
