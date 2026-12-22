#ifndef YAZE_ZELDA3_DUNGEON_DOOR_TYPES_H
#define YAZE_ZELDA3_DUNGEON_DOOR_TYPES_H

#include <array>
#include <cstdint>
#include <string_view>

namespace yaze {
namespace zelda3 {

/**
 * @brief Door direction on room walls
 *
 * Doors in ALTTP can only be placed on the four edges of a room.
 * The direction determines which wall the door is on and affects
 * its dimensions and orientation.
 */
enum class DoorDirection : uint8_t {
  North = 0,  ///< Top wall (horizontal door, 4x3 tiles)
  South = 1,  ///< Bottom wall (horizontal door, 4x3 tiles)
  West = 2,   ///< Left wall (vertical door, 3x4 tiles)
  East = 3    ///< Right wall (vertical door, 3x4 tiles)
};

/**
 * @brief Door types from ALTTP
 *
 * Complete list of 52 door types from the ROM's DoorGFXDataOffset tables.
 * Values step by 2 (0x00, 0x02, 0x04, ... 0x66).
 *
 * Source: bank_00.asm DoorGFXDataOffset_North table (lines 8070-8122)
 */
enum class DoorType : uint8_t {
  // Standard doors (0x00-0x06)
  NormalDoor = 0x00,       ///< Normal door (upper layer)
  NormalDoorLower = 0x02,  ///< Normal door (lower layer)
  ExitLower = 0x04,        ///< Exit (lower layer)
  UnusedCaveExit = 0x06,   ///< Unused cave exit (lower layer)

  // Cave/dungeon exits (0x08-0x10)
  WaterfallDoor = 0x08,          ///< Waterfall door
  FancyDungeonExit = 0x0A,       ///< Fancy dungeon exit
  FancyDungeonExitLower = 0x0C,  ///< Fancy dungeon exit (lower layer)
  CaveExit = 0x0E,               ///< Cave exit
  LitCaveExitLower = 0x10,       ///< Lit cave exit (lower layer)

  // Markers (0x12-0x16)
  ExitMarker = 0x12,         ///< Exit marker
  DungeonSwapMarker = 0x14,  ///< Dungeon swap marker
  LayerSwapMarker = 0x16,    ///< Layer swap marker

  // Key doors and shutters (0x18-0x26)
  DoubleSidedShutter = 0x18,     ///< Double sided shutter door
  EyeWatchDoor = 0x1A,           ///< Eye watch door
  SmallKeyDoor = 0x1C,           ///< Small key door
  BigKeyDoor = 0x1E,             ///< Big key door
  SmallKeyStairsUp = 0x20,       ///< Small key stairs (upwards)
  SmallKeyStairsDown = 0x22,     ///< Small key stairs (downwards)
  SmallKeyStairsUpLower = 0x24,  ///< Small key stairs (lower layer; upwards)
  SmallKeyStairsDownLower =
      0x26,  ///< Small key stairs (lower layer; downwards)

  // Destructible doors (0x28-0x30)
  DashWall = 0x28,              ///< Dash wall
  BombableCaveExit = 0x2A,      ///< Bombable cave exit
  UnopenableBigKeyDoor = 0x2C,  ///< Unopenable, double-sided big key door
  BombableDoor = 0x2E,          ///< Bombable door
  ExplodingWall = 0x30,         ///< Exploding wall

  // Special doors (0x32-0x40)
  CurtainDoor = 0x32,            ///< Curtain door
  UnusableBottomShutter = 0x34,  ///< Unusable bottom-sided shutter door
  BottomSidedShutter = 0x36,     ///< Bottom-sided shutter door
  TopSidedShutter = 0x38,        ///< Top-sided shutter door
  UnusableNormalDoor3A = 0x3A,   ///< Unusable normal door (lower layer)
  UnusableNormalDoor3C = 0x3C,   ///< Unusable normal door (lower layer)
  UnusableNormalDoor3E = 0x3E,   ///< Unusable normal door (lower layer)
  NormalDoorOneSidedShutter =
      0x40,  ///< Normal door (lower layer; with one-sided shutters)

