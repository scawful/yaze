#include "zelda3/dungeon/track_collision_generator.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "core/features.h"
#include "rom/snes.h"
#include "rom/write_fence.h"
#include "util/macro.h"
#include "zelda3/dungeon/dimension_service.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze {
namespace zelda3 {

namespace {

constexpr int kGridSize = 64;
constexpr int kCollisionMapTiles = kGridSize * kGridSize;
constexpr uint16_t kCollisionSingleTileMarker = 0xF0F0;
constexpr uint16_t kCollisionEndMarker = 0xFFFF;
constexpr int kFallbackTrackFootprintWidthTiles = 2;
constexpr int kFallbackTrackFootprintHeightTiles = 2;

struct CollisionBlob {
  int room_id = 0;
  uint32_t start = 0;
  uint32_t end = 0;
};

// The same offset may occur in multiple records. Keep each payload position
// so repainting including an explicit floor tile preserves the source layout.
struct CollisionCellPosition {
  size_t offset;
  size_t pc;
};

absl::StatusOr<uint32_t> FindCollisionBlobEnd(
    const std::vector<uint8_t>& data, uint32_t start, size_t safe_end,
    int room_id, std::vector<CollisionCellPosition>* cells) {
  size_t cursor = start;
  bool single_mode = false;

  while (cursor + 1 < safe_end) {
    const uint16_t value = data[cursor] | (data[cursor + 1] << 8);
    cursor += 2;
    if (value == kCollisionEndMarker) {
      return static_cast<uint32_t>(cursor);
    }
    if (value == kCollisionSingleTileMarker) {
      single_mode = true;
      continue;
    }

    if (single_mode) {
      if (cursor >= safe_end) {
        break;
      }
      if (cells != nullptr && value < kCollisionMapTiles) {
        cells->push_back({value, cursor});
      }
      ++cursor;
      continue;
    }

    if (cursor + 1 >= safe_end) {
      break;
    }
    const size_t width = data[cursor];
    const size_t height = data[cursor + 1];
    cursor += 2;
    const size_t payload_size = width * height;
    if (payload_size > safe_end - cursor) {
      break;
    }
    if (cells != nullptr) {
      for (size_t y = 0; y < height; ++y) {
        for (size_t x = 0; x < width; ++x) {
          const size_t offset = value + y * kGridSize + x;
          if (offset < kCollisionMapTiles) {
            cells->push_back({offset, cursor + y * width + x});
          }
        }
      }
    }
    cursor += payload_size;
  }

  return absl::FailedPreconditionError(absl::StrFormat(
      "Custom collision data for room 0x%02X is unterminated before "
      "WaterFill reserved region",
      room_id));
}

bool BlobsOverlap(const CollisionBlob& lhs, const CollisionBlob& rhs) {
  return lhs.start < rhs.end && rhs.start < lhs.end;
}

// Rectangles can carry mixed tile values. Cover only explicit cells, so a
// cleared cell still inherits the room floor after the ROM is reopened.
std::vector<uint8_t> EncodeCompactCollision(const CustomCollisionMap& map) {
  std::bitset<kCollisionMapTiles> remaining;
  for (int i = 0; i < kCollisionMapTiles; ++i) {
    remaining.set(i, map.HasOverride(i));
  }
  std::vector<uint8_t> rectangles, singles;
  for (int i = 0; i < kCollisionMapTiles; ++i) {
    if (!remaining[i])
      continue;
    const int x = i % kGridSize;
    int width = 1;
    while (x + width < kGridSize && remaining[i + width])
      ++width;
    int height = 1;
    while (i / kGridSize + height < kGridSize) {
      const int next = i + height * kGridSize;
      int run = 0;
      while (run < width && remaining[next + run])
        ++run;
      if (run != width)
        break;
      ++height;
    }
    // Three singles cost nine bytes; their rectangle costs seven.
    if (width * height < 3) {
      singles.insert(singles.end(),
                     {static_cast<uint8_t>(i), static_cast<uint8_t>(i >> 8),
                      map.tiles[i]});
      remaining.reset(i);
      continue;
    }
    rectangles.insert(
        rectangles.end(),
        {static_cast<uint8_t>(i), static_cast<uint8_t>(i >> 8),
         static_cast<uint8_t>(width), static_cast<uint8_t>(height)});
    for (int row = 0; row < height; ++row) {
      const int start = i + row * kGridSize;
      for (int col = 0; col < width; ++col) {
        rectangles.push_back(map.tiles[start + col]);
        remaining.reset(start + col);
      }
    }
  }
  if (!singles.empty()) {
    rectangles.insert(rectangles.end(), {0xF0, 0xF0});
    rectangles.insert(rectangles.end(), singles.begin(), singles.end());
  }
  rectangles.insert(rectangles.end(), {0xFF, 0xFF});
  return rectangles;
}

// Map corner type to its switch equivalent for promotion.
TrackTileType PromoteCornerToSwitch(TrackTileType corner) {
  switch (corner) {
    case TrackTileType::CornerTL:
      return TrackTileType::SwitchTL;
    case TrackTileType::CornerBL:
      return TrackTileType::SwitchBL;
    case TrackTileType::CornerTR:
      return TrackTileType::SwitchTR;
    case TrackTileType::CornerBR:
      return TrackTileType::SwitchBR;
    default:
      return corner;
  }
}

bool IsCornerTile(uint8_t tile) {
  return tile >= 0xB2 && tile <= 0xB5;
}

// Classify a tile based on its 4-neighbor connectivity.
//
// The algorithm: for each occupied tile in the grid, check which of the
// 4 cardinal neighbors are also occupied. The pattern of neighbors uniquely
// determines the tile type:
//   - 1 neighbor (endpoint) → stop tile, direction based on which neighbor
//   - 2 neighbors (line or corner) → straight or corner
//   - 3 neighbors → T-junction
//   - 4 neighbors → intersection
uint8_t ClassifyTile(bool up, bool down, bool left, bool right) {
  int count = (up ? 1 : 0) + (down ? 1 : 0) + (left ? 1 : 0) + (right ? 1 : 0);

  if (count == 0) {
    // Isolated tile — treat as intersection (shouldn't happen in practice)
    return static_cast<uint8_t>(TrackTileType::Intersection);
  }

  if (count == 1) {
    // Endpoint → stop tile. Direction is where the neighbor IS, because
    // the cart arrives from that direction and will depart back that way.
    if (down)
      return static_cast<uint8_t>(TrackTileType::StopNorth);
    if (up)
      return static_cast<uint8_t>(TrackTileType::StopSouth);
    if (right)
      return static_cast<uint8_t>(TrackTileType::StopWest);
    if (left)
      return static_cast<uint8_t>(TrackTileType::StopEast);
  }

  if (count == 2) {
    // Two neighbors — either a straight line or a corner
    if (left && right)
      return static_cast<uint8_t>(TrackTileType::HorizStraight);
    if (up && down)
      return static_cast<uint8_t>(TrackTileType::VertStraight);
    if (down && right)
      return static_cast<uint8_t>(TrackTileType::CornerTL);
    if (up && right)
      return static_cast<uint8_t>(TrackTileType::CornerBL);
    if (down && left)
      return static_cast<uint8_t>(TrackTileType::CornerTR);
    if (up && left)
      return static_cast<uint8_t>(TrackTileType::CornerBR);
  }

  if (count == 3) {
    // Oracle names T junctions for the CLOSED side. Its minecart input and
    // default-direction tables turn away from that edge (e.g. $BB blocks north).
    if (!up)
      return static_cast<uint8_t>(TrackTileType::TJuncNorth);
    if (!down)
      return static_cast<uint8_t>(TrackTileType::TJuncSouth);
    if (!left)
      return static_cast<uint8_t>(TrackTileType::TJuncWest);
    if (!right)
      return static_cast<uint8_t>(TrackTileType::TJuncEast);
  }

  // count == 4: full intersection
  return static_cast<uint8_t>(TrackTileType::Intersection);
}

// Get the tile label character for ASCII visualization.
char TileToChar(uint8_t tile) {
  switch (tile) {
    case 0xB0:
      return '-';  // horiz straight
    case 0xB1:
      return '|';  // vert straight
    case 0xB2:
      return '/';  // corner TL (down+right)
    case 0xB3:
      return '\\';  // corner BL (up+right)
    case 0xB4:
      return '\\';  // corner TR (down+left)
    case 0xB5:
      return '/';  // corner BR (up+left)
    case 0xB6:
      return '+';  // intersection
    case 0xB7:
      return 'N';  // stop north
    case 0xB8:
      return 'S';  // stop south
    case 0xB9:
      return 'W';  // stop west
    case 0xBA:
      return 'E';  // stop east
    case 0xBB:
      return 'T';  // T-junc north
    case 0xBC:
      return 'T';  // T-junc south
    case 0xBD:
      return 'T';  // T-junc east
    case 0xBE:
      return 'T';  // T-junc west
    case 0xD0:
      return '@';  // switch TL
    case 0xD1:
      return '@';  // switch BL
    case 0xD2:
      return '@';  // switch TR
    case 0xD3:
      return '@';  // switch BR
    default:
      return '.';
  }
}

DimensionService::DimensionResult ResolveTrackObjectDimensions(
    const RoomObject& obj, const GeneratorOptions& options,
    const DimensionService& dimension_service) {
  auto dims = dimension_service.GetDimensions(obj);

  // Object 0x31's size byte selects a custom-object subtype; it is not a
  // vanilla width/height nibble. Without project custom-object geometry,
  // DimensionService falls through to that vanilla interpretation and gives
  // non-zero subtypes incorrect variable-width footprints. Oracle's track
  // assets are all authored as 2x2 pieces, so use that canonical footprint in
  // the project-free CLI path. Configured non-0x31 track IDs continue to use
  // DimensionService normally.
  const bool is_canonical_oos_track =
      obj.id_ == 0x31 &&
      obj.id_ == static_cast<int16_t>(options.track_object_id);
  if (is_canonical_oos_track &&
      !core::FeatureFlags::get().kEnableCustomObjects) {
    dims.offset_x_tiles = 0;
    dims.offset_y_tiles = 0;
    dims.width_tiles = kFallbackTrackFootprintWidthTiles;
    dims.height_tiles = kFallbackTrackFootprintHeightTiles;
    return dims;
  }

  // Also recover when custom objects are enabled but a configured subtype has
  // no loaded payload and therefore measures as the 1x1 fallback.
  if (is_canonical_oos_track && dims.offset_x_tiles == 0 &&
      dims.offset_y_tiles == 0 && dims.width_tiles == 1 &&
      dims.height_tiles == 1) {
    dims.width_tiles = kFallbackTrackFootprintWidthTiles;
    dims.height_tiles = kFallbackTrackFootprintHeightTiles;
  }

  return dims;
}

struct CanonicalRailStamp {
  int x;
  int y;
  int layer;
  uint8_t value;

