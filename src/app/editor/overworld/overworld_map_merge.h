#ifndef YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_MAP_MERGE_H
#define YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_MAP_MERGE_H

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "app/editor/core/bring_in_types.h"
#include "app/editor/overworld/maps/overworld_property_edit.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::editor {

// The independently mergeable parts of one map area.
enum class OverworldMapPart : uint8_t {
  kTiles,
  kSprites,
  kItems,
  kEntrances,  // Doors and holes.
  kExits,
  kProperties,
};
inline constexpr size_t kOverworldMapPartCount = 6;
using OverworldMapPartChoices =
    std::array<BringInPartChoice, kOverworldMapPartCount>;
using OverworldMapPartStates =
    std::array<BringInPartState, kOverworldMapPartCount>;

using OverworldCellWords = std::array<uint16_t, 4>;

// What one 16x16 cell draws. The words are part of the value: redrawing a
// Tile16 changes every map that shows it even though no tile ID moved.
struct OverworldMapCell {
  uint16_t tile = 0;
  OverworldCellWords words{};
  bool operator==(const OverworldMapCell&) const = default;
};

struct OverworldMapSprite {
  int phase = 0;
  int x = 0;  // In 16 px steps from the area's corner.
  int y = 0;
  uint8_t id = 0;
  uint8_t x_flags = 0;
  uint8_t y_flags = 0;
  // clang-format off
  auto operator<=>(const OverworldMapSprite&) const = default;
  // clang-format on
};

struct OverworldMapItem {
  int x = 0;  // World pixels.
  int y = 0;
  uint16_t map = 0;
  uint8_t id = 0;
  bool bg2 = false;
  // clang-format off
  auto operator<=>(const OverworldMapItem&) const = default;
  // clang-format on
};

// The table row is only a hint for where to put a record back. Moving a
// record to another row changes nothing in play.
struct OverworldMapEntrance {
  zelda3::OverworldEntrance record;
  int row = -1;
};
struct OverworldMapExit {
  zelda3::OverworldExit record;
  int row = -1;
};

struct OverworldMapProperty {
  int page = 0;
  OverworldPropertyField field = OverworldPropertyField::kAreaGraphics;
  int index = 0;
  int value = 0;
  bool operator==(const OverworldMapProperty&) const = default;
};

// Decoded authored content of one area, named by its parent map.
struct OverworldMapDocument {
  int map_id = -1;
  int area_size = 0;
  std::vector<int> pages;  // Every 512x512 map in the area, ascending.
  std::vector<OverworldMapCell> cells;  // 32x32 per page, row by row.
  std::vector<OverworldMapSprite> sprites;
  std::vector<OverworldMapItem> items;
  std::vector<OverworldMapEntrance> entrances;
  std::vector<OverworldMapExit> exits;
  std::vector<OverworldMapProperty> properties;

  bool SameArea(const OverworldMapDocument& other) const {
    return map_id == other.map_id && area_size == other.area_size &&
           pages == other.pages;
  }
};

inline constexpr int kOverworldMapCellsPerPage = 32 * 32;

// World tile position of one entry of `cells`.
std::pair<int, int> OverworldMapCellPosition(const OverworldMapDocument& map,
                                             size_t cell);

// Where a merged map comes from, for changes that reach past its own area.
struct OverworldMapSource {
  // Every exit of the other copy.
  const std::vector<zelda3::OverworldExit>& exits;
  // The common start, when there is one.
  const zelda3::Overworld* base = nullptr;
  // What other areas will hold after the same go, by parent map. A shared
  // Tile16 is redrawn only when every other map showing it wants it that way.
  const std::map<int, OverworldMapDocument>* together = nullptr;
};

const char* OverworldMapPartName(OverworldMapPart part);

// The map that owns `map_id`'s area.
int OverworldAreaOf(const zelda3::Overworld& overworld, int map_id);

// Reads areas out of one loaded overworld. Make a new one after an edit.
class OverworldMapReader {
 public:
  explicit OverworldMapReader(zelda3::Overworld& overworld);

  // Every area's parent map, ascending.
  std::vector<int> Areas() const;
  absl::StatusOr<OverworldMapDocument> Read(int area);

 private:
  OverworldCellWords Words(int page, uint16_t tile);

  zelda3::Overworld& overworld_;
  std::array<std::vector<zelda3::Sprite>, 3> sprites_;
  std::map<std::pair<int, uint16_t>, OverworldCellWords> page_words_;
};

bool SameOverworldMapPart(OverworldMapPart part, const OverworldMapDocument& a,
                          const OverworldMapDocument& b);

// All documents must cover the same area. Without a base every difference is
// a conflict. Tiles compare cell by cell, so two people painting different
// corners of a map do not conflict.
OverworldMapPartStates CompareOverworldMaps(const OverworldMapDocument* base,
                                            const OverworldMapDocument& theirs,
                                            const OverworldMapDocument& mine);

// Starts from mine and takes the chosen parts of theirs. kDefault takes what
// only theirs changed and is refused for a conflict: nothing is picked
// silently. Choosing theirs for tiles takes every cell they changed and keeps
// the other cells only mine changed.
absl::StatusOr<OverworldMapDocument> MergeOverworldMap(
    const OverworldMapDocument* base, const OverworldMapDocument& theirs,
    const OverworldMapDocument& mine,
    const OverworldMapPartChoices& choices = {});

// Short player-facing summary, e.g. "12 tiles" or "Octorok added".
std::string DescribeOverworldMapPartChange(OverworldMapPart part,
                                           const OverworldMapDocument& from,
                                           const OverworldMapDocument& to);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_MAP_MERGE_H
