#ifndef YAZE_CLI_HANDLERS_GRAPHICS_GFX_SHEET_WINDOW_COMMANDS_H_
#define YAZE_CLI_HANDLERS_GRAPHICS_GFX_SHEET_WINDOW_COMMANDS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {

/**
 * @brief Upgrade the $0F:FED0 per-world sheet window from version 1 (four
 * worlds) to version 2 (adds the independent "minish" world and the
 * world-select block). Every map and room keeps the world it reads today.
 */
class GfxSheetWindowUpgradeCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-sheet-window-upgrade"; }
  std::string GetUsage() const override {
    return "gfx-sheet-window-upgrade (--dry-run | --write --out <rom file>)";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Graphics Sheet Window Upgrade";
  }
  bool RequiresRom() const override { return true; }
  Descriptor Describe() const override {
    Descriptor desc;
    desc.display_name = "gfx-sheet-window-upgrade";
    desc.summary =
        "Upgrade the per-world $DF-$FE sheet window to version 2: a fifth "
        "(minish) window world plus a table choosing each map's and room's "
        "world. Writes a new ROM file; reads stay identical until assigned.";
    return desc;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Choose which window world an overworld map or dungeon room reads
 * (version 2 window). `--world dungeon` on a room removes its override.
 */
class GfxSheetWindowSetWorldCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-sheet-window-set-world"; }
  std::string GetUsage() const override {
    return "gfx-sheet-window-set-world (--map <0x00-0xBF> | --room <id>) "
           "--world <lw|dw|special|dungeon|minish|0-4> "
           "(--dry-run | --write --out <rom file>)";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Graphics Sheet Window World";
  }
  bool RequiresRom() const override { return true; }
  Descriptor Describe() const override {
    Descriptor desc;
    desc.display_name = "gfx-sheet-window-set-world";
    desc.summary =
        "Choose which per-world sheet window (lw, dw, special, dungeon, "
        "minish) an overworld map or dungeon room reads. Needs a version 2 "
        "window; writes a new ROM file.";
    return desc;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace cli
}  // namespace yaze

#endif  // YAZE_CLI_HANDLERS_GRAPHICS_GFX_SHEET_WINDOW_COMMANDS_H_