  // Additional shutters (0x42-0x4A)
  UnusedDoubleSidedShutter = 0x42,  ///< Unused double-sided shutter
  DoubleSidedShutterLower = 0x44,   ///< Double-sided shutter (lower layer)
  ExplicitRoomDoor = 0x46,          ///< Explicit room door
  BottomShutterLower = 0x48,        ///< Bottom-sided shutter door (lower layer)
  TopShutterLower = 0x4A,           ///< Top-sided shutter door (lower layer)

  // Unusable/glitchy doors (0x4C-0x66)
  UnusableNormalDoor4C = 0x4C,     ///< Unusable normal door (lower layer)
  UnusableNormalDoor4E = 0x4E,     ///< Unusable normal door (lower layer)
  UnusableNormalDoor50 = 0x50,     ///< Unusable normal door (lower layer)
  UnusableBombedDoor = 0x52,       ///< Unusable bombed-open door (lower layer)
  UnusableGlitchyDoor54 = 0x54,    ///< Unusable glitchy door (lower layer)
  UnusableGlitchyDoor56 = 0x56,    ///< Unusable glitchy door (lower layer)
  UnusableNormalDoor58 = 0x58,     ///< Unusable normal door (lower layer)
  UnusableGlitchyStairs5A = 0x5A,  ///< Unusable glitchy/stairs up (lower layer)
  UnusableGlitchyStairs5C = 0x5C,  ///< Unusable glitchy/stairs up (lower layer)
  UnusableGlitchyStairs5E = 0x5E,  ///< Unusable glitchy/stairs up (lower layer)
  UnusableGlitchyStairs60 = 0x60,  ///< Unusable glitchy/stairs up (lower layer)
  UnusableGlitchyStairsDown62 =
      0x62,  ///< Unusable glitchy/stairs down (lower layer)
  UnusableGlitchyStairs64 = 0x64,  ///< Unusable glitchy/stairs up (lower layer)
  UnusableGlitchyStairsDown66 =
      0x66  ///< Unusable glitchy/stairs down (lower layer)
};

// A marker can give a frame its behavior without creating a second doorway.
// Drawing depends on direction (see IsNonvisualDoorMarker).

// Exit behavior. ALTTP rooms use $00 for house and dungeon exits, and $02 for
// the long doorway of the Sanctuary ($012).
constexpr bool IsExitMarkerPair(DoorType a, DoorType b) {
  constexpr auto is_frame = [](DoorType type) {
    return type == DoorType::NormalDoor || type == DoorType::NormalDoorLower;
  };
  return (is_frame(a) && b == DoorType::ExitMarker) ||
         (is_frame(b) && a == DoorType::ExitMarker);
}

// BG layer change. Original rooms pair the marker with $02 ($061, $113) and
// $40 ($060, $062). No original room pairs it with $00 or $18. Those two come
// from the door code: Underworld_LoadSingleDoorTileType ($01D51F) adds $10 to
// any open doorway tile $80-$8F, and OperateShutterDoors ($01D38F) runs it again
// when a $18 shutter moves.
constexpr bool IsLayerSwapMarkerPair(DoorType a, DoorType b) {
  constexpr auto is_frame = [](DoorType type) {
    return type == DoorType::NormalDoor || type == DoorType::NormalDoorLower ||
           type == DoorType::NormalDoorOneSidedShutter ||
           type == DoorType::DoubleSidedShutter;
  };
  return (is_frame(a) && b == DoorType::LayerSwapMarker) ||
         (is_frame(b) && a == DoorType::LayerSwapMarker);
}

// Whether two door records may occupy one encoded slot. Callers still refuse a
// third record.
constexpr bool CanShareDoorSlot(DoorType a, DoorType b) {
  return IsExitMarkerPair(a, b) || IsLayerSwapMarkerPair(a, b);
}

/**
 * @brief Get human-readable name for door type
 */
constexpr std::string_view GetDoorTypeName(DoorType type) {
  switch (type) {
    // Standard doors
    case DoorType::NormalDoor:
      return "Normal Door";
    case DoorType::NormalDoorLower:
      return "Normal Door (Lower)";
    case DoorType::ExitLower:
      return "Exit (Lower)";
    case DoorType::UnusedCaveExit:
      return "Unused Cave Exit";
    // Cave/dungeon exits
    case DoorType::WaterfallDoor:
      return "Waterfall Door";
    case DoorType::FancyDungeonExit:
      return "Fancy Dungeon Exit";
    case DoorType::FancyDungeonExitLower:
      return "Fancy Exit (Lower)";
    case DoorType::CaveExit:
      return "Cave Exit";
    case DoorType::LitCaveExitLower:
      return "Lit Cave Exit (Lower)";
    // Markers
    case DoorType::ExitMarker:
      return "Exit Marker";
    case DoorType::DungeonSwapMarker:
      return "Dungeon Swap Marker";
    case DoorType::LayerSwapMarker:
      return "Layer Swap Marker";
    // Key doors and shutters
    case DoorType::DoubleSidedShutter:
      return "Double-Sided Shutter";
    case DoorType::EyeWatchDoor:
      return "Eye Watch Door";
    case DoorType::SmallKeyDoor:
      return "Small Key Door";
    case DoorType::BigKeyDoor:
      return "Big Key Door";
    case DoorType::SmallKeyStairsUp:
      return "Small Key Stairs (Up)";
    case DoorType::SmallKeyStairsDown:
      return "Small Key Stairs (Down)";
    case DoorType::SmallKeyStairsUpLower:
      return "Key Stairs Up (Lower)";
    case DoorType::SmallKeyStairsDownLower:
      return "Key Stairs Down (Lower)";
    // Destructible
    case DoorType::DashWall:
      return "Dash Wall";
    case DoorType::BombableCaveExit:
      return "Bombable Cave Exit";
    case DoorType::UnopenableBigKeyDoor:
      return "Unopenable Big Key Door";
    case DoorType::BombableDoor:
      return "Bombable Door";
    case DoorType::ExplodingWall:
      return "Exploding Wall";
    // Special
    case DoorType::CurtainDoor:
      return "Curtain Door";
    case DoorType::UnusableBottomShutter:
      return "Unusable Bottom Shutter";
    case DoorType::BottomSidedShutter:
      return "Bottom-Sided Shutter";
    case DoorType::TopSidedShutter:
      return "Top-Sided Shutter";
    case DoorType::UnusableNormalDoor3A:
      return "Unusable Door 0x3A";
    case DoorType::UnusableNormalDoor3C:
      return "Unusable Door 0x3C";
    case DoorType::UnusableNormalDoor3E:
      return "Unusable Door 0x3E";
    case DoorType::NormalDoorOneSidedShutter:
      return "Normal Door (One-Sided)";
    // Additional shutters
    case DoorType::UnusedDoubleSidedShutter:
      return "Unused Double Shutter";
    case DoorType::DoubleSidedShutterLower:
      return "Double Shutter (Lower)";
    case DoorType::ExplicitRoomDoor:
      return "Explicit Room Door";
    case DoorType::BottomShutterLower:
      return "Bottom Shutter (Lower)";
    case DoorType::TopShutterLower:
      return "Top Shutter (Lower)";
    // Unusable/glitchy
    default:
      return "Unknown/Glitchy Door";
  }
}

/**
 * @brief Get human-readable name for door direction
 */
constexpr std::string_view GetDoorDirectionName(DoorDirection dir) {
  switch (dir) {
    case DoorDirection::North:
      return "North";
    case DoorDirection::South:
      return "South";
    case DoorDirection::West:
      return "West";
    case DoorDirection::East:
      return "East";
  }
  return "Unknown";
}

/**
 * @brief Door dimensions in tiles (8x8 pixel tiles)
 */
struct DoorDimensions {
  int width_tiles;   ///< Width in 8x8 tiles
  int height_tiles;  ///< Height in 8x8 tiles