  bool operator==(const CanonicalRailStamp&) const = default;
  bool operator<(const CanonicalRailStamp& other) const {
    return std::tie(x, y, layer, value) <
           std::tie(other.x, other.y, other.layer, other.value);
  }
};

std::vector<CanonicalRailStamp> CanonicalRailStamps(
    std::span<const RoomObject> objects) {
  // Semantic identity only: corner/crossing values identify changed geometry
  // for explicit refusal below; they do not establish a four-cell stencil.
  // Oracle artwork variants share behavior; subtype is not a size nibble.
  static constexpr std::array<uint8_t, 16> kBehavior = {
      0xB0, 0xB1, 0xB2, 0xB4, 0xB3, 0xB5, 0xB1, 0xB0,
      0xB2, 0xB4, 0xB3, 0xB5, 0xB6, 0x00, 0xB6, 0x00};
  std::vector<CanonicalRailStamp> stamps;
  for (const auto& object : objects) {
    const size_t subtype = object.size_ & 0x1F;
    if (object.id_ != 0x31 || subtype >= kBehavior.size() ||
        kBehavior[subtype] == 0) {
      continue;
    }
    stamps.push_back(
        {object.x_, object.y_, object.GetLayerValue(), kBehavior[subtype]});
  }
  std::sort(stamps.begin(), stamps.end());
  return stamps;
}

bool HasValidRailFootprint(const CanonicalRailStamp& stamp) {
  return stamp.layer == 0 && stamp.x >= 0 && stamp.y >= 0 &&
         stamp.x <= kGridSize - 2 && stamp.y <= kGridSize - 2;
}

struct CanonicalRailGrid {
  std::array<uint8_t, kGridSize * kGridSize> values{};
  std::bitset<kGridSize * kGridSize> conflicts;
};

CanonicalRailGrid BuildCanonicalRailGrid(
    const std::vector<CanonicalRailStamp>& stamps) {
  CanonicalRailGrid grid;
  for (const auto& stamp : stamps) {
    // Unchanged unsupported geometry does not block unrelated object edits.
    if (!HasValidRailFootprint(stamp)) {
      continue;
    }
    for (int dy = 0; dy < 2; ++dy) {
      for (int dx = 0; dx < 2; ++dx) {
        const size_t offset = (stamp.y + dy) * kGridSize + stamp.x + dx;
        if (grid.values[offset] != 0 && grid.values[offset] != stamp.value) {
          grid.conflicts.set(offset);
        }
        grid.values[offset] = stamp.value;
      }
    }
  }
  return grid;
}

bool IsOrdinaryRail(uint8_t value) {
  return value >= 0xB0 && value <= 0xB6;
}

bool IsProtectedRailBehavior(uint8_t value) {
  return (value >= 0xB7 && value <= 0xBE) || (value >= 0xD0 && value <= 0xD3);
}

}  // namespace

absl::StatusOr<MinecartTrackCollisionEdit> SynchronizeMinecartTrackCollision(
    std::span<const RoomObject> before_objects,
    std::span<const RoomObject> after_objects,
    const CustomCollisionMap& before_collision,
    const MinecartTrackCollisionOwnership& before_ownership) {
  MinecartTrackCollisionEdit result{before_collision, before_ownership};
  const auto before_stamps = CanonicalRailStamps(before_objects);
  const auto after_stamps = CanonicalRailStamps(after_objects);
  std::vector<CanonicalRailStamp> changed;
  std::set_symmetric_difference(before_stamps.begin(), before_stamps.end(),
                                after_stamps.begin(), after_stamps.end(),
                                std::back_inserter(changed));
  if (changed.empty()) {
    return result;
  }

  std::bitset<kGridSize * kGridSize> touched;
  for (const auto& stamp : changed) {
    if (stamp.value != 0xB0 && stamp.value != 0xB1) {
      return absl::FailedPreconditionError(
          "Automatic rail collision supports straight pieces only; use the "
          "rail behavior tools for corners and crossings");
    }
    if (!HasValidRailFootprint(stamp)) {
      return absl::FailedPreconditionError(
          "Automatic rail collision requires upper-layer 16 pixel pieces "
          "fully inside the room");
    }
    for (int dy = 0; dy < 2; ++dy) {
      for (int dx = 0; dx < 2; ++dx) {
        touched.set((stamp.y + dy) * kGridSize + stamp.x + dx);
      }
    }
  }
  const auto before_grid = BuildCanonicalRailGrid(before_stamps);
  const auto after_grid = BuildCanonicalRailGrid(after_stamps);
  for (size_t offset = 0; offset < before_collision.tiles.size(); ++offset) {
    if (!touched.test(offset)) {
      continue;
    }
    if (before_grid.conflicts.test(offset) ||
        after_grid.conflicts.test(offset)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Conflicting rail shapes overlap collision cell %zu", offset));
    }
    if (before_grid.values[offset] == after_grid.values[offset]) {
      continue;
    }

    const uint8_t desired = after_grid.values[offset];
    auto owner = result.ownership.find(offset);
    if (owner != result.ownership.end()) {
      if (before_collision.tiles[offset] != owner->second.generated_value ||
          !before_collision.HasOverride(offset)) {
        // A manual edit invalidates ownership; never restore over that edit.
        result.ownership.erase(owner);
      } else if (desired == 0) {
        result.collision.tiles[offset] = owner->second.baseline_value;
        result.collision.overrides.set(offset, owner->second.baseline_override);
        result.ownership.erase(owner);
        continue;
      } else {
        result.collision.SetOverride(offset, desired);
        owner->second.generated_value = desired;
        continue;
      }
    }
    if (desired == 0) {
      continue;  // Existing authored rails have no session ownership.
    }
    const uint8_t current = before_collision.tiles[offset];
    if (IsProtectedRailBehavior(current)) {
      continue;
    }
    if (before_collision.HasOverride(offset) && current != 0 &&
        !IsOrdinaryRail(current)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Other collision occupies rail cell %zu; edit collision explicitly",
          offset));
    }
    if (current == desired && before_collision.HasOverride(offset)) {
      continue;  // Do not adopt a matching authored rail.
    }
    result.ownership[offset] = {before_collision.overrides.test(offset),
                                current, desired};
    result.collision.SetOverride(offset, desired);
  }
  return result;
}

