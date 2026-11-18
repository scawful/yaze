#ifndef YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE16_REUSE_AUDIT_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE16_REUSE_AUDIT_H_

#include <string>

#include "absl/status/status.h"
#include "cli/service/resources/command_handler.h"
#include "rom/rom.h"
#include "zelda3/overworld/tile16_reuse_analyzer.h"

namespace yaze {
namespace cli {
namespace handlers {

/**
 * @brief Command handler for overworld Tile16 pixel reuse, sheet
 * compatibility, page_tile16_ override, and candidate role audits.
 */
class OverworldTile16ReuseAuditCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "overworld-tile16-reuse-audit";
  }

  std::string GetDescription() const {
    return "Audit overworld Tile16 pixel duplicates, H/V mirrors, sheet "
           "compatibility, page_tile16_ overrides, and rank compatible "
           "reuse candidates for a map role";
  }

  Descriptor Describe() const override {
    Descriptor descriptor;
    descriptor.display_name = GetName();
    descriptor.summary = GetDescription();
    descriptor.todo_reference = "todo#a10-tile16-reuse-audit";
    descriptor.entries = {
        {"--map", "Target map ID in hex (e.g. 0x90)", ""},
        {"--find-for-map",
         "Target map ID in hex when ranking candidates for --role", ""},
        {"--role", "Candidate role for --find-for-map: cliff|stair|water-edge",
         ""},
        {"--reference-map",
         "Optional reference map ID in hex (e.g. 0x1E) to check sheet "
         "compatibility against",
         ""},
        {"--pins",
         "Optional overlay_tile16_pins.json file protecting pinned IDs", ""},
        {"--overlay-asm",
         "Optional overlay ASM file protecting referenced Tile16 IDs", ""},
        {"--limit", "Maximum --find-for-map candidates (default 24)", "24"},
        {"--json", "Emit JSON output (equivalent to --format json)", ""},
        {"--format", "Output format: json or text (default text unless --json)",
         "text"},
    };
    return descriptor;
  }

  std::string GetUsage() const override {
    return "overworld-tile16-reuse-audit [--map <hex>] "
           "[--find-for-map <hex> --role cliff|stair|water-edge] "
           "[--reference-map <hex>] [--pins <file.json>] "
           "[--overlay-asm <file.asm>] [--limit <n>] [--json] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE16_REUSE_AUDIT_H_
