#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_TILE_PATTERNS_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_TILE_PATTERNS_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "zelda3/dungeon/door_types.h"

namespace yaze {
class Rom;
}  // namespace yaze

namespace yaze::zelda3 {

// Literal tile words for ObjectParser and their exact source tokens. This is
// deliberately not an assembler or a ROM patch.
struct DungeonTilePatterns {
  std::string source_path;
  std::string source_text;
  struct Token {
    size_t offset;
    size_t length;
  };
  std::map<uint32_t, Token> tokens;
  std::map<uint32_t, uint16_t> words;  // Headerless PC offset -> tilemap word.
};

struct ResolvedTilePatternCell {
  int col = 0;
  int row = 0;
  uint32_t pc_address = 0;  // Headerless bank-00 PC offset ($1B52-$7FFE).
  uint16_t word = 0;
  bool overridden_by_patterns = false;
};

struct ResolvedTilePatternGrid {
  std::string label;
  int cols = 0;
  int rows = 0;
  bool column_major = true;
  bool read_only_non_bank00 = false;
  std::vector<ResolvedTilePatternCell> cells;
  std::string note;
};

// Supports comments, labels, optional `lorom`, `org $00xxxx` and literal `dw`
// lists in the bank-00 object-data range. Literal `assert pc() == $00xxxx`
// checks the current address, with an optional quoted message. Other directives,
// expressions, overlapping words and invalid addresses reject the entire source.
absl::StatusOr<DungeonTilePatterns> ParseDungeonTilePatterns(
    absl::string_view source);
absl::StatusOr<DungeonTilePatterns> LoadDungeonTilePatterns(
    const std::string& path);

// Replace only requested literal words. Requires the exact captured file bytes;
// publication uses the shared atomic source-artifact transaction.
absl::Status PublishDungeonTilePatterns(
    const DungeonTilePatterns& expected,
    const std::map<uint32_t, uint16_t>& replacements);

// Resolves a door's tile pattern matrix in ROM (with optional pattern overlay)
// for inspection and live override editing.
absl::StatusOr<ResolvedTilePatternGrid> ResolveDoorTilePattern(
    const Rom* rom, DoorDirection direction, DoorType type,
    const DungeonTilePatterns* patterns = nullptr);

// The regular frame offset is populated only for a native door-table draw.
// Dedicated cave exits, curtains, and state markers bypass that lookup.
absl::StatusOr<ResolvedTilePatternGrid> ResolvePlacedDoorTilePattern(
    const Rom* rom, DoorDirection direction, DoorType type,
    const DungeonTilePatterns* patterns, bool is_open, bool shutter_active,
    std::optional<uint16_t>* regular_frame_offset);

uint16_t ResolveDoorReplacementType(const Rom& rom, DoorType stored_type,
                                    bool is_open, bool shutter_active);
uint16_t ResolveDoorTableRenderType(DoorDirection direction, uint16_t raw_type);

// Room base floors and native $C4/$DB use the floor-graphics nibble in
// the room header. The eight row-major source words repeat in a 4x2 stamp.
absl::StatusOr<std::array<uint16_t, 8>> ReadRoomFloorTileWords(
    const Rom* rom, uint8_t floor_graphics, const DungeonTilePatterns* patterns,
    const std::map<uint32_t, uint16_t>* live_overrides = nullptr);
absl::StatusOr<ResolvedTilePatternGrid> ResolveRoomFloorTilePattern(
    const Rom* rom, uint8_t floor_graphics,
    const DungeonTilePatterns* patterns = nullptr);

// Resolves a dungeon room object's tile pattern matrix in ROM (with optional
// pattern overlay) using ObjectParser / ObjectDrawer semantics.
absl::StatusOr<ResolvedTilePatternGrid> ResolveObjectTilePattern(
    Rom* rom, int16_t object_id, const DungeonTilePatterns* patterns = nullptr);

// Formats sparse headerless bank-00 PC word overrides as valid LoROM
// dungeon_tile_patterns ASM (`org $00xxxx`, literal `dw`, `assert pc()`).
std::string SerializeDungeonTilePatternsAsm(
    const std::map<uint32_t, uint16_t>& overrides,
    std::string_view header_comment = "");

// Updates an existing .asm pattern file in place (preserving existing comments
// and assertions for owned addresses, appending new `org`/`dw`/`assert` blocks
// for unowned addresses) or creates a new valid pattern ASM file atomically.
absl::StatusOr<std::string> PrepareStagedDungeonTilePatterns(
    const DungeonTilePatterns& current,
    const std::map<uint32_t, uint16_t>& overrides,
    std::string_view header_comment = "");
absl::Status SaveStagedDungeonTilePatterns(
    const std::filesystem::path& target_path,
    const std::map<uint32_t, uint16_t>& overrides,
    std::string_view header_comment = "");

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_TILE_PATTERNS_H_
