#ifndef YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_RENDER_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_RENDER_COMMANDS_H_

#include <cstdint>
#include <filesystem>
#include <optional>
#include <set>
#include <string>

#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"
#include "nlohmann/json.hpp"
#include "zelda3/overworld/graphics_preview.h"

namespace yaze {
namespace core {
class GfxSheetSource;
}  // namespace core
namespace zelda3 {
struct GameData;
class OverworldMap;
}  // namespace zelda3
namespace cli {
namespace handlers {

// Builds the `native_source.graphics_source` provenance JSON for a bound
// graphics source, emitting only expanded `global_sheet` ($DF..$FE) rows
// outside the ROM's legacy pointer table (omitting legacy `sprite_sheet`
// overrides).
nlohmann::json BuildNativeSourceGraphicsProvenance(
    const std::string& spec_rel_path, const core::GfxSheetSource& source);

// The native-source exporter's graphics inputs: the ROM's sheet layout and,
// with a project, its selected graphics source after its identity checks.
absl::Status LoadNativeSourceGameData(Rom& rom,
                                      const project::YazeProject* project,
                                      zelda3::GameData& game_data);

// Refuses a page whose resolved static or animated sheets are in neither the
// ROM table nor the bound graphics source. `resolved` has loaded its area
// graphics for `state`.
absl::Status CheckNativeResolvedSheets(const zelda3::OverworldMap& resolved,
                                       const zelda3::GameData& game_data,
                                       int map_id, int state);

class OverworldInitPageTile16CommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-init-page-tile16"; }
  std::string GetUsage() const override {
    return "overworld-init-page-tile16 --rom=<private-native-rom> "
           "--storage-pc=<hex> --row-capacity=<int> "
           "--expected-rom-sha256=<sha256> --expected-storage-sha256=<sha256> "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--write] --format=json";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"storage-pc", "row-capacity",
                               "expected-rom-sha256",
                               "expected-storage-sha256"});
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
};

// Read-only compiler input from the saved native ROM. No project-side terrain
// document or graphics-preview file participates in this resolution.
class OverworldExportNativeSourceCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "overworld-export-native-source";
  }
  std::string GetUsage() const override {
    return "overworld-export-native-source --rom=<saved-native-rom> "
           "[--source-root=<dir>] [--include-inactive-backgrounds] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "--format=json";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser&) override {
    return absl::OkStatus();
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Native Overworld Source";
  }
};

// Raw runtime graphics an overworld render applies before drawing.
struct OverworldRenderGraphicsPreview {
  std::string mode;      // project, file, off, none
  std::string manifest;  // manifest path; empty for off and none
  zelda3::OverworldGraphicsPreview preview;
  zelda3::OverworldGraphicsDisplayOverrides display_overrides;
  nlohmann::json compiled_build;  // Present only for authenticated exports.
  std::optional<std::set<uint16_t>> resident_terrain_rows;
};

// Resolves --graphics-preview. Unset or "on" loads the project's
// [files] overworld_graphics_preview ("on" fails without one), "off" renders
// the ROM's graphics only, and any other value is a manifest path.
absl::StatusOr<OverworldRenderGraphicsPreview>
ResolveOverworldRenderGraphicsPreview(const project::YazeProject* project,
                                      const std::optional<std::string>& flag);

// Render and catalog must agree about what a compiled cartridge contains.
absl::Status ValidateOverworldBuildOptions(
    const resources::ArgumentParser& parser);
absl::Status CheckOverworldArtifact(
    absl::string_view flag, const std::filesystem::path& output,
    const resources::CommandInvocationContext& context,
    const project::YazeProject* project);
absl::StatusOr<OverworldRenderGraphicsPreview> ResolveOverworldExportGraphics(
    const Rom& rom, int page, const project::YazeProject* project,
    const resources::ArgumentParser& parser,
    const core::CompiledBuildIdentity* build);