absl::StatusOr<TrackCollisionResult> GenerateTrackCollision(
    Room* room, const GeneratorOptions& options) {
  if (!room) {
    return absl::InvalidArgumentError("Room pointer is null");
  }

  // An empty object list can be a valid unsaved edit. The explicit loaded flag
  // is the only safe authority for deciding whether ROM data must be parsed.
  room->EnsureObjectsLoaded();

  TrackCollisionResult result;
  result.room_id = room->id();
  result.collision_map.tiles.fill(0);

  // Step 1: Build occupancy grid from rail objects.
  // Rail objects (ID 0x31) have coordinates in the room's tile space.
  // RoomObject x_ and y_ are in tile coordinates (each tile = 8 pixels).
  // The collision grid is 64x64 (covering 512x512 pixels = full room).
  std::array<bool, kGridSize * kGridSize> occupied{};
  auto& dimension_service = DimensionService::Get();

  for (const auto& obj : room->GetTileObjects()) {
    if (obj.id_ != static_cast<int16_t>(options.track_object_id)) {
      continue;
    }
    const int subtype = obj.size_ & 0x1F;
    if (!IsMinecartTrackGraphicsSubtype(options.track_object_id, subtype)) {
      continue;
    }

    const auto dims =
        ResolveTrackObjectDimensions(obj, options, dimension_service);
    int base_x = obj.x_ + dims.offset_x_tiles;
    int base_y = obj.y_ + dims.offset_y_tiles;
    int w = std::max(1, dims.width_tiles);
    int h = std::max(1, dims.height_tiles);

    for (int dy = 0; dy < h; ++dy) {
      for (int dx = 0; dx < w; ++dx) {
        int gx = base_x + dx;
        int gy = base_y + dy;
        if (gx >= 0 && gx < kGridSize && gy >= 0 && gy < kGridSize) {
          occupied[gy * kGridSize + gx] = true;
        }
      }
    }
  }

  // Step 2: Classify each occupied tile by neighbor connectivity.
  for (int y = 0; y < kGridSize; ++y) {
    for (int x = 0; x < kGridSize; ++x) {
      if (!occupied[y * kGridSize + x])
        continue;

      bool up = (y > 0) && occupied[(y - 1) * kGridSize + x];
      bool down = (y < kGridSize - 1) && occupied[(y + 1) * kGridSize + x];
      bool left = (x > 0) && occupied[y * kGridSize + (x - 1)];
      bool right = (x < kGridSize - 1) && occupied[y * kGridSize + (x + 1)];

      uint8_t tile = ClassifyTile(up, down, left, right);
      result.collision_map.tiles[y * kGridSize + x] = tile;
      result.tiles_generated++;

      if (tile >= 0xB7 && tile <= 0xBA)
        result.stop_count++;
      if (tile >= 0xB2 && tile <= 0xB5)
        result.corner_count++;
    }
  }

  // Step 3: Apply switch promotions.
  for (const auto& [sx, sy] : options.switch_promotions) {
    if (sx < 0 || sx >= kGridSize || sy < 0 || sy >= kGridSize)
      continue;
    size_t idx = sy * kGridSize + sx;
    uint8_t tile = result.collision_map.tiles[idx];
    if (IsCornerTile(tile)) {
      result.collision_map.tiles[idx] = static_cast<uint8_t>(
          PromoteCornerToSwitch(static_cast<TrackTileType>(tile)));
      result.corner_count--;
      result.switch_count++;
    }
  }

  // Step 4: Apply manual stop overrides.
  for (const auto& [ox, oy, otype] : options.stop_overrides) {
    if (ox < 0 || ox >= kGridSize || oy < 0 || oy >= kGridSize)
      continue;
    size_t idx = oy * kGridSize + ox;
    if (result.collision_map.tiles[idx] != 0) {
      result.collision_map.tiles[idx] = static_cast<uint8_t>(otype);
    }
  }

  result.collision_map.has_data = (result.tiles_generated > 0);
  result.ascii_visualization = VisualizeCollisionMap(result.collision_map);

  return result;
}

