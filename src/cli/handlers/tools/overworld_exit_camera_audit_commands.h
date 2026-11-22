#ifndef YAZE_CLI_HANDLERS_TOOLS_OVERWORLD_EXIT_CAMERA_AUDIT_COMMANDS_H
#define YAZE_CLI_HANDLERS_TOOLS_OVERWORLD_EXIT_CAMERA_AUDIT_COMMANDS_H

#include <cstdint>
#include <string>
#include <vector>

#include "cli/service/resources/command_handler.h"
#include "zelda3/overworld/overworld_exit.h"

namespace yaze::cli {

// Camera trigger offsets that ZScream's automatic exit mode writes:
// camera_trigger_y = vertical_scroll + $6F, camera_trigger_x =
// horizontal_scroll + $7F (player - 80 / + 31 and player - 120 / + 7).
inline constexpr int kExitCameraTriggerYOffset = 0x6F;
inline constexpr int kExitCameraTriggerXOffset = 0x7F;
// Vanilla hand-tuned exits sit within one 16-pixel tile of those offsets
// (for example $6D and $77..$8D). Such entries are warnings, not violations.
inline constexpr int kExitCameraTriggerTolerance = 16;

enum class ExitCameraStatus { kOk, kWarning, kViolation, kSkipped };

struct ExitCameraFinding {
  int index = 0;
  uint16_t room_id = 0;
  uint8_t overworld_id = 0;
  uint16_t vertical_scroll = 0;
  uint16_t horizontal_scroll = 0;
  uint16_t camera_trigger_y = 0;
  uint16_t camera_trigger_x = 0;
  uint16_t expected_y = 0;
  uint16_t expected_x = 0;
  int delta_y = 0;  // actual - expected
  int delta_x = 0;
  ExitCameraStatus status = ExitCameraStatus::kOk;
  std::string skip_reason;
};

struct ExitCameraAuditReport {
  std::vector<ExitCameraFinding> findings;  // one per UnderworldExitData entry
  int ok = 0;
  int warnings = 0;
  int violations = 0;
  int skipped = 0;
};

/**
 * @brief Checks each UnderworldExitData entry's camera triggers against its
 * scroll values.
 *
 * Skips deleted exits (player X and Y both $FFFF) and exits into the original
 * special overworld areas $80-$8F (entries 75-77 in vanilla and Oracle),
 * whose different offsets are intentional.
 */
ExitCameraAuditReport AuditExitCameraTriggers(
    const std::vector<zelda3::OverworldExit>& exits);

const char* ExitCameraStatusName(ExitCameraStatus status);

/**
 * @brief Read-only audit: camera_trigger_y == vertical_scroll + $6F and
 * camera_trigger_x == horizontal_scroll + $7F for every UnderworldExitData
 * entry. Fails (non-zero exit) when any entry is off by more than 16 pixels.
 */
class OverworldExitCameraAuditCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-exit-camera-audit"; }

  std::string GetUsage() const override {
    return "overworld-exit-camera-audit --rom <path> [--format json|text]";
  }

  std::string GetDefaultFormat() const override { return "text"; }

  std::string GetOutputTitle() const override {
    return "Overworld Exit Camera Audit";
  }

  Descriptor Describe() const override {
    Descriptor d;
    d.display_name = "overworld-exit-camera-audit";
    d.summary =
        "Check every dungeon-to-overworld exit (UnderworldExitData) for "
        "camera triggers that disagree with its scroll values "
        "(trigger Y = scroll Y + $6F, trigger X = scroll X + $7F). Exits "
        "non-zero when an entry is off by more than 16 pixels.";
    return d;
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return absl::OkStatus();
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli

#endif  // YAZE_CLI_HANDLERS_TOOLS_OVERWORLD_EXIT_CAMERA_AUDIT_COMMANDS_H
