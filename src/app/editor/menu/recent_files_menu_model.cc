#include "app/editor/menu/recent_files_menu_model.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace yaze {
namespace editor {

namespace {

bool IsBlank(const std::string& path) {
  return std::all_of(path.begin(), path.end(),
                     [](unsigned char c) { return std::isspace(c) != 0; });
}

std::string StripTrailingSeparators(std::string path) {
  while (path.size() > 1 && (path.back() == '/' || path.back() == '\\')) {
    if (path.size() == 3 && std::isalpha(static_cast<unsigned char>(path[0])) &&
        path[1] == ':') {
      break;
    }
    path.pop_back();
  }
  return path;
}

std::string NormalizedKeyOf(const std::string& path) {
  const std::string stripped = StripTrailingSeparators(path);
  std::string normalized =
      std::filesystem::path(stripped).lexically_normal().generic_string();
  return StripTrailingSeparators(std::move(normalized));
}

bool DefaultExists(const std::string& path) {
  std::error_code ec;
  return std::filesystem::exists(std::filesystem::path(path), ec) && !ec;
}

std::string FileNameOf(const std::string& normalized_path,
                       const std::string& original_path) {
  const std::string name =
      std::filesystem::path(normalized_path).filename().string();
  return name.empty() ? original_path : name;
}

std::string ParentNameOf(const std::string& normalized_path) {
  return std::filesystem::path(normalized_path)
      .parent_path()
      .filename()
      .string();
}

}  // namespace

std::vector<RecentFileMenuEntry> BuildRecentFileMenuEntries(
    const std::vector<std::string>& recent_paths, size_t max_entries,
    const RecentFileExistsFn& exists) {
  std::vector<RecentFileMenuEntry> entries;
  std::vector<std::string> normalized_paths;
  std::set<std::string> seen_keys;
  for (const std::string& path : recent_paths) {
    if (entries.size() >= max_entries) {
      break;
    }
    if (path.empty() || IsBlank(path)) {
      continue;
    }
    std::string key = NormalizedKeyOf(path);
    if (!seen_keys.insert(key).second) {
      continue;
    }
    RecentFileMenuEntry entry;
    entry.path = path;
    entry.label = FileNameOf(key, path);
    entry.exists = exists ? exists(path) : DefaultExists(path);
    entries.push_back(std::move(entry));
    normalized_paths.push_back(std::move(key));
  }

  // Disambiguate duplicate file names with the parent directory name.
  std::map<std::string, int> name_counts;
  for (const auto& entry : entries) {
    ++name_counts[entry.label];
  }
  for (size_t i = 0; i < entries.size(); ++i) {
    if (name_counts[entries[i].label] > 1) {
      const std::string parent = ParentNameOf(normalized_paths[i]);
      if (!parent.empty()) {
        entries[i].label = entries[i].label + " (" + parent + ")";
      }
    }
  }

  // Any label that still collides falls back to the full (unique) path.
  std::map<std::string, int> label_counts;
  for (const auto& entry : entries) {
    ++label_counts[entry.label];
  }
  for (auto& entry : entries) {
    if (label_counts[entry.label] > 1) {
      entry.label = entry.path;
    }
  }
  return entries;
}

}  // namespace editor
}  // namespace yaze
