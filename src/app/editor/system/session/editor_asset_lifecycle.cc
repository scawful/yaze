#include "app/editor/session_types.h"

#include "app/editor/system/workspace/editor_registry.h"

namespace yaze::editor {

absl::StatusOr<bool> RomSession::EnsureEditorAssetsLoaded(
    EditorType type, const std::function<absl::Status()>& ensure_game_data) {
  if (type == EditorType::kUnknown) {
    return false;
  }
  const bool rom_loaded = rom.is_loaded();
  if (!rom_loaded && !EditorRegistry::UpdateAllowedWithoutLoadedRom(type)) {
    return false;
  }

  const size_t index = EditorTypeIndex(type);
  if (index >= editor_initialized.size()) {
    return absl::InvalidArgumentError("Invalid editor type");
  }
  if (!rom_loaded && EditorRegistry::InitializationRequiresGameData(type)) {
    return false;
  }

  // Message initialization consumes shared data. Other editors register their
  // UI first and only need shared data before Load(). Keep that order intact.
  if (EditorRegistry::InitializationRequiresGameData(type)) {
    const auto status = ensure_game_data();
    if (!status.ok()) {
      return status;
    }
  }

  bool advanced = false;
  if (!editor_initialized[index]) {
    if (auto* editor = editors.GetEditor(type)) {
      editor->Initialize();
    }
    editor_initialized[index] = true;
    advanced = true;
  }
  if (!rom_loaded) {
    return advanced;
  }

  if (EditorRegistry::RequiresGameData(type)) {
    const auto status = ensure_game_data();
    if (!status.ok()) {
      return status;
    }
  }
  if (!editor_assets_loaded[index]) {
    if (auto* editor = editors.GetEditor(type)) {
      const auto status = editor->Load();
      if (!status.ok()) {
        return status;
      }
    }
    editor_assets_loaded[index] = true;
    advanced = true;
  }
  return advanced;
}

}  // namespace yaze::editor
