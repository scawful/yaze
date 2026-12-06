#ifndef YAZE_CLI_HANDLERS_GAME_DUNGEON_TILE8_CATALOG_H_
#define YAZE_CLI_HANDLERS_GAME_DUNGEON_TILE8_CATALOG_H_

#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {

class DungeonTile8CatalogCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-tile8-catalog"; }
  std::string GetUsage() const override {
    return "dungeon-tile8-catalog [--sheet=<hex>] [--tile=<00..3F>|"
           "--tiles=<hex,...>] [--room=<hex> [--character=<000..1FF>]] "
           "[--rooms=<hex ranges>] [--world=<0..3>] [--budget=<class>] "
           "[--strict] [--format=json|text]";
  }
  Descriptor Describe() const override;
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Dungeon Tile8 Catalog";
  }
};

}  // namespace yaze::cli::handlers

#endif
