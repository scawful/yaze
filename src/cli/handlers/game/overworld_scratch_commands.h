#ifndef YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_SCRATCH_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_SCRATCH_COMMANDS_H_

#include <string>

#include "absl/status/status.h"
#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {

class OverworldScratchListCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-scratch-list"; }
  std::string GetOutputTitle() const override {
    return "Overworld Scratch Sets";
  }
  std::string GetDescription() const {
    return "List overworld scratch sets, preview map bindings, and named "
           "formation patterns from a scratch_sets.json or ScratchPad.dat file";
  }
  std::string GetUsage() const override {
    return "overworld-scratch-list [--file=<path>] [--category=<cat>] "
           "[--format=json|text]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;

 protected:
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class OverworldScratchImportCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-scratch-import"; }
  std::string GetOutputTitle() const override {
    return "Overworld Scratch Import";
  }
  std::string GetDescription() const {
    return "Import or update overworld scratch sets from a pattern book JSON "
           "or extract a Tile16 formation directly from an overworld map rect";
  }
  std::string GetUsage() const override {
    return "overworld-scratch-import [--file=<path>] "
           "(--from-json=<book.json> | --from-map=<hex> --rect=x,y,w,h "
           "--set=<name> [--name=<pat>] [--role=<role>] [--category=<cat>]) "
           "[--merge]";
  }
  bool RequiresRom() const override { return false; }
  bool RequiresRomForArgs(
      const resources::ArgumentParser& parser) const override;
  Descriptor Describe() const override;

 protected:
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class OverworldScratchValidateCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-scratch-validate"; }
  std::string GetOutputTitle() const override {
    return "Overworld Scratch Validation";
  }
  std::string GetDescription() const {
    return "Validate Tile16 IDs, preview map bounds, gfx slot overrides, and "
           "pattern rects in an overworld scratch file against a ROM";
  }
  std::string GetUsage() const override {
    return "overworld-scratch-validate [--file=<path>] [--set=<name>] "
           "[--strict] [--format=json|text]";
  }
  bool RequiresRom() const override { return true; }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  Descriptor Describe() const override;

 protected:
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class OverworldScratchRenderCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-scratch-render"; }
  std::string GetOutputTitle() const override {
    return "Overworld Scratch Render";
  }
  std::string GetDescription() const {
    return "Render a palette- and GFX-accurate PNG of a scratch set or named "
           "pattern using its bound preview_map and optional slot/palette "
           "overrides";
  }
  std::string GetUsage() const override {
    return "overworld-scratch-render [--file=<path>] --set=<name> "
           "[--pattern=<pat>] [--map=<hex>] "
           "[--graphics-preview=on|off|<manifest>] [--scale=1..4] --out=<png>";
  }
  bool RequiresRom() const override { return true; }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  Descriptor Describe() const override;

 protected:
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_SCRATCH_COMMANDS_H_
