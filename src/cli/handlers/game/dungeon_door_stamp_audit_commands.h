#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_DOOR_STAMP_AUDIT_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_DOOR_STAMP_AUDIT_COMMANDS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {

// Static DS-1 audit for DFR1 door stamp geometry, JSON<->ASM sync, N/S vflip
// and W/E hflip symmetry, column repeat/shift regressions, vanilla priority-bit
// parity, and <Kit>Door_PatternLookup room coverage. Read-only.
class DungeonDoorStampAuditCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-door-stamp-audit"; }
  std::string GetDescription() const {
    return "Audit DFR1 door stamp symmetry, column cuts, priority parity, and "
           "PatternLookup room coverage";
  }
  std::string GetUsage() const override {
    return "dungeon-door-stamp-audit (--kit=<name> | --all) "
           "[--code-folder=<dir>] [--strict] [--format=<json|text>]";
  }
  Descriptor Describe() const override;
  bool RequiresRom() const override { return false; }

 protected:
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_DOOR_STAMP_AUDIT_COMMANDS_H_
