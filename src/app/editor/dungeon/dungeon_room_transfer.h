#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_TRANSFER_H_
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_TRANSFER_H_

#include <cstdint>
#include <optional>
#include <string>

#include "absl/status/statusor.h"
#include "app/editor/dungeon/dungeon_selection_edit.h"
#include "rom/expanded_tables_descriptor.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"

namespace yaze::editor {

inline constexpr uint16_t kTransferObjects = 1;
inline constexpr uint16_t kTransferDoors = 2;
inline constexpr uint16_t kTransferSprites = 4;
inline constexpr uint16_t kTransferItems = 8;
inline constexpr uint16_t kTransferMetadata = 16;
inline constexpr uint16_t kTransferCollision = 32;
inline constexpr uint16_t kTransferWater = 64;
inline constexpr uint16_t kTransferCore = 31;
inline constexpr uint16_t kTransferAll = 127;
inline constexpr size_t kMaxDungeonRoomDocumentBytes = 1024 * 1024;
// Interchange resource bounds, not permission to author this many entities.
// The object cap permits existing oversized rooms while bounding JSON/model
// allocation; the independent 1 MiB serialized-document cap still applies.
inline constexpr size_t kMaxDungeonRoomDocumentObjects = 4096;
// A room may retain residual records from the entire fixed shared chest table.
inline constexpr size_t kMaxDungeonRoomDocumentChestRecords =
    rom::kExpandedChestCapacity;
// UI recovery is keyed by a status payload, not localized error text.
inline constexpr char kRoomTransferSharedHeaderPayload[] =
    "yaze.room-transfer.shared-header";

struct DungeonRoomTransferOptions {
  uint16_t domains = kTransferCore;
  bool copy_destinations = false;
  bool operator==(const DungeonRoomTransferOptions&) const = default;
};

// Authored room fields, not a ROM image. Graphics/layout/message references
// retain numeric IDs; their project-owned assets and incoming links are not
// included. Selection, caches, raw reserved header bits and sprite sort mode
// are not interchange data.
struct DungeonRoomDocument {
  int source_room_id = -1;
  DungeonSelectionEditState contents;
  zelda3::Room::MetadataSnapshot metadata;
  zelda3::CustomCollisionMap collision;
  zelda3::WaterFillZoneMap water;
};

struct DungeonRoomTransferPlan {
  const Rom* rom = nullptr;
  int target_room_id = -1;
  int clone_source_room_id = -1;
  std::optional<DungeonRoomDocument> clone_source_before;
  DungeonRoomDocument before;
  DungeonRoomDocument after;
  DungeonRoomTransferOptions options;
  // Check the replacement beside every other unsaved room, as Save will write
  // them, instead of on its own.
  bool with_pending_rooms = false;
  // Undo label. Empty keeps the clone/import wording.
  std::string history_label;
  bool changed() const;
};

DungeonRoomDocument CaptureDungeonRoomDocument(const zelda3::Room& room);
// Compares authored fields only, ignoring provenance room ID and selection.
bool SameDungeonRoomDocument(const DungeonRoomDocument& a,
                             const DungeonRoomDocument& b);
// One authored domain at a time. Objects include their chest rewards, and
// ignore physical block-table order, which differs between copies of a ROM, and
// the relative order of separately drawn lists, which is not saved.
bool SameDungeonRoomObjects(const DungeonRoomDocument& a,
                            const DungeonRoomDocument& b);
bool SameDungeonRoomWater(const DungeonRoomDocument& a,
                          const DungeonRoomDocument& b);
absl::Status ValidateDungeonRoomDocument(const DungeonRoomDocument& document);
// Preserve oversized object lists and residual chest records in interchange.
// Replacement still requires the stricter authoring validation in the planner.
absl::Status ValidateDungeonRoomDocumentForInterchange(
    const DungeonRoomDocument& document);
absl::StatusOr<std::string> SerializeDungeonRoomDocument(
    const DungeonRoomDocument& document);
absl::StatusOr<DungeonRoomDocument> ParseDungeonRoomDocument(
    const std::string& json);

// Pure planning. Allocation, global table capacity and project write policy
// require the editor's detached persistence preflight before publication.
// Existing oversized object lists may remain the same size or shrink. An exact
// object/chest no-op preserves legacy mappings and target block identities;
// any changed replacement must satisfy the six-slot chest/lock authoring rules.
absl::StatusOr<DungeonRoomTransferPlan> PlanDungeonRoomTransfer(
    const zelda3::Room& target, const DungeonRoomDocument& source,
    DungeonRoomTransferOptions options = {});
// History restore deliberately accepts prior legacy fields. Publishes changed
// domains only; callers own preflight, history and view invalidation.
void ApplyDungeonRoomDocument(zelda3::Room& room,
                              const DungeonRoomDocument& document);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_TRANSFER_H_