absl::Status WriteTrackCollision(Rom* rom, int room_id,
                                 const CustomCollisionMap& map) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  const auto& data = rom->vector();
  if (data.empty()) {
    return absl::FailedPreconditionError("ROM vector is empty");
  }
  const int room_count = ResolveRoomCount(data);
  if (room_id < 0 || room_id >= room_count) {
    return absl::OutOfRangeError("Room ID out of range");
  }

  const int ptrs_size = room_count * 3;
  if (kCustomCollisionRoomPointers + ptrs_size >
      static_cast<int>(data.size())) {
    return absl::FailedPreconditionError(
        "Custom collision pointer table not present in this ROM");
  }
  if (kCustomCollisionDataPosition >= static_cast<int>(data.size())) {
    return absl::FailedPreconditionError(
        "Custom collision data region not present in this ROM");
  }
  if (kCustomCollisionDataSoftEnd > static_cast<int>(data.size())) {
    return absl::FailedPreconditionError(
        "Custom collision data region truncated (ROM too small)");
  }

  // Save-time guardrails: only allow writes to the collision pointer table and
  // collision data bank (excluding the reserved WaterFill tail region).
  yaze::rom::WriteFence fence;
  RETURN_IF_ERROR(fence.Allow(
      static_cast<uint32_t>(kCustomCollisionRoomPointers),
      static_cast<uint32_t>(kCustomCollisionRoomPointers + ptrs_size),
      "CustomCollisionPointers"));
  RETURN_IF_ERROR(
      fence.Allow(static_cast<uint32_t>(kCustomCollisionDataPosition),
                  static_cast<uint32_t>(kCustomCollisionDataSoftEnd),
                  "CustomCollisionData"));
  yaze::rom::ScopedWriteFence scope(rom, &fence);

  // Preserve sparse F0F0 semantics for ordinary track maps (only HasOverride
  // cells). Use the fixed 4102-byte full rectangle only when every cell is an
  // explicit override, so prison65's all-4096 maps fit without turning absent
  // cells into floor zeros on smaller maps.
  std::vector<uint8_t> encoded;
  if (IsFullyExplicitCollisionMap(map)) {
    encoded = EncodeExplicitFullCollisionRectangle(map);
  } else {
    encoded.push_back(0xF0);
    encoded.push_back(0xF0);
    for (int y = 0; y < kGridSize; ++y) {
      for (int x = 0; x < kGridSize; ++x) {
        const int index = y * kGridSize + x;
        if (!map.HasOverride(index)) {
          continue;
        }
        const uint8_t tile = map.tiles[index];
        const uint16_t offset = static_cast<uint16_t>(index);
        encoded.push_back(offset & 0xFF);
        encoded.push_back(offset >> 8);
        encoded.push_back(tile);
      }
    }
    encoded.push_back(0xFF);
    encoded.push_back(0xFF);
  }
  // Find the end of existing collision data by scanning all room pointers
  // to determine the highest used offset.
  const size_t safe_end =
      std::min(static_cast<size_t>(data.size()),
               static_cast<size_t>(kCustomCollisionDataSoftEnd));
  uint32_t max_used_pc = static_cast<uint32_t>(kCustomCollisionDataPosition);
  std::vector<CollisionBlob> blobs;
  blobs.reserve(room_count);
  std::vector<CollisionCellPosition> current_cells;
  for (int r = 0; r < room_count; ++r) {
    int ptr_offset = kCustomCollisionRoomPointers + (r * 3);
    if (ptr_offset + 2 >= static_cast<int>(data.size()))
      continue;

    uint32_t snes_ptr = data[ptr_offset] | (data[ptr_offset + 1] << 8) |
                        (data[ptr_offset + 2] << 16);
    if (snes_ptr == 0)
      continue;

    uint32_t pc = SnesToPc(snes_ptr);
    if (pc < static_cast<uint32_t>(kCustomCollisionDataPosition)) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Custom collision pointer for room 0x%02X points "
                          "before data region (pc=0x%06X)",
                          r, pc));
    }
    if (pc >= static_cast<uint32_t>(kCustomCollisionDataSoftEnd)) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Custom collision pointer for room 0x%02X overlaps "
                          "WaterFill reserved region (pc=0x%06X)",
                          r, pc));
    }
    if (pc >= data.size()) {
      return absl::OutOfRangeError("Custom collision pointer out of ROM range");
    }
    ASSIGN_OR_RETURN(
        const uint32_t end_pc,
        FindCollisionBlobEnd(data, pc, safe_end, r,
                             r == room_id ? &current_cells : nullptr));
    blobs.push_back(CollisionBlob{r, pc, end_pc});
    if (end_pc > max_used_pc) {
      max_used_pc = end_pc;
    }
  }

  // Reuse the selected room's current blob only when its entire physical span
  // is uniquely owned and the replacement fits. Aliased or overlapping blobs
  // remain copy-on-write so editing one room cannot mutate another room.
  uint32_t write_pos = max_used_pc;
  const auto target = std::find_if(
      blobs.begin(), blobs.end(),
      [room_id](const CollisionBlob& blob) { return blob.room_id == room_id; });
  const bool unique =
      target != blobs.end() &&
      std::none_of(blobs.begin(), blobs.end(), [&](const CollisionBlob& other) {
        return other.room_id != room_id && BlobsOverlap(*target, other);
      });
  const size_t target_size = unique ? target->end - target->start : 0;
  const size_t tail_size = kCustomCollisionDataSoftEnd - max_used_pc;
  // In a nearly full bank a shorter equivalent encoding can give away space
  // this room will need on its next edit. Repaint the existing records when
  // the author kept the same explicit cells.
  if (unique && target_size > tail_size && encoded.size() != target_size) {
    std::bitset<kCollisionMapTiles> original;
    for (const auto& cell : current_cells)
      original.set(cell.offset);
    bool same_cells = true;
    for (int i = 0; i < kCollisionMapTiles && same_cells; ++i) {
      same_cells = original[i] == map.HasOverride(i);
    }
    if (same_cells) {
      encoded.assign(data.begin() + target->start, data.begin() + target->end);
      for (const auto& cell : current_cells) {
        encoded[cell.pc - target->start] = map.tiles[cell.offset];
      }
    }
  }
  if (encoded.size() > target_size && encoded.size() > tail_size) {
    auto compact = EncodeCompactCollision(map);
    if (compact.size() < encoded.size())
      encoded = std::move(compact);
  }
  if (unique && encoded.size() <= target_size) {
    write_pos = target->start;
  }

  // Append when there is no safe reusable span, then check available space.
  if (write_pos + encoded.size() > kCustomCollisionDataSoftEnd) {
    return absl::ResourceExhaustedError(absl::StrFormat(
        "Not enough collision data space. Need %d bytes at 0x%06X, "
        "region ends at 0x%06X",
        encoded.size(), write_pos, kCustomCollisionDataSoftEnd));
  }

  if (write_pos + encoded.size() > data.size()) {
    return absl::OutOfRangeError(
        absl::StrFormat("ROM too small for custom collision write (need "
                        "end=0x%06X, size=0x%06X)",
                        write_pos + encoded.size(), data.size()));
  }
  const int ptr_offset = kCustomCollisionRoomPointers + (room_id * 3);
  const uint32_t snes_addr = unique && write_pos == target->start
                                 ? data[ptr_offset] |
                                       data[ptr_offset + 1] << 8 |
                                       data[ptr_offset + 2] << 16
                                 : PcToSnes(write_pos);
  if (rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout())) {
    const auto baseline = rom->vector();
    auto candidate = baseline;
    std::copy(encoded.begin(), encoded.end(), candidate.begin() + write_pos);
    for (int i = 0; i < 3; ++i)
      candidate[ptr_offset + i] = static_cast<uint8_t>(snes_addr >> (8 * i));
    const std::array<std::pair<uint32_t, uint32_t>, 2> ranges = {
        {{write_pos, write_pos + static_cast<uint32_t>(encoded.size())},
         {static_cast<uint32_t>(ptr_offset),
          static_cast<uint32_t>(ptr_offset + 3)}}};
    return rom->CommitNativeNonOverworldImage(baseline, std::move(candidate),
                                              ranges);
  }
  RETURN_IF_ERROR(
      rom->WriteVector(static_cast<int>(write_pos), std::move(encoded)));

  // Update pointer table: 3-byte SNES address
  RETURN_IF_ERROR(rom->WriteByte(ptr_offset, snes_addr & 0xFF));
  RETURN_IF_ERROR(rom->WriteByte(ptr_offset + 1, (snes_addr >> 8) & 0xFF));
  RETURN_IF_ERROR(rom->WriteByte(ptr_offset + 2, (snes_addr >> 16) & 0xFF));

  return absl::OkStatus();
}

