#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_STREAM_ALLOCATOR_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_STREAM_ALLOCATOR_H_

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze {

class Rom;

namespace zelda3 {

// The three variable-length, per-room dungeon stream formats supported by the
// copy-on-write planner.
enum class DungeonStreamKind {
  kObject,
  kSprite,
  kPotItem,
};

enum class DungeonPointerEncoding {
  kLong24,
  kFixedBank16,
};

struct DungeonStreamPcRange {
  uint32_t begin = 0;
  uint32_t end = 0;

  bool operator==(const DungeonStreamPcRange&) const = default;
};

// All addresses in a layout are headerless PC offsets. data_ranges describe
// where existing streams are allowed to live. allocation_ranges are the
// explicitly allocator-owned subset; the planner never allocates merely
// because ROM bytes happen to look unused.
struct DungeonStreamLayout {
  DungeonStreamKind kind = DungeonStreamKind::kObject;
  uint32_t pointer_table_pc = 0;
  uint32_t pointer_count = 0;
  DungeonPointerEncoding pointer_encoding = DungeonPointerEncoding::kLong24;
  uint8_t pointer_bank = 0;  // Used only by kFixedBank16.
  std::vector<DungeonStreamPcRange> data_ranges;
  std::vector<DungeonStreamPcRange> allocation_ranges;
};

enum class DungeonStreamIssueCode {
  kInvalidPointer,
  kPointerOutsideDataRanges,
  kMalformedStream,
};

struct DungeonStreamIssue {
  DungeonStreamIssueCode code = DungeonStreamIssueCode::kInvalidPointer;
  uint32_t room_id = 0;
  uint32_t address = 0;
  std::string message;
};

struct DungeonStreamRecord {
  uint32_t room_id = 0;
  uint32_t pointer_slot_pc = 0;
  uint32_t data_pc = 0;
  uint32_t logical_end_pc = 0;
  bool valid = false;
  // Long pointers only: the room pointer uses the $80-$FF LoROM (FastROM)
  // mirror. A copy-on-write move keeps that mirror for its new pointers.
  bool high_bank_mirror = false;
  // Object streams only: the same flag for the room's kDoorPointers slot,
  // which a move keeps independently of the object pointer.
  bool door_high_bank_mirror = false;
  uint32_t door_pointer_snes = 0;
  // Immutable logical payload captured with the inventory snapshot. Keeping
  // the bytes here lets a full repack preserve rooms that have no replacement
  // without consulting a ROM that may have changed since inventory.
  std::vector<uint8_t> encoded_stream;

  uint32_t size() const {
    return valid && logical_end_pc >= data_pc ? logical_end_pc - data_pc : 0;
  }
};

struct DungeonStreamAliasGroup {
  uint32_t data_pc = 0;
  std::vector<uint32_t> room_ids;
};

enum class DungeonStreamOverlapKind {
  // The second stream starts inside the first and shares its logical end.
  kSuffix,
  // The logical intervals intersect but neither is an exact alias or suffix.
  kInterior,
};

struct DungeonStreamOverlap {
  DungeonStreamOverlapKind kind = DungeonStreamOverlapKind::kInterior;
  std::vector<uint32_t> first_room_ids;
  std::vector<uint32_t> second_room_ids;
  DungeonStreamPcRange intersection;
};

// An inventory is an immutable snapshot of the source ROM. occupied_intervals
// is the union of all successfully parsed logical streams. free_intervals is
// its complement inside data_ranges; allocatable_free_intervals is the much
// narrower complement inside allocation_ranges and is the only space consumed
// by PlanDungeonStreamWrites.
struct DungeonStreamInventory {
  DungeonStreamLayout layout;
  std::optional<DungeonRoomLayout> room_layout;
  uint32_t source_size = 0;
  uint32_t source_crc32 = 0;
  std::vector<DungeonStreamRecord> streams;
  // Object and sprite layouts: live streams the runtime loads but the
  // declared table does not cover. A legacy 296-room object table on an OOSR
  // ROM leaves rooms 0x128..0x13F of the same runtime table unlisted (and
  // read-only), OOSR v2 rooms 0x140..0x14F use split object/door/sprite tables,
  // and OOSR v1 sprite rooms 0x128..0x13F use the $09:EABC split table.
  // OOSR v2 split-table object rooms (0x140..0x14F) and OOSR v1/v2 split-table
  // sprite rooms (0x128..0x14F) may be rewritten via copy-on-write through
  // their split pointer slots. All reserved bytes (and the split pointer
  // tables) stay occupied, and they join `aliases`/`overlaps` by room ID.
  std::vector<DungeonStreamRecord> reserved_streams;
  std::vector<DungeonStreamAliasGroup> aliases;
  std::vector<DungeonStreamOverlap> overlaps;
  std::vector<DungeonStreamIssue> issues;
  // Live object streams outside this manifest's writable pointer table.
  std::vector<std::pair<uint32_t, DungeonStreamPcRange>> runtime_references;
  std::vector<DungeonStreamPcRange> occupied_intervals;
  std::vector<DungeonStreamPcRange> free_intervals;
  std::vector<DungeonStreamPcRange> allocatable_free_intervals;

  bool ok() const { return issues.empty(); }
};

struct DungeonStreamReplacement {
  uint32_t room_id = 0;
  // The complete logical stream, including format header(s) and terminator.
  std::vector<uint8_t> encoded_stream;
};

struct DungeonStreamWrite {
  uint32_t room_id = 0;
  uint32_t address = 0;
  std::vector<uint8_t> bytes;

  bool operator==(const DungeonStreamWrite&) const = default;
};

enum class DungeonStreamWriteMode {
  kCopyOnWrite,
  kRepackAll,
};

struct DungeonStreamWritePlan {
  DungeonStreamLayout layout;
  uint32_t source_size = 0;
  uint32_t source_crc32 = 0;
  DungeonStreamWriteMode mode = DungeonStreamWriteMode::kCopyOnWrite;
  // Kept separate so apply can guarantee all payloads land before any pointer
  // becomes live.
  std::vector<DungeonStreamWrite> payload_writes;
  std::vector<DungeonStreamWrite> pointer_writes;
  // Object relocation also needs the runtime door pointer updated to the
  // first door byte (or the final terminator for a doorless stream).
  std::vector<DungeonStreamWrite> auxiliary_pointer_writes;
};

// Read one object stream through the ROM's live pointer table. This validates
// structure without imposing allocator ownership ranges or changing ROM data.
// Parsing stops at the nearest later room pointer, known object-region end,
// LoROM bank end, or ROM end. Exact shared pointers are permitted.
absl::StatusOr<DungeonStreamRecord> ReadDungeonObjectStream(const Rom& rom,
                                                            int room_id);
// Keep the authoring pointer checks when the project supplies the catalog.
absl::StatusOr<DungeonStreamRecord> ReadDungeonObjectStream(
    const Rom& rom, int room_id, bool expanded_records);

// Inspection also recognizes the read-only fallback of supported compiled
// object loaders. It cannot select a live water state or authorize a write.
absl::StatusOr<DungeonStreamRecord> InspectDungeonObjectStream(
    const Rom& rom, int room_id,
    std::optional<bool> expanded_records = std::nullopt);

// Decode one room stream in a caller-owned bounded slice. Other bytes may
// follow the terminator. Both offsets are relative to the start of the slice.
struct DungeonObjectStreamExtent {
  uint32_t size;
  uint32_t door_offset;
};
absl::StatusOr<DungeonObjectStreamExtent> InspectDungeonObjectBytes(
    std::span<const uint8_t> bytes, bool expanded_records = true);

// Offset from the start of an encoded object stream (header included) to the
// first door byte, or to the final terminator of a doorless stream. The
// runtime door pointer (kDoorPointers) must point there.
absl::StatusOr<uint32_t> DungeonObjectDoorListOffset(
    const std::vector<uint8_t>& encoded_stream);

// Strict read-only counterparts for the live bank-09 sprite table and the fixed
// pot-item table at PC 0xDB69. Pot-item words resolve in the bank named by the
// RevealPotItem operand (ResolveRoomItemsDataBank: vanilla bank 01, or the
// bank a hack relocated the streams to). Parsing cannot cross a pointer
// table/source, a known data-region boundary, the next distinct room pointer,
// or a ROM/bank boundary.
// Exact aliases are allowed; suffix/interior overlaps are not inferred safe.
absl::StatusOr<DungeonStreamRecord> ReadDungeonSpriteStream(const Rom& rom,
                                                            int room_id);
absl::StatusOr<DungeonStreamRecord> ReadDungeonPotItemStream(const Rom& rom,
                                                             int room_id);

// Physical door bytes including their terminator, or null for an empty slot.
absl::StatusOr<std::optional<DungeonStreamPcRange>> ReadDungeonRoomDoorRange(
    const Rom& rom, int room_id);

// An independent runtime door list stays in place when only objects or
// header fields change. A slot pointing at the door delimiter is repaired.
absl::StatusOr<bool> KeepDetachedDungeonDoors(
    const DungeonStreamRecord& source, uint32_t pointer_snes,
    std::span<const uint8_t> replacement_doors);

// Refuses changes to any byte that a different room reads as live door data.
absl::Status CheckDungeonObjectWriteDoors(const Rom& rom, int room_id,
                                          uint32_t address,
                                          std::span<const uint8_t> replacement,
                                          bool preserve_own_doors = false);

// Reads and strictly parses every pointer-table entry without modifying rom.
// Fatal layout/source-table errors are returned as a non-OK status; per-room
// pointer and stream errors are retained in DungeonStreamInventory::issues.
absl::StatusOr<DungeonStreamInventory> InventoryDungeonStreams(
    const Rom& rom, const DungeonStreamLayout& layout);

// Deterministic first-fit copy-on-write planning. Replacements are validated as
// complete streams, sorted by room ID, and allocated only from the inventory's
// declared allocation-range complement. Existing streams are never reclaimed.
absl::StatusOr<DungeonStreamWritePlan> PlanDungeonStreamWrites(
    const DungeonStreamInventory& inventory,
    const std::vector<DungeonStreamReplacement>& replacements);

// Deterministically repacks every pot-item stream into one normalized declared
// allocation range. Exact byte-identical payloads share one placement owned by
// their lowest room ID, while every pointer-table entry receives an update.
// Untouched rooms come from the immutable inventory snapshot. No ROM bytes are
// changed during planning, and the operation fails before producing a plan if
// all unique payloads cannot fit without crossing the fixed pointer bank.
absl::StatusOr<DungeonStreamWritePlan> PlanDungeonStreamRepack(
    const DungeonStreamInventory& inventory,
    const std::vector<DungeonStreamReplacement>& replacements);

// Applies a source-CRC-guarded plan transactionally. The complete ROM and dirty
// flag are restored if any write fails. Payload writes always precede pointer
// writes.
absl::Status ApplyDungeonStreamWritePlan(Rom* rom,
                                         const DungeonStreamWritePlan& plan);

// Validates a plan exactly as ApplyDungeonStreamWritePlan does against rom,
// then copies its payload and pointer bytes into image (a same-size copy of
// rom) instead of writing the ROM. rom is not modified.
absl::Status StageDungeonStreamWritePlan(const Rom& rom,
                                         const DungeonStreamWritePlan& plan,
                                         std::vector<uint8_t>& image);

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_STREAM_ALLOCATOR_H_
