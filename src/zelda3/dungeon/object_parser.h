#ifndef YAZE_APP_ZELDA3_DUNGEON_OBJECT_PARSER_H
#define YAZE_APP_ZELDA3_DUNGEON_OBJECT_PARSER_H

#include <cstdint>
#include <map>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/gfx/types/snes_tile.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_tile_patterns.h"

namespace yaze {
namespace zelda3 {

/**
 * @brief Object routine information
 */
struct ObjectRoutineInfo {
  uint32_t routine_ptr;
  uint32_t tile_ptr;
  int tile_count;
  bool is_repeatable;
  bool is_orientation_dependent;

  ObjectRoutineInfo()
      : routine_ptr(0),
        tile_ptr(0),
        tile_count(0),
        is_repeatable(false),
        is_orientation_dependent(false) {}
};

/**
 * @brief Object subtype information
 */
struct ObjectSubtypeInfo {
  int subtype;
  uint32_t subtype_ptr;
  uint32_t routine_ptr;
  int max_tile_count;

  ObjectSubtypeInfo()
      : subtype(0), subtype_ptr(0), routine_ptr(0), max_tile_count(0) {}
};

/**
 * @brief Object size and orientation information
 */
struct ObjectSizeInfo {
  int width_tiles;
  int height_tiles;
  bool is_horizontal;
  bool is_repeatable;
  int repeat_count;

  ObjectSizeInfo()
      : width_tiles(0),
        height_tiles(0),
        is_horizontal(true),
        is_repeatable(false),
        repeat_count(1) {}
};

/**
 * @brief Draw routine information for object rendering
 */
struct ObjectDrawInfo {
  int draw_routine_id;  // Which drawing pattern to use (0-24)
  int tile_count;       // How many tiles this object has
  bool is_horizontal;   // Orientation
  bool is_vertical;
  bool both_layers;          // Draw to both BG1 and BG2
  std::string routine_name;  // Human-readable routine name

  ObjectDrawInfo()
      : draw_routine_id(0),
        tile_count(1),
        is_horizontal(true),
        is_vertical(false),
        both_layers(false),
        routine_name("Unknown") {}
};

/**
 * @brief One half-open PC range consumed while parsing an object's tile data.
 *
 * Keeping this trace inside ObjectParser makes split and literal sources use
 * the exact same control flow as rendering instead of inferring one contiguous
 * range from a descriptor and a total tile count.
 */
struct ObjectTileReadRange {
  uint32_t begin = 0;
  uint32_t end = 0;

  bool operator==(const ObjectTileReadRange&) const = default;
};

/**
 * @brief Direct ROM parser for dungeon objects
 *
 * This class replaces the SNES emulation approach with direct ROM parsing,
 * providing better performance and reliability for object rendering.
 */
class ObjectParser {
 public:
  explicit ObjectParser(
      Rom* rom, const DungeonTilePatterns* patterns = nullptr,
      const std::map<uint32_t, uint16_t>* word_overrides = nullptr)
      : rom_(rom), patterns_(patterns), word_overrides_(word_overrides) {}

  void SetWordOverrides(const std::map<uint32_t, uint16_t>* word_overrides) {
    word_overrides_ = word_overrides;
  }

  /**
   * @brief Parse object data directly from ROM
   *
   * @param object_id The object ID to parse
   * @return StatusOr containing the parsed tile data
   */
  absl::StatusOr<std::vector<gfx::TileInfo>> ParseObject(int16_t object_id);

  /**
   * @brief Resolve every tile-data range consumed by ParseObject.
   *
   * This deliberately executes the parser's normal read path and therefore
   * fails if any source is malformed or outside the loaded ROM. Callers must
   * not turn a resolution error into an empty impact set.
   */
  absl::StatusOr<std::vector<ObjectTileReadRange>> ResolveTileReadRanges(
      int16_t object_id);

  /**
   * @brief Resolve the exact headerless PC address of each tile word read by
   *        ParseObject(object_id), in read order.
   */
  absl::StatusOr<std::vector<uint32_t>> ResolveTileReadWordAddresses(
      int16_t object_id);

