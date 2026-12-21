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
//           [--overlays=collision,track,sprites,sprite-art,sprite-labels,objects,grid,
//                       camera,tiletype,items,water,annotations,all]
//           [--annotations=<annotations.json>]
//           [--scale=<float>] [--entrance=<hex_id>|--graphics-entrance=<hex_id>]
//           [--animated-sheet=<hex>] [--animated-frame=<0|1|2>]
//           [--project-context=<project.yaze>]
//           [--ignore-legacy-tile-patterns]
//           [--no-project-wall-kits]
//           [--try-wall-kit=<asset id>]
//           [--compiled-build-receipt=<build.json>]
//           [--baseline-of=<saved.sfc>]
//           [--object-plan=<plan.json>] [--manifest=<manifest.json>]
//           [--room-state=<name>] [--room-states=<manifest.json>]
//           [--state-root=<dir>]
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
// --baseline-of previews a read-only private draft clone of the saved project
// ROM by proving <saved.sfc> matches --project-context expected_hash and the
// draft differs from <saved.sfc> only in the requested room's sprite bytes (or
// its 2-byte pointer slot and relocated stream). Fails closed otherwise.
//
// --room-state renders one named state of the room from the room-state
// manifest (see dungeon-room-states): that state's object stream replaces the
// saved one in RAM, and --overlays=collision shows that state's collision,
// with the cells its collision list writes outlined. --overlays=water tints
// each cell by its water class and is not part of "all". No ROM is written. A
// state that cannot be decoded exits non-zero and names the room and state.
// Example: dungeon-render --room=0x25 --room-state=high
//          --overlays=collision,water --project-context=<project.yaze>
//          --output=room25-high.png
//
// Writes a PNG file to --output. Exits non-zero on failure.
// Designed for agentic workflows where a long-lived server is inconvenient.
class DungeonRenderCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-render"; }
  std::string GetUsage() const override {
    return "dungeon-render --room=<id> --output=<path.png> "
           "[--overlays=collision,track,sprites,sprite-art,sprite-labels,"
           "objects,grid,"
           "camera,tiletype,items,water,annotations,all] "
           "[--annotations=<annotations.json>] "
           "[--scale=<float>] "
           "[--entrance=<hex_id>|--graphics-entrance=<hex_id>] "
           "[--kit-source-root=<dir>] "
           "[--object-art] [--animated-sheet=<hex>] [--animated-frame=<0|1|2>] "
           "[--project-context=<project.yaze>] "
           "[--ignore-legacy-tile-patterns] "
           "[--no-project-wall-kits] "
           "[--try-wall-kit=<asset id>] "
           "[--compiled-build-receipt=<build.json>] [--authored-placements] "
           "[--baseline-of=<saved.sfc>] "
           "[--object-plan=<plan.json>] [--manifest=<manifest.json>] "
           "[--catalog-build-receipt=<build.json>] [--project-root=<dir>] "
           "[--room-state=<name>] [--room-states=<manifest.json>] "
           "[--state-root=<dir>] "
           "[--abyss-gbc|--abyss-style=<name>] [--abyss-dir=<dir>]";
  }

  bool AcceptsCompiledBuildReceipt() const override { return true; }
  bool AcceptsBaselineOf() const override { return true; }

  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary =
        "Render a room using inferred, direct-entry or inherited-entry "
        "graphics";
    descriptor.entries = {
        {"overlays",
         "Use sprite-art for static poses at saved positions and a report "
         "of skipped entries. Use sprites for markers. The all option "
         "excludes sprite-art and water.",
         ""},
        {"catalog-build-receipt",
         "Use the matched build's OOSO catalog for a base-ROM object plan; "
         "requires its --manifest. Use --project-root to resolve catalog "
         "slugs.",
         ""},
        {"object-plan",
         "Read-only native-object edits pinned to the original ROM and room; "
         "staged and rendered in RAM without saving a ROM",
         ""},
        {"manifest",
         "Optional existing dungeon stream allocation manifest for "
         "object-plan; "
         "otherwise uses the loaded project's manifest",
         ""},
        {"room-state",
         "Render one named state of the room (see dungeon-room-states); its "
         "object stream and collision are read into RAM, never written",
         ""},
        {"room-states",
         "Room-state manifest JSON for room-state; defaults to "
         "Dungeons/room_states.json in the project's code folder",
         ""},
        {"state-root",
         "Folder the manifest's state files are relative to; defaults to the "
         "project's code folder, else the manifest's folder",
         ""},
        {"object-art",
         "Include per-placement BG characters, indexed room slots and resolved "
         "palette rows",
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
        {"no-project-wall-kits",
         "Disable automatic project wall-kit profile fallback when rendering "
         "an uncompiled ROM with --project-context",
         ""},
        {"kit-inspect", "Include project profile, gallery and door bindings",
         ""},
        {"kit-candidate", "Preview kit:<name> or profile:<name> in memory", ""},
        {"kit-door",
         "In-memory door preview [index,position,face,original,candidate]", ""},
        {"try-wall-kit",
         "Preview a project wall kit (custom graphics asset id) on the room: "
         "its pages, palettes and words file replace the room's wall art in "
         "RAM only; needs --project-context",
         ""},
        {"abyss-gbc",
         "Draw the room as the Eon Abyss does: its styles.json GBC style's "
         "sheets and palette, in memory only; rooms without a style are "
         "unchanged",
         ""},
        {"abyss-style", "Like abyss-gbc, but force this GBC style", ""},
        {"abyss-dir",
         "Oracle Dungeons/Data/abyss_gbc directory; defaults to the "
         "--project-context code folder",
         ""},
        {"authored-placements",
         "Include Oracle's compiled extra object lists. Requires a matching "
         "Build receipt and symbols. Use --overlays=collision for stamps.",
         ""},
        {"compiled-build-receipt",
         "Oracle build receipt (oos168x.build.json) proving --rom is the "
         "compiled output of the --project-context project; read-only",
         ""},
        {"baseline-of",
         "Saved project ROM matching --project-context expected_hash; allows "
         "read-only preview of a draft clone that differs only in --room "
         "sprite bytes",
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
