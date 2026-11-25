#ifndef YAZE_CORE_PALETTE_PRESET_LIBRARY_H_
#define YAZE_CORE_PALETTE_PRESET_LIBRARY_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::core {

inline constexpr std::array<const char*, 5> kDefaultPalettePresetZones = {
    "Prison", "Keep", "Basement", "Spire", "Overworld",
};

struct PalettePresetEntry {
  std::string id;
  std::string name;
  std::string zone;
  std::string group;
  std::string pal_file;
  std::string notes;
  std::vector<uint16_t> bgr555_colors;
};

// Reads a little-endian BGR555 .pal file (1..256 colors, 2 bytes per color).
absl::StatusOr<std::vector<uint16_t>> ReadBgr555PalFile(
    const std::filesystem::path& pal_path);

// Writes a little-endian BGR555 .pal file (1..256 colors, 2 bytes per color).
absl::Status WriteBgr555PalFile(const std::filesystem::path& pal_path,
                                const std::vector<uint16_t>& colors);

// Manages writable palette preset libraries stored as JSON + BGR555 .pal
// files under a project's Data/palettes/presets/ (or assets/palettes/presets/
// or code_folder/Data/graphics/palette_presets/) directory.
class PalettePresetLibrary {
 public:
  static std::filesystem::path DefaultDirectoryForProject(
      const std::filesystem::path& project_root);

  static std::filesystem::path DefaultDirectoryForCodeFolder(
      const std::filesystem::path& code_root);

  static std::vector<std::filesystem::path> CandidateDirectoriesForProject(
      const std::filesystem::path& project_root,
      const std::filesystem::path& code_root = {});

  static absl::StatusOr<PalettePresetLibrary> LoadFromDirectory(
      const std::filesystem::path& dir);

  static absl::StatusOr<PalettePresetLibrary> LoadFromDirectories(
      const std::vector<std::filesystem::path>& dirs);

  absl::Status SaveToDirectory(const std::filesystem::path& dir) const;

  // Inserts or replaces a preset by ID (auto-generating an ID and .pal path
  // if omitted) and persists the updated library + .pal file to `dir`.
  absl::Status SavePreset(const std::filesystem::path& dir,
                          PalettePresetEntry entry);

  // Removes the preset with `id` and updates `dir/presets.json`.
  absl::Status RemovePreset(const std::filesystem::path& dir,
                            std::string_view id);

  std::vector<const PalettePresetEntry*> Filter(std::string_view zone,
                                                std::string_view query) const;

  std::vector<std::string> Zones(bool include_defaults = true) const;

  const std::vector<PalettePresetEntry>& entries() const { return entries_; }
  std::vector<PalettePresetEntry>& mutable_entries() { return entries_; }

  const PalettePresetEntry* FindById(std::string_view id) const;

 private:
  std::vector<PalettePresetEntry> entries_;
};

}  // namespace yaze::core

#endif  // YAZE_CORE_PALETTE_PRESET_LIBRARY_H_