namespace {

struct BankBlob {
  uint32_t start = 0;
  uint32_t end = 0;
  std::vector<int> rooms;
};

// Distinct payload spans (rooms aliasing the same span share one entry),
// ordered by start address. Validates every non-zero room pointer.
absl::StatusOr<std::vector<BankBlob>> CollectBankBlobs(
    const std::vector<uint8_t>& data, int room_count) {
  if (data.empty()) {
    return absl::FailedPreconditionError("ROM vector is empty");
  }
  const size_t safe_end =
      std::min(data.size(), static_cast<size_t>(kCustomCollisionDataSoftEnd));
  std::map<std::pair<uint32_t, uint32_t>, std::vector<int>> grouped;
  for (int r = 0; r < room_count; ++r) {
    const int ptr_offset = kCustomCollisionRoomPointers + r * 3;
    if (ptr_offset + 2 >= static_cast<int>(data.size())) {
      continue;
    }
    const uint32_t snes_ptr = data[ptr_offset] | (data[ptr_offset + 1] << 8) |
                              (data[ptr_offset + 2] << 16);
    if (snes_ptr == 0) {
      continue;
    }
    const uint32_t pc = SnesToPc(snes_ptr);
    if (pc < static_cast<uint32_t>(kCustomCollisionDataPosition)) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Custom collision pointer for room 0x%02X points "
                          "before data region (pc=0x%06X)",
                          r, pc));
    }
    if (pc >= static_cast<uint32_t>(kCustomCollisionDataSoftEnd) ||
        pc >= data.size()) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Custom collision pointer for room 0x%02X is "
                          "outside the data region (pc=0x%06X)",
                          r, pc));
    }
    ASSIGN_OR_RETURN(const uint32_t end_pc,
                     FindCollisionBlobEnd(data, pc, safe_end, r, nullptr));
    grouped[{pc, end_pc}].push_back(r);
  }
  std::vector<BankBlob> blobs;
  blobs.reserve(grouped.size());
  for (auto& [span, rooms] : grouped) {
    blobs.push_back(BankBlob{span.first, span.second, std::move(rooms)});
  }
  return blobs;
}

