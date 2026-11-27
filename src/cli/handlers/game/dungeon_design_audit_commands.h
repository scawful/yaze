#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_DESIGN_AUDIT_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_DESIGN_AUDIT_COMMANDS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {
namespace handlers {

// Static, deterministic design audit of dungeon rooms (ceiling wraps, spiral
// stair anchors, room tags, Freezor sockets, puzzle grid parity, door seams,
// pot-item parity, sprite slot order). Read-only.
class DungeonDesignAuditCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-design-audit"; }
  std::string GetDescription() const {
    return "Statically audit dungeon rooms for deterministic design errors "
           "before an emulator run";
  }
  std::string GetUsage() const override {
    return "dungeon-design-audit [--room <hex> | --rooms <hex,hex,...> | "
           "--all] [--rule <id,id,...>] [--only-issues] "
           "[--manifest <hack_manifest.json> [--project-root <dir>]] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_DESIGN_AUDIT_COMMANDS_H_
