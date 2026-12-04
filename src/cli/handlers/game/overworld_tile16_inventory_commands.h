#ifndef YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE16_INVENTORY_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE16_INVENTORY_COMMANDS_H_

#include <string>

#include "absl/status/status.h"
#include "cli/service/resources/command_handler.h"
#include "rom/rom.h"

namespace yaze::cli::handlers {

// `z3ed overworld-tile16-stats`
// Live Tile16 frequency, category, hazard ($64/$65), ASM-pin, and OOST v1
// World-1 bank inventory command.
class OverworldTile16StatsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-tile16-stats"; }

  std::string GetDescription() const {
    return "Inspect Tile16 usage frequency, category/catalog metadata, "
           "$64/$65 hazards, ASM-pin badges, and OOST v1 World-1 bank status";
  }

  Descriptor Describe() const override {
    Descriptor descriptor;
    descriptor.display_name = GetName();
    descriptor.summary = GetDescription();
    descriptor.todo_reference = "todo#tile16-inventory-world1";
    descriptor.entries = {
        {"--world",
         "Scope world: 0|lw, 1|dw|abyss, 2|sw|special, or all (default all)",
         "all"},
        {"--map", "Scope to a single map ID in hex (e.g. 0x58)", ""},
        {"--sort",
         "Sort order: freq-desc|freq-asc|unused|id (default freq-desc)",
         "freq-desc"},
        {"--usage", "Usage filter: all|used|unused|single (default all)",
         "all"},
        {"--category", "Filter by catalog or heuristic category name", ""},
        {"--hazard", "Hazard filter: any|hazard|portal|minish|clean", "any"},
        {"--pinned",
         "ASM/overlay pin filter: any|include|only|exclude (defaults to "
         "exclude when --usage=unused)",
         "any"},
        {"--search", "Case-insensitive filter on hex ID, label, category, pin",
         ""},
        {"--catalog", "Optional path to tile16 catalog JSON", ""},
        {"--pins",
         "Optional repeatable/comma-separated tile16_pins.json path(s)", ""},
        {"--project",
         "Optional project/code path to auto-discover Data/*tile16_pins.json",
         ""},
        {"--asm-root",
         "Optional ASM/code root to auto-discover Data/*tile16_pins.json", ""},
        {"--limit", "Maximum rows to emit (default 64, 0 = all)", "64"},
        {"--json", "Emit JSON output (equivalent to --format json)", ""},
        {"--format", "Output format: json or text", "text"},
    };
    return descriptor;
  }

  std::string GetUsage() const override {
    return "overworld-tile16-stats [--world lw|dw|sw|all] [--map <hex>] "
           "[--sort freq-desc|freq-asc|unused|id] "
           "[--usage all|used|unused|single] [--category <name>] "
           "[--hazard any|hazard|portal|minish|clean] "
           "[--pinned any|include|only|exclude] [--search <text>] "
           "[--catalog <file.json>] [--pins <file.json[,...]>] "
           "[--project <path>] [--asm-root <dir>] [--limit <n>] "
           "[--json] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// `z3ed overworld-tile16-swap`
// Safe Tile16 swap / replace / relocate command with dry-run preview (default),
// affected-cell impact breakdown, ASM-pin & hazard guards, and --write commit.
class OverworldTile16SwapCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-tile16-swap"; }

  std::string GetDescription() const {
    return "Preview or apply safe Tile16 swap (A<->B), definition swap, "
           "reference remap (A->B), or relocation with ASM-pin and $64/$65 "
           "hazard guards (dry-run by default; --write commits)";
  }

  Descriptor Describe() const override {
    Descriptor descriptor;
    descriptor.display_name = GetName();
    descriptor.summary = GetDescription();
    descriptor.todo_reference = "todo#tile16-inventory-world1";
    descriptor.entries = {
        {"--tile-a", "Source Tile16 ID in hex (e.g. 0x695)", ""},
        {"--tile-b", "Target Tile16 ID in hex (e.g. 0x302)", ""},
        {"--mode",
         "Operation mode: swap-both|swap-defs|remap|relocate (default "
         "swap-both)",
         "swap-both"},
        {"--scope", "Cell scope: map|world|all (default world)", "world"},
        {"--world", "Target world when --scope=world: 0|lw, 1|dw, 2|sw", "0"},
        {"--map", "Target map ID in hex when --scope=map (e.g. 0x58)", ""},
        {"--clear-source",
         "With --mode=relocate, zero out source Tile16 A definition", ""},
        {"--catalog", "Optional path to tile16 catalog JSON", ""},
        {"--pins",
         "Optional repeatable/comma-separated tile16_pins.json path(s)", ""},
        {"--project",
         "Optional project/code path to auto-discover Data/*tile16_pins.json",
         ""},
        {"--asm-root",
         "Optional ASM/code root to auto-discover Data/*tile16_pins.json", ""},
        {"--allow-pinned",
         "Allow mutating Tile16 IDs referenced by pins or event overlays", ""},
        {"--force", "Override ASM-pin or relocate-overwrite safety guards", ""},
        {"--write", "Commit changes to the ROM file (default is dry-run)", ""},
        {"--output", "Optional destination ROM path when using --write", ""},
        {"--allow-project-rom",
         "Allow --write to a ROM inside an Oracle of Secrets checkout", ""},
        {"--json", "Emit JSON output (equivalent to --format json)", ""},
        {"--format", "Output format: json or text", "text"},
    };
    return descriptor;
  }

  std::string GetUsage() const override {
    return "overworld-tile16-swap --tile-a <hex> --tile-b <hex> "
           "[--mode swap-both|swap-defs|remap|relocate] "
           "[--scope map|world|all] [--world 0|1|2|lw|dw|sw] [--map <hex>] "
           "[--clear-source] [--catalog <file.json>] "
           "[--pins <file.json[,...]>] [--project <path>] [--asm-root <dir>] "
           "[--allow-pinned] [--force] [--write] [--output <rom.sfc>] "
           "[--allow-project-rom] [--json] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE16_INVENTORY_COMMANDS_H_
