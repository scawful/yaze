#ifndef YAZE_ZELDA3_DUNGEON_DOOR_STAMP_AUDIT_H_
#define YAZE_ZELDA3_DUNGEON_DOOR_STAMP_AUDIT_H_

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze {
class Rom;
}

namespace yaze::zelda3 {

enum class DoorStampAuditSeverity {
  kError,
  kWarning,
  kInfo,
};

const char* DoorStampAuditSeverityName(DoorStampAuditSeverity severity);

struct DoorStampAuditFinding {
  DoorStampAuditSeverity severity = DoorStampAuditSeverity::kError;
  std::string check;  // stamp_geometry, asm_sync, flip_symmetry,
                      // column_repeat_or_shift, priority_parity,
                      // pattern_lookup_miss
  std::string kit;
  std::string stamp;
  std::string message;
  std::optional<int> room_id;
  std::optional<uint16_t> native_offset;
  std::optional<int> row;
  std::optional<int> col;
  std::optional<uint16_t> expected_word;
  std::optional<uint16_t> actual_word;
};

struct DoorStampKitAuditReport {
  std::string kit;
  std::string door_frames_json;
  std::string door_patterns_asm;
  int stamps_checked = 0;
  int rooms_checked = 0;
  int doors_checked = 0;
  int error_count = 0;
  int warning_count = 0;
  int info_count = 0;
  std::vector<DoorStampAuditFinding> findings;
};

struct DoorStampAuditReport {
  std::string code_folder;
  bool rom_checked = false;
  int total_kits = 0;
  int total_stamps = 0;
  int total_rooms = 0;
  int total_doors = 0;
  int error_count = 0;
  int warning_count = 0;
  int info_count = 0;
  bool passed = true;
  std::vector<DoorStampKitAuditReport> kits;
};

struct DoorStampAuditOptions {
  std::filesystem::path code_folder;
  std::optional<std::string>
      kit;             // If empty/nullopt, audits all kits with door_frames.
  Rom* rom = nullptr;  // Optional loaded ROM for priority & lookup checks.
};

// Audits DFR1 kit door stamps (geometry, JSON<->ASM sync, N/S vflip & W/E
// hflip symmetry, column repeats/shifts, vanilla priority-bit parity when ROM
// loaded, and <Kit>Door_PatternLookup coverage for rooms bound to the kit).
absl::StatusOr<DoorStampAuditReport> AuditDoorStamps(
    const DoorStampAuditOptions& options);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_DOOR_STAMP_AUDIT_H_
