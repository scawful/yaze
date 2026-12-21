#ifndef YAZE_APP_EDITOR_GRAPHICS_PAINTER_CATALOGS_H_
#define YAZE_APP_EDITOR_GRAPHICS_PAINTER_CATALOGS_H_

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

namespace yaze::editor {
struct PainterCatalog {
  std::filesystem::path path;
  std::string title;
};

inline std::vector<PainterCatalog> PainterCatalogsInDirectory(
    const std::filesystem::path& root) {
  std::vector<PainterCatalog> shelves;
  std::error_code walk;
  if (root.empty() || std::filesystem::is_symlink(root, walk) || walk)
    return shelves;
  for (std::filesystem::directory_iterator it(root, walk), end;
       !walk && it != end; it.increment(walk)) {
    const auto path = it->path();
    const auto name = path.filename().string();
    if (name.starts_with('.') || !name.ends_with(".catalog.json"))
      continue;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) ||
        std::filesystem::is_symlink(path, ec) || ec ||
        std::filesystem::file_size(path, ec) > 4 * 1024 * 1024 || ec)
      continue;
    std::ifstream input(path);
    if (!input)
      continue;
    auto doc = nlohmann::json::parse(input, nullptr, false);
    if (!doc.is_object() || !doc.contains("schema_version") ||
        !doc["schema_version"].is_number_integer() ||
        doc["schema_version"] != 1 || !doc.contains("title") ||
        !doc["title"].is_string() || !doc.contains("references") ||
        !doc["references"].is_array() || doc["references"].empty() ||
        doc["references"].size() > 4096)
      continue;
    auto title = doc["title"].get<std::string>();
    if (title.find_first_not_of(" \t\r\n") != std::string::npos &&
        title.find('\0') == std::string::npos)
      shelves.push_back({path, title});
  }
  std::sort(shelves.begin(), shelves.end(),
            [](const auto& a, const auto& b) { return a.path < b.path; });
  return shelves;
}

inline std::vector<PainterCatalog> DiscoverPainterCatalogs(
    const std::filesystem::path& home) {
  if (home.empty())
    return {};
  return PainterCatalogsInDirectory(
      home / "Zelda/ReferenceLibrary/working/Painter-1220");
}

inline const std::vector<PainterCatalog>& LocalPainterCatalogs() {
  static const auto shelves = [] {
    const char* home = std::getenv("HOME");
    return DiscoverPainterCatalogs(home ? home : "");
  }();
  return shelves;
}
}  // namespace yaze::editor
#endif  // YAZE_APP_EDITOR_GRAPHICS_PAINTER_CATALOGS_H_
