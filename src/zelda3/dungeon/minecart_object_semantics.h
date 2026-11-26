#ifndef YAZE_ZELDA3_DUNGEON_MINECART_OBJECT_SEMANTICS_H_
#define YAZE_ZELDA3_DUNGEON_MINECART_OBJECT_SEMANTICS_H_

#include <cstdint>

namespace yaze::zelda3 {

// Directional port bitmask for minecart track tiles and visual track objects.
enum MinecartDirMask : uint8_t {
  kMinecartDirNone = 0,
  kMinecartDirNorth = 1 << 0,
  kMinecartDirSouth = 1 << 1,
  kMinecartDirWest = 1 << 2,
  kMinecartDirEast = 1 << 3,
  kMinecartDirAll = kMinecartDirNorth | kMinecartDirSouth | kMinecartDirWest |
      kMinecartDirEast,
};

inline uint8_t OppositeMinecartDir(uint8_t dir) {
  switch (dir) {
    case kMinecartDirNorth:
      return kMinecartDirSouth;
    case kMinecartDirSouth:
      return kMinecartDirNorth;
    case kMinecartDirWest:
      return kMinecartDirEast;
    case kMinecartDirEast:
      return kMinecartDirWest;
    default:
      return kMinecartDirNone;
  }
}

inline const char* MinecartDirName(uint8_t dir) {
  switch (dir) {
    case kMinecartDirNorth:
      return "north";
    case kMinecartDirSouth:
      return "south";
    case kMinecartDirWest:
      return "west";
    case kMinecartDirEast:
      return "east";
    default:
      return "unknown";
  }
}

// Oracle overloads canonical dungeon object 0x31's size nibble as a custom
// graphics subtype. Slots 13 and 15 are decorations, not minecart rails.
inline bool IsMinecartTrackGraphicsSubtype(int object_id, int subtype) {
  if (object_id != 0x31) {
    return true;
  }
  return subtype >= 0 && (subtype <= 12 || subtype == 14);
}

// Oracle custom object 0x32 subtypes 0x03..0x0A are floor/pit T-junctions
// (FloorTN..FloorTW = 3..6, PitTN..PitTW = 7..10).
inline bool IsMinecartTJunctionObject(int object_id, int subtype) {
  return object_id == 0x32 && subtype >= 3 && subtype <= 10;
}

// Oracle resizable straight track objects ($57-$5A in minecart_track_objects.asm):
//   0x57: horizontal straight pit track   (stamps 0xB0)
//   0x58: vertical straight pit track     (stamps 0xB1)
//   0x59: horizontal straight floor track (stamps 0xB0)
//   0x5A: vertical straight floor track   (stamps 0xB1)
inline bool IsResizableMinecartTrackObject(int object_id) {
  return object_id >= 0x57 && object_id <= 0x5A;
}

inline bool IsResizableHorizontalMinecartTrack(int object_id) {
  return object_id == 0x57 || object_id == 0x59;
}

inline bool IsResizableVerticalMinecartTrack(int object_id) {
  return object_id == 0x58 || object_id == 0x5A;
}

inline bool IsMinecartTrackVisualObject(int object_id, int subtype,
                                        int track_object_id = 0x31) {
  if (object_id == track_object_id) {
    return IsMinecartTrackGraphicsSubtype(track_object_id, subtype);
  }
  return IsMinecartTJunctionObject(object_id, subtype) ||
         IsResizableMinecartTrackObject(object_id);
}

// Directional port mask for a visual track object (0x31, 0x32 T-junctions,
// 0x57-0x5A resizable tracks, or a custom overridden track_object_id).
inline uint8_t MinecartTrackVisualDirMask(int object_id, int subtype,
                                          int track_object_id = 0x31) {
  if (object_id == 0x31 && track_object_id == 0x31) {
    switch (subtype) {
      case 0:  // track_LR (pit)
      case 7:  // track_floor_LR
        return kMinecartDirWest | kMinecartDirEast;
      case 1:  // track_UD (pit)
      case 6:  // track_floor_UD
        return kMinecartDirNorth | kMinecartDirSouth;
      case 2:  // track_corner_TL (pit)
      case 8:  // track_floor_corner_TL
        return kMinecartDirSouth | kMinecartDirEast;
      case 3:  // track_corner_TR (pit)
      case 9:  // track_floor_corner_TR
        return kMinecartDirSouth | kMinecartDirWest;
      case 4:   // track_corner_BL (pit)
      case 10:  // track_floor_corner_BL
        return kMinecartDirNorth | kMinecartDirEast;
      case 5:   // track_corner_BR (pit)
      case 11:  // track_floor_corner_BR
        return kMinecartDirNorth | kMinecartDirWest;
      case 12:  // track_floor_any
      case 14:  // track_any
        return kMinecartDirAll;
      default:
        return kMinecartDirNone;
    }
  }
  if (object_id == track_object_id) {
    return kMinecartDirAll;
  }
  if (object_id == 0x32) {
    switch (subtype) {
      case 3:  // FloorTN (stem North -> open N, W, E)
      case 7:  // PitTN
        return kMinecartDirNorth | kMinecartDirWest | kMinecartDirEast;
      case 4:  // FloorTS (stem South -> open S, W, E)
      case 8:  // PitTS
        return kMinecartDirSouth | kMinecartDirWest | kMinecartDirEast;
      case 5:  // FloorTE (stem East -> open N, S, E)
      case 9:  // PitTE
        return kMinecartDirNorth | kMinecartDirSouth | kMinecartDirEast;
      case 6:   // FloorTW (stem West -> open N, S, W)
      case 10:  // PitTW
        return kMinecartDirNorth | kMinecartDirSouth | kMinecartDirWest;
      default:
        return kMinecartDirNone;
    }
  }
  if (IsResizableHorizontalMinecartTrack(object_id)) {
    return kMinecartDirWest | kMinecartDirEast;
  }
  if (IsResizableVerticalMinecartTrack(object_id)) {
    return kMinecartDirNorth | kMinecartDirSouth;
  }
  return kMinecartDirNone;
}

// Directional port mask for an Oracle minecart custom collision tile
// ($B0-$BE, $D0-$D3). Stop tiles expose only their departure direction (their
// bumper side is closed). Switch tiles expose the union of both switch states.
inline uint8_t MinecartCollisionTileDirMask(uint8_t tile) {
  switch (tile) {
    case 0xB0:  // HorizStraight
      return kMinecartDirWest | kMinecartDirEast;
    case 0xB1:  // VertStraight
      return kMinecartDirNorth | kMinecartDirSouth;
    case 0xB2:  // CornerTL (exits S, E)
      return kMinecartDirSouth | kMinecartDirEast;
    case 0xB3:  // CornerBL (exits N, E)
      return kMinecartDirNorth | kMinecartDirEast;
    case 0xB4:  // CornerTR (exits S, W)
      return kMinecartDirSouth | kMinecartDirWest;
    case 0xB5:  // CornerBR (exits N, W)
      return kMinecartDirNorth | kMinecartDirWest;
    case 0xB6:  // Intersection
      return kMinecartDirAll;
    case 0xB7:  // StopNorth (bumper N, departs S)
      return kMinecartDirSouth;
    case 0xB8:  // StopSouth (bumper S, departs N)
      return kMinecartDirNorth;
    case 0xB9:  // StopWest (bumper W, departs E)
      return kMinecartDirEast;
    case 0xBA:  // StopEast (bumper E, departs W)
      return kMinecartDirWest;
    case 0xBB:  // TJuncNorth (closed N -> open S, W, E)
      return kMinecartDirSouth | kMinecartDirWest | kMinecartDirEast;
    case 0xBC:  // TJuncSouth (closed S -> open N, W, E)
      return kMinecartDirNorth | kMinecartDirWest | kMinecartDirEast;
    case 0xBD:  // TJuncEast (closed E -> open N, S, W)
      return kMinecartDirNorth | kMinecartDirSouth | kMinecartDirWest;
    case 0xBE:  // TJuncWest (closed W -> open N, S, E)
      return kMinecartDirNorth | kMinecartDirSouth | kMinecartDirEast;
    case 0xD0:  // SwitchTL (TL {S,E} <-> TR {S,W})
      return kMinecartDirSouth | kMinecartDirWest | kMinecartDirEast;
    case 0xD1:  // SwitchBL (BL {N,E} <-> TL {S,E})
      return kMinecartDirNorth | kMinecartDirSouth | kMinecartDirEast;
    case 0xD2:  // SwitchTR (TR {S,W} <-> BR {N,W})
      return kMinecartDirNorth | kMinecartDirSouth | kMinecartDirWest;
    case 0xD3:  // SwitchBR (BR {N,W} <-> BL {N,E})
      return kMinecartDirNorth | kMinecartDirWest | kMinecartDirEast;
    default:
      return kMinecartDirNone;
  }
}

// Bumper direction of a stop tile ($B7 N, $B8 S, $B9 W, $BA E).
inline uint8_t MinecartStopBumperDir(uint8_t stop_tile) {
  switch (stop_tile) {
    case 0xB7:
      return kMinecartDirNorth;
    case 0xB8:
      return kMinecartDirSouth;
    case 0xB9:
      return kMinecartDirWest;
    case 0xBA:
      return kMinecartDirEast;
    default:
      return kMinecartDirNone;
  }
}

// Matching stop tile required to cap a dead-end facing `bumper_dir`.
inline uint8_t MinecartStopTileForBumperDir(uint8_t bumper_dir) {
  switch (bumper_dir) {
    case kMinecartDirNorth:
      return 0xB7;  // StopNorth
    case kMinecartDirSouth:
      return 0xB8;  // StopSouth
    case kMinecartDirWest:
      return 0xB9;  // StopWest
    case kMinecartDirEast:
      return 0xBA;  // StopEast
    default:
      return 0x00;
  }
}

// True when a dungeon TILEATTR / collision byte represents a solid wall, block,
// statue, boulder, peg, torch, chest, or closed door capable of visually
// backing a minecart stop tile.
inline bool IsSolidMinecartBumperTileAttribute(uint8_t attr) {
  if (attr >= 0x01 && attr <= 0x04)
    return true;  // Solid wall / collision
  if (attr >= 0x10 && attr <= 0x13)
    return true;  // Diagonal wall slopes
  if (attr >= 0x18 && attr <= 0x1B)
    return true;  // Diagonal wall slopes
  if (attr == 0x26 || attr == 0x27)
    return true;  // Solid block / statue / brazier
  if (attr == 0x42 || attr == 0x43)
    return true;  // Gravestone / pillar
  if (attr == 0x52 || attr == 0x53 || (attr >= 0x55 && attr <= 0x5D)) {
    return true;  // Rocks, boulders, chests, big key locks
  }
  if (attr == 0x66 || attr == 0x67)
    return true;  // Crystal pegs
  if (attr >= 0x70 && attr <= 0x7F)
    return true;  // Pots, pegs, push blocks
  if (attr >= 0xC0 && attr <= 0xCF)
    return true;  // Torches
  if (attr >= 0xF0)
    return true;  // Closed / locked doors
  return false;
}

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_MINECART_OBJECT_SEMANTICS_H_
