#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_WALL_KIT_GALLERY_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_WALL_KIT_GALLERY_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/dungeon_tile_patterns.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"

namespace yaze {
class Rom;
}  // namespace yaze

namespace yaze::zelda3 {
class Room;

// Byte size of one room graphics-buffer sheet (128x32 px, one byte per px).
inline constexpr size_t kWallKitRoomSheetBytes = 4096;

// Parses the graphics block a wall-kit page targets from its label, e.g.
// "Slot 3 — walls" or "slot 1 ($03 remap)". Returns nullopt unless the label
// starts with "Slot <0-7>" (case-insensitive, leading spaces allowed).
std::optional<int> ParseWallKitPageSlot(std::string_view page_label);

// Parses the vanilla sheet a wall-kit page was drawn over from its label, e.g.
// "Slot 3 ($0B remap): wall cells" -> 0x0B. Returns nullopt unless the label
// contains "$<1-2 hex digits> remap".
std::optional<int> ParseWallKitPageRemapSheet(std::string_view page_label);

// Parses the CGRAM row a wall-kit palette file targets from its name, e.g.
// "walls_row5.pal" -> 5 or "doors_row2" -> 2. Returns nullopt unless the name
// contains "row<0-7>" not followed by another digit.
std::optional<int> ParseWallKitPaletteRow(std::string_view file_name);

// Converts decoded indexed pixels (128 px wide, row-major) into one room
// graphics-buffer sheet. Background sheets are 3bpp, so each pixel keeps its
// low three bits; the room adds the palette half when it renders. Short input
// is padded with transparent pixels and long input is cut.
std::vector<uint8_t> WallKitPixelsToRoomSheet(std::span<const uint8_t> pixels);

// A 3bpp palette (colours 1-7) placed in one CGRAM row half.
struct WallKitPaletteRowPatch {
  int row = 0;                       // CGRAM row 2-7 (dungeon background rows)
  int half_offset = 0;               // 0 = columns 1-7, 8 = columns 9-15
  std::array<uint16_t, 8> colors{};  // BGR555; colors[0] is transparent
  std::string source;                // display name of the palette file
};

// Expands patches into CGRAM index (row * 16 + column) -> BGR555. Patches
// outside rows 2-7 are skipped. Later patches win on the same index.
std::map<uint8_t, uint16_t> WallKitPaletteRowPatchesToCgram(
    std::span<const WallKitPaletteRowPatch> patches);

// One decoded wall-kit page and the palette file it is drawn with.
struct WallKitPageSheet {
  int slot = -1;                   // graphics block 0-7, -1 when unknown
  std::optional<int> remap_sheet;  // vanilla sheet the page was drawn for
  std::vector<uint8_t> pixels;     // decoded indexed pixels, 128 px wide
  std::optional<int> palette_row;
  std::array<uint16_t, 16> palette{};
  bool has_palette = false;
  bool primary_palette = false;  // drawn with the kit's main wall palette
  std::string palette_name;
};

// Preview-only room inputs built from a kit: sheet pixels keyed by sheet id
// (for Room::SetGraphicsSheetOverrides) and CGRAM colours keyed by index (for
// Room::SetBackgroundPaletteOverrides).
struct WallKitRoomPreview {
  std::map<uint16_t, std::vector<uint8_t>> sheet_overrides;
  std::map<uint8_t, uint16_t> palette_overrides;
  std::vector<WallKitPaletteRowPatch> patches;
  std::vector<std::string> notes;
};

// Maps kit pages onto a room. `room_blocks[slot]` gives the sheet id each
// page replaces; `palette_half_for_slot(slot)` returns 0 or 8. When
// `primary_variant` is set, pages drawn with the main wall palette use those
// colours instead (same row).
WallKitRoomPreview BuildWallKitRoomPreview(
    std::span<const WallKitPageSheet> pages,
    std::span<const uint8_t> room_blocks,
    const std::function<int(int)>& palette_half_for_slot,
    const std::optional<std::array<uint16_t, 16>>& primary_variant =
        std::nullopt,
    std::string_view variant_name = "");

// Request payload for installing a read-only wall-kit preview onto a Room.
struct WallKitRoomPreviewRequest {
  std::span<const WallKitPageSheet> pages;
  const std::optional<WallKitRoomProfile>* profile = nullptr;
  std::map<uint16_t, std::vector<uint8_t>> base_sheet_overrides;
  std::map<uint16_t, std::vector<uint16_t>> class_words_override;
  std::optional<std::array<uint16_t, 16>> primary_palette_variant;
  std::string_view variant_name;
  bool render = true;
};

struct WallKitRoomPreviewResult {
  std::vector<std::string> notes;
  bool applied_words = false;
  absl::Status graphics_status = absl::OkStatus();
};

// Applies a read-only wall-kit preview (page sheets mapped via room.blocks(),
// optional .pal variant, optional WallKitRoomProfile / class_words, and
// explicit sheet overrides) onto `room` and reloads room graphics.
WallKitRoomPreviewResult ApplyWallKitPreviewToRoom(
    Room& room, const WallKitRoomPreviewRequest& request);

// Clears graphics sheet and background palette overrides installed by a
// wall-kit preview and restores `prior_preview_mode` / `prior_forced_profile_id`
// (or `prior_custom_profile` when prior mode was kCustomProfile).
void ClearWallKitPreviewFromRoom(Room& room, uint8_t prior_preview_mode = 0,
                                 uint8_t prior_forced_profile_id = 0,
                                 const std::optional<WallKitRoomProfile>&
                                     prior_custom_profile = std::nullopt,
                                 bool render = true);

// Which wall profile, groups and rooms use a kit in a wall-profile manifest.
struct WallKitUsage {
  std::optional<DungeonStyleManifest::ProfileInfo> profile;
  std::vector<std::string> groups;
  std::vector<int> rooms;  // sorted, unique

  bool used() const { return !rooms.empty(); }
};

// True when `kit_id` names the kit of `profile`: the profile's kit or name
// equals the id, or the id ends with "_" + the profile's kit.
bool WallKitIdMatchesProfile(std::string_view kit_id,
                             const DungeonStyleManifest::ProfileInfo& profile);

// Finds the first profile matching `kit_id` (or `words_file_stem` when
// non-empty) and every group/room using it.
WallKitUsage FindWallKitUsage(std::string_view kit_id,
                              const DungeonStyleManifest& manifest,
                              std::string_view words_file_stem = "");

// "rooms $098 $099 … (+3) · groups d6_f1" or "not used by any room".
std::string FormatWallKitUsage(const WallKitUsage& usage, size_t max_rooms = 6);

// Object ids (from `object_ids`) whose parsed tiles differ when the project
// tile-pattern overlay is applied. Sorted and unique; ids that fail to parse
// either way are skipped. Used for the "wall tiles overridden" badge.
std::vector<int> FindTilePatternChangedObjects(
    Rom* rom, const DungeonTilePatterns& patterns,
    std::span<const int> object_ids);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_WALL_KIT_GALLERY_H_