CustomCollisionBankStats StatsFromBlobs(const std::vector<BankBlob>& blobs) {
  CustomCollisionBankStats stats;
  stats.high_water_pc = static_cast<uint32_t>(kCustomCollisionDataPosition);
  stats.unique_blobs = static_cast<int>(blobs.size());
  uint32_t covered_to = static_cast<uint32_t>(kCustomCollisionDataPosition);
  for (const auto& blob : blobs) {  // sorted by (start, end)
    stats.rooms_with_data += static_cast<int>(blob.rooms.size());
    const uint32_t from = std::max(blob.start, covered_to);
    if (blob.end > from) {
      stats.bytes_used += blob.end - from;
      covered_to = blob.end;
    }
    stats.high_water_pc = std::max(stats.high_water_pc, blob.end);
  }
  stats.hole_bytes = stats.high_water_pc -
                     static_cast<uint32_t>(kCustomCollisionDataPosition) -
                     stats.bytes_used;
  stats.bytes_free =
      static_cast<uint32_t>(kCustomCollisionDataSoftEnd) - stats.high_water_pc;
  return stats;
}

}  // namespace

absl::StatusOr<CustomCollisionBankStats> AnalyzeCustomCollisionBank(
    const std::vector<uint8_t>& rom_data) {
  if (!HasCustomCollisionDataRegion(rom_data.size())) {
    return absl::FailedPreconditionError(
        "Custom collision data region not present in this ROM");
  }
  ASSIGN_OR_RETURN(const auto blobs,
                   CollectBankBlobs(rom_data, ResolveRoomCount(rom_data)));
  return StatsFromBlobs(blobs);
}

