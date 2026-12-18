#ifndef YAZE_CLI_HANDLERS_GRAPHICS_GAME_PRIMITIVE_COMMANDS_H_
#define YAZE_CLI_HANDLERS_GRAPHICS_GAME_PRIMITIVE_COMMANDS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {

/**
 * @brief Agent-facing lookup that joins existing Tile16 / sheet / object /
 *        sprite / palette / overlay indexes into one JSON card.
 *
 * Does not invent a parallel catalog. Contract:
 * docs/public/reference/game-primitives-agents.md
 */
class GamePrimitiveCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "game-primitive"; }

  std::string GetUsage() const override {
    return "game-primitive --kind "
           "tile16|sheet|chr|object|sprite|palette|overlay --id <hex> "
           "[--chr 0-63] [--map <hex>] [--room <hex>] [--world lw|dw|special] "
           "[--include-tile16] [--include-room-objects] [--full-consumers] "
           "[--examples <examples.json>] [--format json|text]";
  }

  std::string GetDefaultFormat() const override { return "json"; }

  std::string GetOutputTitle() const override { return "Game Primitive Card"; }

  bool RequiresRom() const override { return true; }

  Descriptor Describe() const override {
    Descriptor desc;
    desc.display_name = "game-primitive";
    desc.summary =
        "Join Tile16 inventory, sheet consumers, object parser, and related "
        "indexes into one agent card with hard_stops and examples.";
    return desc;
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace cli
}  // namespace yaze

#endif  // YAZE_CLI_HANDLERS_GRAPHICS_GAME_PRIMITIVE_COMMANDS_H_
