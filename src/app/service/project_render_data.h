#ifndef YAZE_APP_SERVICE_PROJECT_RENDER_DATA_H_
#define YAZE_APP_SERVICE_PROJECT_RENDER_DATA_H_

#include "core/compiled_build_receipt.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "util/macro.h"
#include "zelda3/game_data.h"

namespace yaze::app::service {

inline absl::Status LoadProjectRenderGameData(
    Rom& rom, const project::YazeProject* project, zelda3::GameData& game_data,
    const core::CompiledBuildIdentity* compiled = nullptr) {
  if (compiled && !project) {
    return absl::FailedPreconditionError(
        "A compiled render requires its authoring project");
  }
  zelda3::LoadOptions options;
  options.expand_rom = false;
  if (project) {
    ASSIGN_OR_RETURN(
        options.overworld_palette_layout,
        gfx::palette_group_internal::OverworldPaletteLayout::FromOverrides(
            project->rom_address_overrides, rom.size()));
  }
  // The descriptor supplies the extended palette layout in both modes.
  // A verified build supplies its own sheet pixels, even if the authoring
  // project normally overlays editable graphics on the base ROM.
  if (project &&
      (compiled ||
       project->hack_manifest.graphics_sheet_layout().pointer_layout ||
       core::GfxSheetSource::Selected(*project))) {
    ASSIGN_OR_RETURN(auto sheet_layout,
                     compiled
                         ? core::ResolveGfxSheetLayout(rom, *project, *compiled)
                         : core::ResolveGfxSheetLayout(rom, *project));
    if (sheet_layout.explicit_layout)
      options.gfx_sheet_layout = std::move(sheet_layout);
    if (!compiled && core::GfxSheetSource::Selected(*project)) {
      ASSIGN_OR_RETURN(options.gfx_sheet_source,
                       core::GfxSheetSource::Load(*project));
    }
  }
  return zelda3::LoadGameData(rom, game_data, options);
}

}  // namespace yaze::app::service

#endif  // YAZE_APP_SERVICE_PROJECT_RENDER_DATA_H_