// Parses comma-separated --overlays names for overworld-render. `grid`,
// `priority`, and `collision` are opt-in and excluded from `all`.
absl::StatusOr<uint32_t> ParseOverworldOverlays(const std::string& s);

// Render the overworld area containing a screen to a PNG file from current
// ROM data. A child screen of a large/wide/tall area resolves to its parent
// and the whole area is rendered.
//
// Usage:
//   overworld-render --screen=<hex> --out=<path.png>
//       [--overlays=sprites,entrances,exits,holes,items,grid,priority,collision,all]
//       [--phase=0|1|2] [--scale=<float>] [--area-overlay=on|off]
//       [--graphics-preview=on|off|<manifest.json>]
//
// `grid`, `priority` (SNES 0x2000 Tile16 quadrant priority tint), and
// `collision` (Tile8 OverworldTileTypes collision tint) are opt-in and
// excluded from `all` so existing `--overlays=all` renders stay unchanged.
//
// The area's subscreen overlay (sky, fog, lava, canopy, rain, ...) is
// composited by default the way the game layers it; --area-overlay=off
// renders the bare area.
//
// Editable exports bind the project's graphics source and layout, including
// source-only F6..FE sheets. --graphics-preview=off skips preview transfers.
// --compiled-build-receipt instead requires the verified Run cartridge,
// using its graphics with the project's layout and no external transfers.
class OverworldRenderCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-render"; }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  std::string GetDescription() const {
    return "Render an overworld area (with overlays) to PNG";
  }
  std::string GetUsage() const override {
    return "overworld-render --screen=<hex> --out=<path.png> "
           "[--project-context=<project.yaze> "
           "[--compiled-build-receipt=<build.json>]] "
           "[--source-root=<dir>] "
           "[--overlays=sprites,entrances,exits,holes,items,grid,priority,"
           "collision,all] "
           "[--phase=0|1|2] [--scale=<float>] [--area-overlay=on|off] "
           "[--graphics-preview=on|off|<manifest.json>]";
  }

  Descriptor Describe() const override;

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Overworld Render"; }
};

// Build-time validation of a project's managed terrain against native ROM data.
// Emits verified inputs for the Oracle compiler without rendering or writing.
class LyraVerifyProjectCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "lyra-verify-project"; }
  std::string GetUsage() const override {
    return "lyra-verify-project --project-context=<project.yaze> "
           "--rom=<source>";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser&) override {
    return absl::OkStatus();
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

 protected:
  virtual bool InspectAssets() const { return false; }
  virtual bool PlanNativeImport() const { return false; }

 private:
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Lyra Project Inputs"; }
};

// Read-only migration evidence; never rebinds a document or verifies stale data.
class LyraInspectProjectCommandHandler
    : public LyraVerifyProjectCommandHandler {
 public:
  std::string GetName() const override { return "lyra-inspect-project"; }
  std::string GetUsage() const override {
    return "lyra-inspect-project --project-context=<project.yaze> "
           "--rom=<source>";
  }

 protected:
  bool InspectAssets() const override { return true; }

 private:
  std::string GetOutputTitle() const override {
    return "Lyra Asset Inspection";
  }
};

// Read-only initial terrain/dictionary/geometry inputs, not ROM publication.
class OverworldPlanNativeImportCommandHandler
    : public LyraVerifyProjectCommandHandler {
 public:
  std::string GetName() const override {
    return "overworld-plan-native-import";
  }
  std::string GetUsage() const override {
    return "overworld-plan-native-import --project-context=<project.yaze> "
           "--rom=<source> --source-terrain-sha256=<hex> "
           "--gameplay-areas=<areas.json> --gameplay-areas-sha256=<hex> "
           "--high-table-pc=<hex> --low-table-pc=<hex> "
           "--stream-first-pc=<hex> --stream-end-pc=<hex>";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

 protected:
  bool PlanNativeImport() const override { return true; }

 private:
  std::string GetOutputTitle() const override {
    return "Native Overworld Import Plan";
  }
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_RENDER_COMMANDS_H_