  /**
   * @brief Parse object routine data
   *
   * @param object_id The object ID
   * @return StatusOr containing routine information
   */
  absl::StatusOr<ObjectRoutineInfo> ParseObjectRoutine(int16_t object_id);

  /**
   * @brief Get object subtype information
   *
   * @param object_id The object ID
   * @return StatusOr containing subtype information
   */
  absl::StatusOr<ObjectSubtypeInfo> GetObjectSubtype(int16_t object_id);

  /**
   * @brief Parse object size and orientation
   *
   * @param object_id The object ID
   * @param size_byte The size byte from object data
   * @return StatusOr containing size and orientation info
   */
  absl::StatusOr<ObjectSizeInfo> ParseObjectSize(int16_t object_id,
                                                 uint8_t size_byte);

  /**
   * @brief Determine object subtype from ID
   */
  int DetermineSubtype(int16_t object_id) const;

  /**
   * @brief Get draw routine information for an object
   * @param object_id The object ID to look up
   * @return ObjectDrawInfo containing draw routine details
   */
  ObjectDrawInfo GetObjectDrawInfo(int16_t object_id) const;

 private:
  /**
   * @brief Parse subtype 1 objects (0x00-0xFF)
   */
  absl::StatusOr<std::vector<gfx::TileInfo>> ParseSubtype1(int16_t object_id);

  /**
   * @brief Parse subtype 2 objects (0x100-0x1FF)
   */
  absl::StatusOr<std::vector<gfx::TileInfo>> ParseSubtype2(int16_t object_id);

  /**
   * @brief Parse subtype 3 objects (0x200+)
   */
  absl::StatusOr<std::vector<gfx::TileInfo>> ParseSubtype3(int16_t object_id);

  /**
   * @brief Read tile data from ROM
   *
   * @param address The address to read from
   * @param tile_count Number of tiles to read
   * @return StatusOr containing tile data
   */
  absl::StatusOr<std::vector<gfx::TileInfo>> ReadTileData(int address,
                                                          int tile_count);

  /**
   * @brief Get tile count for subtype 2 objects
   *
   * Different subtype 2 objects have different tile counts:
   * - 4x4 corners (0x100-0x10F): 16 tiles
   * - Weird corners (0x110-0x117): 12 tiles
   * - Others: 8 tiles
   *
   * @param object_id The object ID
   * @return Number of tiles to read
   */
  int GetSubtype2TileCount(int16_t object_id) const;

  /**
   * @brief Get tile count for subtype 3 objects
   *
   * Different subtype 3 objects have different tile counts:
   * - PrisonCell aliases (0xF8D/0xF97): 6 tiles from literal obj1488
   * - RupeeFloor (0xF92): 2 tiles from literal obj1DD6
   * - BigKeyLock (0xF98): 4 tiles (one closed 2x2 block)
   * - BombableFloor (0xFC7): 32 tiles (two non-contiguous 4x4 states)
   * - Chest/OpenChest (0xF99/0xF9A): 8/4 tiles (stateful/fixed 2x2)
   * - BigChest/OpenBigChest (0xFB1/0xFB2): 24/12 tiles
   *   (stateful/fixed 4x3)
   * - TableRock4x3 variants: 12 tiles
   * - 4x4 objects: 16 tiles
   * - Most others: 8 tiles
   *
   * @param object_id The object ID
   * @return Number of tiles to read
   */
  int GetSubtype3TileCount(int16_t object_id) const;

  // Resolve tile count for any object ID using subtype-specific tables.
  int ResolveTileCountForObject(int16_t object_id) const;

  Rom* rom_;
  const DungeonTilePatterns* patterns_ = nullptr;
  const std::map<uint32_t, uint16_t>* word_overrides_ = nullptr;
  std::vector<ObjectTileReadRange>* tile_read_range_collector_ = nullptr;
  std::vector<uint32_t>* tile_word_address_collector_ = nullptr;
};

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_APP_ZELDA3_DUNGEON_OBJECT_PARSER_H
