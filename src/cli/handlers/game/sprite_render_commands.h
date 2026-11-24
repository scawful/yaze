#ifndef YAZE_SRC_CLI_HANDLERS_GAME_SPRITE_RENDER_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_SPRITE_RENDER_COMMANDS_H_

#include <string>

#include "absl/status/status.h"
#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {
namespace handlers {

/**
 * @brief Exports real sprite graphics (the editor's sprite previews) as PNGs.
 *
 * Single mode renders one sprite id in one room or overworld area context:
 *   sprite-render --id=<hex> --room=<hex> --out=<png>
 *   sprite-render --id=<hex> --area=<hex> [--phase=0|1|2] --out=<png>
 *
 * Batch mode renders every sprite placed in dungeon rooms and overworld
 * areas, one PNG per distinct image, plus `manifest.json`:
 *   sprite-render --all-used --out-dir=<dir> [--rooms=<lo>-<hi>]
 *                 [--skip-rooms] [--skip-areas]
 *
 * The spriteset and sprite palette come from the room or area (and phase).
 * Each PNG is an 8-bit indexed image whose palette is the context's full
 * CGRAM (index 0 transparent), cropped to its opaque pixels; `offset_x` and
 * `offset_y` give the PNG's top-left relative to the sprite's pixel
 * position. Sprites without art (no preview routine, overlords, blank
 * sheets, missing Oracle OBJ pages) are listed with a status and reason,
 * never skipped. With --project-context, Oracle OAM-layout previews and OBJ
 * pages are used exactly as the dungeon editor uses them. Read-only.
 */
class SpriteRenderCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "sprite-render"; }
  std::string GetDescription() const {
    return "Export sprite preview graphics as PNGs (single or all used)";
  }
  std::string GetUsage() const override {
    return "sprite-render --id=<hex> (--room=<hex> | --area=<hex> "
           "[--phase=0|1|2]) [--subtype=<hex>] --out=<path.png> | "
           "sprite-render --all-used --out-dir=<dir> [--rooms=<lo>-<hi>] "
           "[--skip-rooms] [--skip-areas]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Sprite Render"; }
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_SPRITE_RENDER_COMMANDS_H_
