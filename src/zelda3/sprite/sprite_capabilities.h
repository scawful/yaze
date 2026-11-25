#ifndef YAZE_ZELDA3_SPRITE_SPRITE_CAPABILITIES_H_
#define YAZE_ZELDA3_SPRITE_SPRITE_CAPABILITIES_H_

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "zelda3/sprite/sprite_directory.h"

namespace yaze::zelda3 {

enum class SpriteCapabilityFlag : uint32_t {
  kNone = 0,
  kTalkNpc = 1u << 0,
  kBlocksPlayer = 1u << 1,
  kMovable = 1u << 2,
  kCombatDamage = 1u << 3,
  kDrawMultipleOam = 1u << 4,
  kMultiSubtype = 1u << 5,
  kScheduled = 1u << 6,
  kJumpTableFsm = 1u << 7,
};

struct SpriteSubtypeRow {
  int sprite_id = 0;
  int subtype = 0;
  std::string label;
  std::string subtype_const;
  std::string world_scope;
  std::string room_scope;
  std::string notes;
  std::string placement_notes;
};

struct SpriteCapabilityReport {
  int sprite_id = 0;
  uint32_t flags = 0;
  std::vector<std::string> source_files_scanned;
  std::vector<std::string> unreadable_sources;
  std::vector<SpriteSubtypeRow> subtypes;

  bool Has(SpriteCapabilityFlag flag) const {
    return (flags & static_cast<uint32_t>(flag)) != 0;
  }
};

// Returns ordered human-readable badge labels for set bits in `flags`.
std::vector<std::string_view> SpriteCapabilityLabels(uint32_t flags);

// Extracts capabilities from in-memory ASM text chunks without filesystem I/O.
SpriteCapabilityReport InspectSpriteCapabilitiesFromSources(
    const SpriteDirectoryEntry& entry,
    const std::vector<std::string>& asm_texts,
    const NpcRoster* roster = nullptr);

// Strictly read-only inspection of `entry`'s referenced ASM files under
// `source_root`. Paths escaping `source_root` are rejected safely.
SpriteCapabilityReport InspectSpriteCapabilities(
    const SpriteDirectoryEntry& entry, const std::filesystem::path& source_root,
    const NpcRoster* roster = nullptr);

// Builds a normalized subtype metadata table for `entry`.
std::vector<SpriteSubtypeRow> BuildSpriteSubtypeTable(
    const SpriteDirectoryEntry& entry);

// Returns true when `hour` (0..23) falls inside `slot`'s [start_hour, end_hour]
// window. Handles both same-day windows (e.g. 06..18) and overnight wrap
// windows (e.g. 20..05).
bool IsScheduleSlotActiveAtHour(const NpcScheduleEntry& slot, int hour);

struct ActiveNpcScheduleSlot {
  const NpcRosterEntry* npc = nullptr;
  const NpcScheduleEntry* slot = nullptr;
  int area_id = -1;
};

// Parses "$XX", "0xXX", or bare hex area IDs in range 0..0xBF.
int ParseScheduleAreaId(std::string_view raw_area);

// Collects all schedule slots active at `hour` (0..23). Pass
// `sprite_id_filter >= 0` to restrict to one sprite ID.
std::vector<ActiveNpcScheduleSlot> FilterActiveNpcSchedules(
    const NpcRoster& roster, int hour, int sprite_id_filter = -1);

// Reads a single project-relative ASM file under `source_root` safely
// (rejecting absolute paths, `..` traversal, and symlink escapes).
absl::StatusOr<std::string> ReadContiguousSpriteAsmFile(
    const std::filesystem::path& source_root, std::string_view relative_path);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_SPRITE_SPRITE_CAPABILITIES_H_
