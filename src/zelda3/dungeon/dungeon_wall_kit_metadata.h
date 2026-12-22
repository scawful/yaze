#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_WALL_KIT_METADATA_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_WALL_KIT_METADATA_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

#include "absl/status/statusor.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze {
class Rom;
}

namespace yaze::zelda3 {

// 24-bit SNES LoROM address paired with its headerless ROM PC offset.
struct WallKitTablePointer {
  uint32_t snes = 0;
  uint32_t pc = 0;

  bool operator==(const WallKitTablePointer&) const = default;
};

// Optional DFR1 replacement door / grand exit / spiral stair tile word frames.
// Patterns are stored row-major; 0xFFFF means sample roomward floor tile.
struct DoorFramePatternSet {
  std::map<uint16_t, std::vector<uint16_t>> door_patterns;
  std::vector<uint16_t> grand_exit_s;
  std::vector<uint16_t> stair_up_n;
  std::vector<uint16_t> stair_down_n;

  bool empty() const {
    return door_patterns.empty() && grand_exit_s.empty() &&
           stair_up_n.empty() && stair_down_n.empty();
  }

  bool operator==(const DoorFramePatternSet&) const = default;
};

// Read-only runtime view resolved for a single dungeon room from a compiled
// WKPM v1 (WSR1 / WSR2 / WSR3 / WSR4) wall-kit metadata block or project wall-kit
// profile. Never write these resolved overrides back into room headers,
// object caches, or source files.
struct WallKitRoomProfile {
  struct SheetWindowRemap {
    uint8_t target_sheet = 0;
    uint8_t world = 0;

    bool operator==(const SheetWindowRemap&) const = default;
  };

  uint8_t profile_id = 0;
  uint8_t blockset = 0xFF;
  uint8_t palette = 0xFF;
  uint8_t sync_style = 0;
  uint64_t slot6_high_palette = 0;
  std::map<uint16_t, std::vector<uint16_t>> class_words;
  std::map<uint16_t, std::vector<uint8_t>> sheet_overrides;
  std::map<uint16_t, SheetWindowRemap> sheet_window_remaps;
  // Entries of sheet_overrides that are the project's shared BG sheets, not
  // sheets this profile asked for. In game those only replace the sheet's own
  // data, so an Abyss GBC style still draws over them.
  std::set<uint16_t> shared_base_sheets;
  std::vector<uint16_t> expanded_palette_words;
  std::optional<DoorFramePatternSet> door_frames;

  // Verified room-specific data, separate from shared kit assets. The renderer
  // materializes the changes on a copy only in the matching world and room.
  struct PrimaryWorldOverride {
    int room_id = -1;
    std::map<uint16_t, std::vector<uint16_t>> class_words;
    std::map<uint16_t, std::vector<uint8_t>> sheets;
    std::map<size_t, uint16_t> palette_words;
    bool operator==(const PrimaryWorldOverride&) const = default;
  };
  std::optional<PrimaryWorldOverride> primary_world_override;

  bool operator==(const WallKitRoomProfile&) const = default;
};

// Parsed header and validated table pointers for a compiled WKPM v1 (WSR1, WSR2,
// WSR3 or WSR4) dungeon wall-kit render metadata block embedded in a LoROM image.
struct DungeonWallKitMetadata {
  static constexpr uint8_t kSupportedVersion = 1;
  static constexpr size_t kDispatchPc = 0x6636;
  static constexpr size_t kHeaderBytes = 10;        // BRA +8, "WKPM", ver, dl
  static constexpr size_t kDescriptorBytes = 40;    // "WSR1", u16, 4*u8, 10*dl
  static constexpr size_t kDescriptorBytesV2 = 55;  // WSR1 + 3*u8 + 4*dl
  static constexpr size_t kDescriptorBytesV3 = 63;  // WSR2 + 2*u8 + 2*dl
  // WSR4 keeps the WSR3 header and adds a mandatory NGX1 pointer after the
  // DFR1 records/terminator and optional APR1 style list.
  static constexpr size_t kSub1ClassCount = 0xF8;
  static constexpr size_t kSub2ClassCount = 0x40;
  static constexpr size_t kKitHighMaskBytes = 64;
  static constexpr size_t kStaticSlot6TileLimit = 48;
  static constexpr size_t kRowRemapEntryBytes = 5;
  static constexpr size_t kSyncRemapEntryBytes = 4;
  static constexpr size_t kExpandedPaletteEntryBytes = 4;
  static constexpr size_t kExpandedPaletteWordCount = 90;
  static constexpr size_t kExpandedPaletteBytes = kExpandedPaletteWordCount * 2;
  static constexpr size_t kSyncStreamEntryBytes = 5;
  static constexpr size_t kDoorFrameStyleEntryBytes = 13;
  static constexpr size_t kDoorPatternWords = 24;
  static constexpr size_t kGrandExitPatternWords = 60;
  static constexpr size_t kStairPatternWords = 24;
  static constexpr size_t kMaxDoorPatternLookupEntries = 128;
  static constexpr size_t kSheet3bppBytes = 0x600;
  static constexpr size_t kSheet8bppBytes = 0x1000;
  static constexpr uint8_t kMaxWindowWorldCount = 4;
  static constexpr uint8_t kNoOverride = 0xFF;
  static constexpr uint8_t kMaxPaletteOffset = 0x26;
  static constexpr uint16_t kMaxRoomCount = kMaxExpandedDungeonRooms;
  static constexpr uint8_t kMaxClassCount = 128;
  static constexpr uint8_t kMaxProfileCount = 128;
  static constexpr uint16_t kMaxWordSpanBytes = 30;  // 16-word WRAM window

