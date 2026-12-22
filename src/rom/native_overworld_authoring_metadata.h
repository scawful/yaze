#ifndef YAZE_ROM_NATIVE_OVERWORLD_AUTHORING_METADATA_H_
#define YAZE_ROM_NATIVE_OVERWORLD_AUTHORING_METADATA_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::rom {

inline constexpr uint16_t kNativeAuthoringMetadataTableId = 412;
inline constexpr uint8_t kNativeAuthoringMetadataFlag = 0x20;
inline constexpr size_t kNativeAuthoringMetadataStride = 32;
inline constexpr size_t kNativeAuthoringMetadataSlots = 255;
inline constexpr size_t kNativeAuthoringMetadataSize = 256 * 32;

enum class NativePlacementState : uint8_t {
  kBound = 1,
  kPending = 2,
  kDeleted = 3,
};

struct NativeAuthoringSpritePlacement {
  uint8_t phase = 0;
  uint8_t owner_map = 0;
  uint8_t ordinal = 0;
  // Exact runtime list bytes: Y, X, sprite code. This codec validates their
  // shape, not their agreement with a live ROM sprite stream.
  std::array<uint8_t, 3> packed = {};
  bool operator==(const NativeAuthoringSpritePlacement&) const = default;
};

struct NativeAuthoringDoorPlacement {
  uint8_t map = 0;
  uint8_t x = 0;
  uint8_t y = 0;
  std::optional<uint8_t> entrance_id;
  // An assigned entrance-trigger row is distinct from its destination ID.
  std::optional<uint16_t> trigger_row;
  bool operator==(const NativeAuthoringDoorPlacement&) const = default;
};

struct NativeAuthoringReturnPlacement {
  uint8_t map = 0;
  uint8_t x = 0;
  uint8_t y = 0;
  std::optional<uint16_t> room_id;
  std::optional<uint16_t> return_row;
  bool operator==(const NativeAuthoringReturnPlacement&) const = default;
};

struct NativeAuthoringPlacement {
  uint32_t id = 0;
  NativePlacementState state = NativePlacementState::kBound;
  // Variant alternatives encode kind 1=sprite, 2=door, 3=return.
  std::variant<NativeAuthoringSpritePlacement, NativeAuthoringDoorPlacement,
               NativeAuthoringReturnPlacement>
      value;
  bool operator==(const NativeAuthoringPlacement&) const = default;
};

struct NativeOverworldAuthoringMetadata {
  uint32_t next_placement_id = 1;
  // Dense source order, including tombstones. IDs are never reused; deletion
  // retains the typed payload and its slot. Once every slot is occupied, a new
  // sprite may replace a saved sprite tombstone in place under a new ID, so
  // source order need not follow ID order. No sorting or compaction.
  std::vector<NativeAuthoringPlacement> placements;
  // Preserve the loaded version; only an explicit caller chooses an upgrade.
  // Kept after the original fields for aggregate-initializer compatibility.
  uint16_t schema_version = 1;
  bool operator==(const NativeOverworldAuthoringMetadata&) const = default;
};

// ID412 schemas 1/2 are exactly 8192 bytes, little endian, with an outer CRC.
// Header (32 bytes): "OWPLAC1\0", u16 schema=1 or 2, stride=32, slots=255,
// occupied (including tombstones), u32 nextID, then 12 reserved zero bytes.
// Each occupied slot: u32 ID, u8 kind/state/phase/presence, 24-byte payload.
// Sprite: phase 0..2, presence=0; owner, ordinal, packed Y/X/code, 19 zeros.
// Door/return: phase=FF, presence bit0=target, bit1=row; map/x/y/zero,
// u16 target, u16 row, 16 zeros. Absent optional values must encode as zero.
// Door targets fit a byte; trigger rows fit the expanded 256-row table.
// Return rows fit the existing 0x4F-row table. Schema 1 permits only pending
// or deleted endpoints. Schema 2 also permits bound endpoints with both target
// and row present (including zero), unique per live (kind,row). Pending and
// deleted endpoints do not own runtime rows. Structural encoding does not
// establish agreement with those runtime rows. Unoccupied slots are all zero.
// Tombstones retain their identity/payload until replaced. Live sprite bindings
// are unique.
// materialized_count is the validated native map domain (160 or 192).
absl::StatusOr<NativeOverworldAuthoringMetadata>
DecodeNativeOverworldAuthoringMetadata(std::span<const uint8_t> bytes,
                                       uint16_t materialized_count,
                                       uint16_t max_return_count = 0x4F);

absl::StatusOr<std::array<uint8_t, kNativeAuthoringMetadataSize>>
EncodeNativeOverworldAuthoringMetadata(
    const NativeOverworldAuthoringMetadata& metadata,
    uint16_t materialized_count, uint16_t max_return_count = 0x4F);

// Sprite-only normal Save preserves schema, identities, order and endpoints.
// Reactivating an existing sprite identity supports Undo after Save; allocating
// a new identity must come from above the saved allocator watermark, and either
// append or replace a sprite that `expected` already records as deleted.
absl::Status ValidateNativeAuthoringSpriteTransition(
    const NativeOverworldAuthoringMetadata& expected,
    const NativeOverworldAuthoringMetadata& proposed,
    uint16_t materialized_count, uint16_t max_return_count = 0x4F);

}  // namespace yaze::rom

#endif  // YAZE_ROM_NATIVE_OVERWORLD_AUTHORING_METADATA_H_
