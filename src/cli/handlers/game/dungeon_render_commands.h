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
//                       camera,tiletype,items,annotations,all]
//           [--annotations=<annotations.json>]
//           [--scale=<float>] [--entrance=<hex_id>|--graphics-entrance=<hex_id>]
//           [--project-context=<project.yaze>]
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
// --overlays=annotations draws the notes drawn on this room in yaze (every
// annotation that is not closed). The file is --annotations=<file>, or
// annotations.json beside the --project-context project.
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
           "camera,tiletype,items,annotations,all] "
           "[--annotations=<annotations.json>] "
           "[--scale=<float>] "
           "[--entrance=<hex_id>|--graphics-entrance=<hex_id>] "
           "[--project-context=<project.yaze>] "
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
        {"annotations",
         "annotations.json read by --overlays=annotations; default is the "
         "file beside the --project-context project",
         ""},
        {"graphics-entrance",
         "Preview graphics inherited from an actual regular entrance; mutually "
         "exclusive with entrance",
         ""},
        {"project-context",
         "Project file supplying custom objects such as Oracle rails; place "
         "after the subcommand",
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