  uint8_t version = 0;
  uint8_t metadata_version = 1;
  WallKitTablePointer hook_entry;
  WallKitTablePointer descriptor;

  uint16_t room_count = 0;
  uint8_t class_count = 0;
  uint8_t profile_count = 0;
  uint8_t kit_row_base = 0;
  uint8_t routed_kits = 0;
  uint8_t row_remap_count = 0;
  uint8_t sync_remap_count = 0;
  uint8_t expanded_palette_count = 0;
  uint8_t sync_stream_count = 0;
  uint8_t door_frame_style_count = 0;

  // All 10 WSR1 24-bit LoROM -> PC table pointers.
  WallKitTablePointer room_profile;
  WallKitTablePointer sub1_class;
  WallKitTablePointer sub2_class;
  WallKitTablePointer profile_base;
  WallKitTablePointer slot_src;
  WallKitTablePointer slot_len;
  WallKitTablePointer data;
  WallKitTablePointer profile_blockset;
  WallKitTablePointer profile_palette;
  WallKitTablePointer kit_high_palette;

  // Additional WSR2 24-bit LoROM -> PC table pointers (zero in WSR1).
  WallKitTablePointer profile_sync_style;
  WallKitTablePointer row_remap_table;
  WallKitTablePointer sync_remap_table;
  WallKitTablePointer expanded_palette_table;

  // Additional WSR3 24-bit LoROM -> PC table pointers (zero in WSR1/WSR2).
  WallKitTablePointer sync_stream_table;
  WallKitTablePointer door_frame_style_table;

  // Returns the 1-based wall-kit profile ID for `room_id`, or 0 for vanilla.
  absl::StatusOr<uint8_t> EffectiveProfileId(const Rom& rom, int room_id) const;

  // Returns the secondary blockset override ($0AA2) for `profile_id`, or
  // std::nullopt when the profile keeps the room header blockset (0xFF).
  absl::StatusOr<std::optional<uint8_t>> EffectiveBlocksetOverride(
      const Rom& rom, uint8_t profile_id) const;

  // Returns the BG palette pointer byte offset ($0AB6) for `profile_id`, or
  // std::nullopt when the profile keeps the room header palette (0xFF).
  absl::StatusOr<std::optional<uint8_t>> EffectivePaletteOverride(
      const Rom& rom, uint8_t profile_id) const;

  // Returns the 64-bit per-tile high-palette mask for slot-6 graphics when
  // `blockset` falls in [kit_row_base, kit_row_base + routed_kits), or 0
  // otherwise. Fails closed if any animated tile (>= 48) or non-boolean byte
  // is set.
  absl::StatusOr<uint64_t> LookupSlot6HighPaletteMask(const Rom& rom,
                                                      uint8_t blockset) const;

  // Looks up replacement tile words for subtype-1 (0x000..0x0F7) or subtype-2
  // (0x100..0x13F) `object_id` under `profile_id`. Returns std::nullopt when
  // the object is unmapped or uses vanilla words.
  absl::StatusOr<std::optional<std::vector<uint16_t>>> LookupObjectWords(
      const Rom& rom, uint8_t profile_id, uint16_t object_id) const;

  // Resolves the complete read-only render profile for an explicit 1-based
  // `profile_id` (or 0 for vanilla with optional kit high-palette mask from
  // `header_blockset`). Enables live read-only profile auditioning in the UI.
  // ResolveRoom supplies room context for room-specific native drawing choices.
  absl::StatusOr<std::optional<WallKitRoomProfile>> ResolveProfile(
      const Rom& rom, uint8_t profile_id,
      std::optional<uint8_t> header_blockset = std::nullopt,
      std::optional<int> room_id = std::nullopt, bool abyss_world = false,
      bool skip_header_overrides = false) const;

  // Resolves the complete read-only render profile for `room_id`. The optional
  // current (possibly unsaved) `header_blockset` can select a kit high-palette
  // mask even when the room has no compiled profile binding.
  absl::StatusOr<std::optional<WallKitRoomProfile>> ResolveRoom(
      const Rom& rom, int room_id,
      std::optional<uint8_t> header_blockset = std::nullopt,
      bool abyss_world = false) const;
};

using WallKitRenderMetadata = DungeonWallKitMetadata;

// Discovers and validates a compiled WKPM v1 (WSR1 or WSR2) render metadata
// block via the palette-half dispatch hook at $00:E636.
// - Vanilla, unpatched, empty, or undersized ROMs return std::nullopt.
// - Hooked ROMs with unknown versions, truncated/out-of-bounds pointers, or
//   malformed headers fail closed with FailedPreconditionError.
absl::StatusOr<std::optional<DungeonWallKitMetadata>> LoadWallKitMetadata(
    const Rom& rom);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_WALL_KIT_METADATA_H_
