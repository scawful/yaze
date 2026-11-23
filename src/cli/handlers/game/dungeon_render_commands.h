#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_RENDER_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_RENDER_COMMANDS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {
namespace handlers {

// Render a dungeon room to a PNG file without requiring the HTTP server.
//
// Usage:
//   dungeon-render --room=<id> --output=<path.png>
//           [--overlays=collision,track,sprites,sprite-labels,objects,grid,
//                       camera,tiletype,items,all]
//           [--scale=<float>] [--entrance=<hex_id>|--graphics-entrance=<hex_id>]
//           [--animated-sheet=<hex>] [--animated-frame=<0|1|2>]
//           [--project-context=<project.yaze>]
//           [--ignore-legacy-tile-patterns]
//           [--try-wall-kit=<asset id>]
//           [--compiled-build-receipt=<build.json>]
//           [--object-plan=<plan.json>] [--manifest=<manifest.json>]
// Example: dungeon-render --room=0x056 --entrance=0x79 --output=castle79.png
//
// --entrance requires the entrance to lead directly into the room.
// --graphics-entrance previews main graphics inherited from a different room.
// Example: dungeon-render --room=0x095 --graphics-entrance=0x29 --output=sky95.png
//
// --project-context loads project custom objects; expanded hacks need it.
//
// --compiled-build-receipt renders a compiled ROM with its authoring project:
// the receipt must bind the project ROM, code folder and build target, and the
// loaded ROM must be its output. Graphics pixels come from the compiled ROM;
// custom objects and labels come from the current project descriptor.
//
// Writes a PNG file to --output. Exits non-zero on failure.
// Designed for agentic workflows where a long-lived server is inconvenient.
class DungeonRenderCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-render"; }
  std::string GetUsage() const override {
    return "dungeon-render --room=<id> --output=<path.png> "
           "[--overlays=collision,track,sprites,sprite-labels,objects,grid,"
           "camera,tiletype,items,all] "
           "[--scale=<float>] "
           "[--entrance=<hex_id>|--graphics-entrance=<hex_id>] "
           "[--animated-sheet=<hex>] [--animated-frame=<0|1|2>] "
           "[--project-context=<project.yaze>] "
           "[--ignore-legacy-tile-patterns] "
           "[--try-wall-kit=<asset id>] "
           "[--compiled-build-receipt=<build.json>] "
           "[--object-plan=<plan.json>] [--manifest=<manifest.json>]";
  }

  bool AcceptsCompiledBuildReceipt() const override { return true; }

  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary =
        "Render a room using inferred, direct-entry or inherited-entry "
        "graphics";
    descriptor.entries = {
        {"object-plan",
         "Read-only native-object edits pinned to the original ROM and room; "
         "staged and rendered in RAM without saving a ROM",
         ""},
        {"manifest",
         "Optional existing dungeon stream allocation manifest for "
         "object-plan; "
         "otherwise uses the loaded project's manifest",
         ""},
        {"entrance", "Actual entrance directly into the requested room", ""},
        {"graphics-entrance",
         "Preview graphics inherited from an actual regular entrance; mutually "
         "exclusive with entrance",
         ""},
        {"animated-sheet",
         "Preview an alternate animated graphics sheet (hex byte) in VRAM "
         "tiles $1B0-$1BF without mutating the ROM",
         ""},
        {"animated-frame", "Animated tile frame index (0, 1, or 2; default 0)",
         ""},
        {"project-context",
         "Project file supplying custom objects such as Oracle rails; place "
         "after the subcommand",
         ""},
        {"ignore-legacy-tile-patterns",
         "Suppress project dungeon_tile_patterns during rendering so WallSel "
         "wall profiles/kits do not fall back to legacy house wall patterns",
         ""},
        {"try-wall-kit",
         "Preview a project wall kit (custom graphics asset id) on the room: "
         "its pages, palettes and words file replace the room's wall art in "
         "RAM only; needs --project-context",
         ""},
        {"compiled-build-receipt",
         "Oracle build receipt (oos168x.build.json) proving --rom is the "
         "compiled output of the --project-context project; read-only",
         ""}};
    return descriptor;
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
  std::string GetOutputTitle() const override { return "Dungeon Render"; }
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_RENDER_COMMANDS_H_
