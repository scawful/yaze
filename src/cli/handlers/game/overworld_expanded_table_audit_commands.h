#ifndef YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_EXPANDED_TABLE_AUDIT_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_EXPANDED_TABLE_AUDIT_COMMANDS_H_

#include <string>

#include "absl/status/status.h"
#include "cli/service/resources/command_handler.h"
#include "rom/rom.h"

namespace yaze {
namespace cli {
namespace handlers {

// Read-only audit of the Oracle dual-read map-property tables. The native game
// reads the old ZScream pool tables for maps < $A0 and Lyra directory entries
// only for tail maps; yaze renders every map from the directory. For each
// family in rom::kLyraDualReadFamilies this lists every map whose old-table row
// differs from its Lyra current-table row. Exits nonzero (FailedPrecondition,
// JSON still printed) when any row differs.
//
// Usage:
//   overworld-lyra-table-audit --rom=<image> [--map=0xNN] [--format=json]
class OverworldLyraTableAuditCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-lyra-table-audit"; }
  std::string GetUsage() const override {
    return "overworld-lyra-table-audit --rom=<image> [--map=0xNN] "
           "[--format=json|text]";
  }
  Descriptor Describe() const override;

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Overworld Lyra Table Audit";
  }
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_EXPANDED_TABLE_AUDIT_COMMANDS_H_
