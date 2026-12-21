#ifndef YAZE_APP_EDITOR_DUNGEON_ORACLE_WATER_MARKERS_H_
#define YAZE_APP_EDITOR_DUNGEON_ORACLE_WATER_MARKERS_H_

#include "core/project.h"

namespace yaze::editor {

// Oracle's compiler derives the legacy gate table from collision markers.
// The paired dam ($25) has a separate runtime and ignores its legacy row.
inline bool UsesOracleWaterMarkers(const project::YazeProject* project) {
  return project && project->hack_manifest.loaded() &&
         project->hack_manifest.hack_name() == "Oracle of Secrets" &&
         project->hack_manifest.IsFeatureEnabled("!ENABLE_D4_LIVING_WATER_ROOMS");
}

}  // namespace yaze::editor
#endif
