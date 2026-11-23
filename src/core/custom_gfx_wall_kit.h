#ifndef YAZE_CORE_CUSTOM_GFX_WALL_KIT_H_
#define YAZE_CORE_CUSTOM_GFX_WALL_KIT_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "core/custom_gfx_manifest.h"
#include "zelda3/dungeon/dungeon_wall_kit_gallery.h"

namespace yaze::core {

// A .pal file found next to a kit's graphics.
struct WallKitPaletteFile {
  std::filesystem::path path;
  std::string name;  // file name
  std::optional<int> row;
  std::array<uint16_t, 16> words{};
};

// Everything the dungeon editor needs to show and try on one kit asset from
// a custom graphics manifest. Reads only; never writes project files.
struct WallKitPreviewSource {
  std::string asset_id;
  int bpp = 4;
  std::vector<zelda3::WallKitPageSheet> pages;  // one per manifest page
  std::vector<std::string> page_labels;
  std::vector<WallKitPaletteFile> palette_files;  // sorted by name
  // Kit words file: "<dir>/<asset id>.words.json", else the only
  // "*.words.json" in the kit folder, else the registered profile words.
  std::optional<std::filesystem::path> words_file;
  std::vector<std::string> warnings;
};

// Reads the kit's graphics pages (decoded), their palette files and any
// local or registered words file. Missing palettes or pages become warnings;
// an unreadable graphics file is an error.
absl::StatusOr<WallKitPreviewSource> LoadWallKitPreviewSource(
    const CustomGfxManifest& manifest, const CustomGfxAsset& asset);

}  // namespace yaze::core

#endif  // YAZE_CORE_CUSTOM_GFX_WALL_KIT_H_