absl::StatusOr<CustomCollisionBankStats> CompactCustomCollisionBank(
    Rom* rom, std::span<const int> clear_rooms) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  const std::vector<uint8_t> data = rom->vector();
  const int room_count = ResolveRoomCount(data);
  if (!HasCustomCollisionPointerTable(data.size(), room_count) ||
      !HasCustomCollisionDataRegion(data.size())) {
    return absl::FailedPreconditionError(
        "Custom collision region not present in this ROM");
  }

  ASSIGN_OR_RETURN(auto blobs, CollectBankBlobs(data, room_count));
  const CustomCollisionBankStats before_stats = StatsFromBlobs(blobs);
  // Packing moves payloads independently, so partially overlapping spans (one
  // payload starting inside another) cannot be preserved.
  uint32_t previous_end = 0;
  for (const auto& blob : blobs) {
    if (blob.start < previous_end) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Custom collision payloads overlap at 0x%06X (room 0x%02X); "
          "refusing to compact",
          blob.start, blob.rooms.front()));
    }
    previous_end = blob.end;
  }

  std::vector<uint8_t> candidate = data;
  if (!clear_rooms.empty()) {
    std::vector<bool> clearing(static_cast<size_t>(room_count), false);
    for (int r : clear_rooms) {
      if (r >= 0 && r < room_count) {
        clearing[static_cast<size_t>(r)] = true;
        const int ptr_offset = kCustomCollisionRoomPointers + r * 3;
        candidate[ptr_offset] = 0;
        candidate[ptr_offset + 1] = 0;
        candidate[ptr_offset + 2] = 0;
      }
    }
    for (auto& blob : blobs) {
      blob.rooms.erase(std::remove_if(blob.rooms.begin(), blob.rooms.end(),
                                      [&](int r) {
                                        return r >= 0 && r < room_count &&
                                               clearing[static_cast<size_t>(r)];
                                      }),
                       blob.rooms.end());
    }
    blobs.erase(
        std::remove_if(blobs.begin(), blobs.end(),
                       [](const BankBlob& b) { return b.rooms.empty(); }),
        blobs.end());
  }

  CustomCollisionBankStats stats = StatsFromBlobs(blobs);
  const uint32_t old_high_water = before_stats.high_water_pc;
  const uint32_t data_start =
      static_cast<uint32_t>(kCustomCollisionDataPosition);
  std::fill(candidate.begin() + data_start, candidate.begin() + old_high_water,
            0);
  uint32_t cursor = data_start;
  for (const auto& blob : blobs) {
    const uint32_t length = blob.end - blob.start;
    if (cursor + length > static_cast<uint32_t>(kCustomCollisionDataSoftEnd)) {
      return absl::ResourceExhaustedError(absl::StrFormat(
          "Compacted collision data would end at 0x%06X, past 0x%06X",
          cursor + length, kCustomCollisionDataSoftEnd));
    }
    std::copy(data.begin() + blob.start, data.begin() + blob.end,
              candidate.begin() + cursor);
    const uint32_t snes = PcToSnes(cursor);
    for (int r : blob.rooms) {
      const int ptr_offset = kCustomCollisionRoomPointers + r * 3;
      candidate[ptr_offset] = static_cast<uint8_t>(snes & 0xFF);
      candidate[ptr_offset + 1] = static_cast<uint8_t>((snes >> 8) & 0xFF);
      candidate[ptr_offset + 2] = static_cast<uint8_t>((snes >> 16) & 0xFF);
    }
    cursor += length;
  }

  stats.high_water_pc = cursor;
  stats.bytes_used = cursor - data_start;
  stats.hole_bytes = 0;
  stats.bytes_free =
      static_cast<uint32_t>(kCustomCollisionDataSoftEnd) - cursor;
  stats.bytes_reclaimed = old_high_water > cursor ? old_high_water - cursor : 0;
  if (candidate == data) {
    return stats;  // Already packed.
  }
  stats.compacted = true;

  const int ptrs_size = room_count * 3;
  yaze::rom::WriteFence fence;
  RETURN_IF_ERROR(fence.Allow(
      static_cast<uint32_t>(kCustomCollisionRoomPointers),
      static_cast<uint32_t>(kCustomCollisionRoomPointers + ptrs_size),
      "CustomCollisionPointers"));
  RETURN_IF_ERROR(fence.Allow(
      data_start, static_cast<uint32_t>(kCustomCollisionDataSoftEnd),
      "CustomCollisionData"));
  yaze::rom::ScopedWriteFence scope(rom, &fence);

  if (rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout())) {
    const std::array<std::pair<uint32_t, uint32_t>, 2> ranges = {
        {{data_start, old_high_water},
         {static_cast<uint32_t>(kCustomCollisionRoomPointers),
          static_cast<uint32_t>(kCustomCollisionRoomPointers + ptrs_size)}}};
    RETURN_IF_ERROR(
        rom->CommitNativeNonOverworldImage(data, std::move(candidate), ranges));
    return stats;
  }
  RETURN_IF_ERROR(rom->WriteVector(
      static_cast<int>(data_start),
      std::vector<uint8_t>(candidate.begin() + data_start,
                           candidate.begin() + old_high_water)));
  RETURN_IF_ERROR(rom->WriteVector(
      kCustomCollisionRoomPointers,
      std::vector<uint8_t>(
          candidate.begin() + kCustomCollisionRoomPointers,
          candidate.begin() + kCustomCollisionRoomPointers + ptrs_size)));
  return stats;
}

