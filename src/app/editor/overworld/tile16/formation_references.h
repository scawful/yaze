#ifndef YAZE_APP_EDITOR_OVERWORLD_TILE16_FORMATION_REFERENCES_H_
#define YAZE_APP_EDITOR_OVERWORLD_TILE16_FORMATION_REFERENCES_H_

#include <filesystem>
#include <unordered_set>

#include "absl/strings/str_cat.h"
#include "app/editor/overworld/scratch_workspace.h"
#include "app/editor/overworld/shape_presets.h"

namespace yaze::editor {

// Allocation must see both sides of an unsaved edit. Never reload a library
// into the editor just to inspect a newer version on disk.
struct FormationReferences {
  std::unordered_set<int> ids;

  void Add(const std::vector<int>& cells) {
    for (int id : cells) {
      if (id >= 0)
        ids.insert(id);
    }
  }

  void Add(const ScratchWorkspace& book) { Add(book.AllocationReferences()); }

  void Add(const ShapePresetLibrary& library) {
    for (auto scope : {ShapePresetScope::kProject, ShapePresetScope::kGlobal}) {
      for (const auto& preset : library.presets(scope))
        Add(preset.tiles);
    }
  }

  absl::Status ReadPresets(const std::filesystem::path& path, bool required) {
    std::error_code ec;
    const auto kind = std::filesystem::symlink_status(path, ec).type();
    if (!required && kind == std::filesystem::file_type::not_found)
      return absl::OkStatus();
    if (kind != std::filesystem::file_type::regular || ec) {
      return absl::FailedPreconditionError(
          absl::StrCat("Cannot verify presets at ", path.string()));
    }
    ShapePresetLibrary saved;
    const auto status = saved.LoadScope(ShapePresetScope::kProject, path);
    if (!status.ok())
      return status;
    if (!saved.loaded_from_file(ShapePresetScope::kProject))
      return absl::AbortedError("Preset file disappeared while reading");
    Add(saved);
    return absl::OkStatus();
  }

  absl::Status ReadScratch(const std::filesystem::path& path,
                           bool required = false) {
    std::error_code ec;
    const auto kind = std::filesystem::symlink_status(path, ec).type();
    if (!required && kind == std::filesystem::file_type::not_found)
      return absl::OkStatus();
    if (kind != std::filesystem::file_type::regular || ec)
      return absl::FailedPreconditionError(
          absl::StrCat("Cannot verify scratch book at ", path.string()));
    // Inspect the saved grids before name-based import can merge them.
    auto refs = ScratchWorkspace::ReadPatternBookReferences(
        path, /*allow_native_workspace=*/!required);
    if (!refs.ok())
      return refs.status();
    Add(*refs);
    return absl::OkStatus();
  }
};

}  // namespace yaze::editor
#endif
