#include "app/editor/annotation/annotation_store_registry.h"

#include <filesystem>
#include <map>
#include <memory>
#include <string>

#include "core/project.h"

namespace yaze::editor {

namespace {

struct Entry {
  std::unique_ptr<core::CanvasAnnotationStore> store;
  absl::Status legacy_import = absl::OkStatus();
};

Entry* FindOrLoad(const project::YazeProject* project) {
  if (project == nullptr)
    return nullptr;
  const std::filesystem::path path =
      core::ResolveCanvasAnnotationPath(*project);
  if (path.empty())
    return nullptr;

  static std::map<std::string, Entry> entries;
  const std::string key = path.lexically_normal().generic_string();
  auto it = entries.find(key);
  if (it != entries.end())
    return &it->second;

  Entry entry;
  entry.store = std::make_unique<core::CanvasAnnotationStore>(path);
  // An unreadable or invalid file keeps its load error and is never
  // overwritten, so the legacy import waits until the file is usable.
  if (entry.store->Load().ok()) {
    const std::filesystem::path legacy =
        core::ResolveLegacyRoomAnnotationPath(*project);
    if (!legacy.empty())
      entry.legacy_import = entry.store->ImportLegacy(legacy).status();
  }
  return &entries.emplace(key, std::move(entry)).first->second;
}

}  // namespace

core::CanvasAnnotationStore* GetAnnotationStore(
    const project::YazeProject* project) {
  Entry* entry = FindOrLoad(project);
  return entry != nullptr ? entry->store.get() : nullptr;
}

absl::Status GetLegacyAnnotationImportStatus(
    const project::YazeProject* project) {
  Entry* entry = FindOrLoad(project);
  return entry != nullptr ? entry->legacy_import : absl::OkStatus();
}

}  // namespace yaze::editor
