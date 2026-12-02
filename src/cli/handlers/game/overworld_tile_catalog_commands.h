#ifndef YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE_CATALOG_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE_CATALOG_COMMANDS_H_

#include <string>

#include "absl/status/status.h"
#include "cli/service/resources/command_handler.h"
#include "rom/rom.h"

namespace yaze::cli::handlers {

class OverworldTileCatalogCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-tile-catalog"; }
  std::string GetOutputTitle() const override {
    return "Overworld Tile Abstraction Catalog";
  }
  std::string GetDescription() const {
    return "Inspect multi-level L0-L4 overworld tile usage across sheets, "
           "Tile8s, Tile16s (plus page overrides), Tile32 pool, and formations";
  }
  std::string GetUsage() const override {
    return "overworld-tile-catalog [--map <hex>] [--world <0|1|2>] "
           "[--sheet <hex>] [--tile8 <id>] [--tile16 <hex>] [--tile32 <hex>] "
           "[--presets <path.json>] [--project <path>] [--asm-root <dir>] "
           "[--pins <pins.json>] [--unused-only] [--top <N>] "
           "[--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return absl::OkStatus();
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class OverworldTileConnectCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-tile-connect"; }
  std::string GetOutputTitle() const override {
    return "Overworld Tile8 Connection Solver";
  }
  std::string GetDescription() const {
    return "Rank connecting Tile16 candidates on a map from a directional "
           "anchor tile or map cell neighbors using resolved Tile8 seams";
  }
  std::string GetUsage() const override {
    return "overworld-tile-connect --map <hex> "
           "[--tile <hex> --dir <n|e|s|w>] [--at <x,y>] [--top <N>] "
           "[--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"map"});
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE_CATALOG_COMMANDS_H_