  int width_pixels() const { return width_tiles * 8; }
  int height_pixels() const { return height_tiles * 8; }
};

/**
 * @brief Visible editor footprint relative to the raw ROM door anchor.
 *
 * Door position tables store an anchor used by the game routines. The visible
 * art does not always begin at that anchor, so editor interaction needs both
 * an offset and dimensions instead of dimensions alone.
 */
struct DoorFootprint {
  int offset_x_tiles;
  int offset_y_tiles;
  int width_tiles;
  int height_tiles;

  constexpr DoorDimensions dimensions() const {
    return {width_tiles, height_tiles};
  }
};

/**
 * @brief Get door dimensions based on direction
 *
 * Horizontal doors (North/South walls) are 4 tiles wide x 3 tiles tall.
 * Vertical doors (East/West walls) are 3 tiles wide x 4 tiles tall.
 */
constexpr DoorDimensions GetDoorDimensions(DoorDirection dir) {
  switch (dir) {
    case DoorDirection::North:
    case DoorDirection::South:
      return {4, 3};  // 32x24 pixels
    case DoorDirection::West:
    case DoorDirection::East:
      return {3, 4};  // 24x32 pixels
  }
  return {4, 3};
}

/**
 * @brief Get the visible editor footprint for a door.
 *
 * Defaults mirror the directional one-sided shutter routines. South and East
 * start one tile beyond their raw position-table anchor. A small set of exit
 * routines use bespoke raw-anchor-relative footprints.
 *
 * Exploding walls intentionally keep the generic footprint here because their
 * visible open-state placement depends on runtime door state and a ROM lookup.
 */
constexpr DoorFootprint GetEditorDoorFootprint(DoorDirection dir,
                                               DoorType type) {
  if (dir == DoorDirection::South) {
    switch (type) {
      case DoorType::FancyDungeonExit:
      case DoorType::FancyDungeonExitLower:
        return {-3, -4, 10, 8};
      case DoorType::ExitLower:
      case DoorType::CaveExit:
      case DoorType::LitCaveExitLower:
        return {0, 0, 4, 4};
      default:
        return {0, 1, 4, 3};
    }
  }

  if (dir == DoorDirection::North && type == DoorType::CurtainDoor) {
    return {0, 0, 4, 4};
  }

  switch (dir) {
    case DoorDirection::North:
      return {0, 0, 4, 3};
    case DoorDirection::West:
      return {0, 0, 3, 4};
    case DoorDirection::East:
      return {1, 0, 3, 4};
    case DoorDirection::South:
      break;
  }
  return {0, 0, 4, 3};
}

/** @brief Get visible editor dimensions for compatibility with UI callers. */
constexpr DoorDimensions GetEditorDoorDimensions(DoorDirection dir,
                                                 DoorType type) {
  return GetEditorDoorFootprint(dir, type).dimensions();
}

/** @brief Return true when raw door type byte (0x80..0xFE) names an OOSD door. */
constexpr bool IsExpandedDoorType(uint8_t raw_type) {
  return raw_type >= 0x80 && raw_type <= 0xFE;
}

/** @brief Return true when a DoorType falls in the expanded 0x80..0xFE range. */
constexpr bool IsExpandedDoorType(DoorType type) {
  return IsExpandedDoorType(static_cast<uint8_t>(type));
}

/** @brief Zero-based OOSD table index for an expanded door byte (0x80..0xFE). */
constexpr uint8_t ExpandedDoorIndex(uint8_t raw_type) {
  return IsExpandedDoorType(raw_type) ? static_cast<uint8_t>(raw_type - 0x80)
                                      : 0;
}

/** @brief Zero-based OOSD table index for an expanded DoorType. */
constexpr uint8_t ExpandedDoorIndex(DoorType type) {
  return ExpandedDoorIndex(static_cast<uint8_t>(type));
}

/** @brief Return true for terminal exits that do not pair with another room. */
constexpr bool IsExitDoorType(DoorType type) {
  switch (type) {
    case DoorType::FancyDungeonExit:
    case DoorType::FancyDungeonExitLower:
    case DoorType::CaveExit:
    case DoorType::LitCaveExitLower:
    case DoorType::ExitLower:
    case DoorType::UnusedCaveExit:
    case DoorType::BombableCaveExit:
    case DoorType::WaterfallDoor:
    case DoorType::ExitMarker:
      return true;
    default:
      return false;
  }
}

/** @brief Return true for exits, delegating expanded door types when resolved. */
constexpr bool IsExitDoorType(DoorType type, DoorType expanded_base_behavior) {
  if (IsExpandedDoorType(type)) {
    return IsExitDoorType(expanded_base_behavior);
  }
  return IsExitDoorType(type);
}

// These records only set room-transition metadata. East/west exit markers
// have a distinct native draw path and must still be inspected for tiles.
constexpr bool IsNonvisualDoorMarker(DoorType type, DoorDirection direction) {
  return type == DoorType::DungeonSwapMarker ||
         type == DoorType::LayerSwapMarker ||
         (type == DoorType::ExitMarker && (direction == DoorDirection::North ||
                                           direction == DoorDirection::South));
}

/** @brief Return true when a door can represent an adjacent-room connection. */
constexpr bool IsRoomConnectionDoorType(DoorType type) {
  if (IsExitDoorType(type)) {
    return false;
  }
  return type != DoorType::DungeonSwapMarker &&
         type != DoorType::LayerSwapMarker;
}

/** @brief Connection check delegating expanded types to resolved base behavior. */
constexpr bool IsRoomConnectionDoorType(DoorType type,
                                        DoorType expanded_base_behavior) {
  if (IsExpandedDoorType(type)) {
    return IsRoomConnectionDoorType(expanded_base_behavior);
  }
  return IsRoomConnectionDoorType(type);
}

// Read the live slot in either Room::Door or DungeonDesignDoor form. An exit
// uses its frame's aperture and layer, but never reaches the next grid room.
// Keep malformed stacks visible to the duplicate and seam checks.
template <typename Door, typename Doors>
constexpr bool IsPairedExitSlot(const Door& door, const Doors& doors) {
  const auto type = static_cast<DoorType>(door.type);
  if (type != DoorType::NormalDoor && type != DoorType::NormalDoorLower &&
      type != DoorType::ExitMarker)
    return false;
  int count = 0;
  bool paired = false;
  for (const auto& record : doors) {
    if (door.position != record.position || door.direction != record.direction)
      continue;
    ++count;
    paired |= IsExitMarkerPair(type, static_cast<DoorType>(record.type));
  }
  return count == 2 && paired;
}

template <typename Door, typename Doors>
constexpr bool IsRoomConnectionDoor(const Door& door, const Doors& doors) {
  return IsRoomConnectionDoorType(static_cast<DoorType>(door.type)) &&
         !IsPairedExitSlot(door, doors);
}

/**
 * @brief Convert raw type byte to DoorType enum
 * @param raw_type Upper nibble of byte2 (already shifted)
 */
constexpr DoorType DoorTypeFromRaw(uint8_t raw_type) {
  return static_cast<DoorType>(raw_type);
}

/**
 * @brief Convert raw direction byte to DoorDirection enum
 * @param raw_dir Lower nibble of byte2
 */
constexpr DoorDirection DoorDirectionFromRaw(uint8_t raw_dir) {
  return static_cast<DoorDirection>(raw_dir & 0x03);
}

/**
 * @brief Get supported door types suitable for editor placement controls.
 *
 * The ROM tables contain additional entries explicitly identified as unused
 * or glitchy. Those values remain available through raw-type editing, but are
 * intentionally excluded from the primary placement UI.
 */
constexpr std::array<DoorType, 32> GetPlaceableDoorTypes() {
  return {{
      DoorType::NormalDoor,
      DoorType::NormalDoorLower,
      DoorType::ExitLower,
      DoorType::WaterfallDoor,
      DoorType::FancyDungeonExit,
      DoorType::FancyDungeonExitLower,
      DoorType::CaveExit,
      DoorType::LitCaveExitLower,
      DoorType::ExitMarker,
      DoorType::DungeonSwapMarker,
      DoorType::LayerSwapMarker,
      DoorType::DoubleSidedShutter,
      DoorType::EyeWatchDoor,
      DoorType::SmallKeyDoor,
      DoorType::BigKeyDoor,
      DoorType::SmallKeyStairsUp,
      DoorType::SmallKeyStairsDown,
      DoorType::SmallKeyStairsUpLower,
      DoorType::SmallKeyStairsDownLower,
      DoorType::DashWall,
      DoorType::BombableCaveExit,
      DoorType::UnopenableBigKeyDoor,
      DoorType::BombableDoor,
      DoorType::ExplodingWall,
      DoorType::CurtainDoor,
      DoorType::BottomSidedShutter,
      DoorType::TopSidedShutter,
      DoorType::NormalDoorOneSidedShutter,
      DoorType::DoubleSidedShutterLower,
      DoorType::ExplicitRoomDoor,
      DoorType::BottomShutterLower,
      DoorType::TopShutterLower,
  }};
}

// Compatibility alias for callers that used the former 20-item UI subset.
constexpr std::array<DoorType, 32> GetAllDoorTypes() {
  return GetPlaceableDoorTypes();
}

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_DOOR_TYPES_H