std::string VisualizeCollisionMap(const CustomCollisionMap& map) {
  // Find bounding box of non-zero tiles to avoid printing the entire 64x64.
  int min_x = kGridSize, max_x = 0, min_y = kGridSize, max_y = 0;
  for (int y = 0; y < kGridSize; ++y) {
    for (int x = 0; x < kGridSize; ++x) {
      if (map.tiles[y * kGridSize + x] != 0) {
        min_x = std::min(min_x, x);
        max_x = std::max(max_x, x);
        min_y = std::min(min_y, y);
        max_y = std::max(max_y, y);
      }
    }
  }

  if (min_x > max_x)
    return "(empty)\n";

  // Add 1-tile padding
  min_x = std::max(0, min_x - 1);
  min_y = std::max(0, min_y - 1);
  max_x = std::min(kGridSize - 1, max_x + 1);
  max_y = std::min(kGridSize - 1, max_y + 1);

  std::stringstream ss;
  // Column header
  ss << "    ";
  for (int x = min_x; x <= max_x; ++x) {
    ss << absl::StrFormat("%X", x % 16);
  }
  ss << "\n";

  for (int y = min_y; y <= max_y; ++y) {
    ss << absl::StrFormat("%02X: ", y);
    for (int x = min_x; x <= max_x; ++x) {
      uint8_t tile = map.tiles[y * kGridSize + x];
      ss << TileToChar(tile);
    }
    ss << "\n";
  }

  return ss.str();
}

}  // namespace zelda3
}  // namespace yaze
