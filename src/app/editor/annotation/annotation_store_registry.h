#ifndef YAZE_APP_EDITOR_ANNOTATION_ANNOTATION_STORE_REGISTRY_H_
#define YAZE_APP_EDITOR_ANNOTATION_ANNOTATION_STORE_REGISTRY_H_

#include "absl/status/status.h"
#include "core/canvas_annotation.h"

namespace yaze::project {
struct YazeProject;
}  // namespace yaze::project

namespace yaze::editor {

// The annotation store for a project, shared by every canvas and the list
// panel so they show the same marks and one undo history. Returns nullptr
// when there is no project file to keep annotations next to.
//
// The first request for a project loads `annotations.json` and imports the
// older room-level notes from the code folder once, as shapeless room notes.
core::CanvasAnnotationStore* GetAnnotationStore(
    const project::YazeProject* project);

// Why the older room notes could not be imported, or OK. Shown by the list
// panel so a failed import is not silent.
absl::Status GetLegacyAnnotationImportStatus(
    const project::YazeProject* project);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ANNOTATION_ANNOTATION_STORE_REGISTRY_H_
