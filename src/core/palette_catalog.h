#ifndef YAZE_CORE_PALETTE_CATALOG_H_
#define YAZE_CORE_PALETTE_CATALOG_H_

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::core {

// Context is required: an OBJ row is not a universal palette for an actor.
struct PaletteCatalogUsage {
  std::string name;
  std::string context;
  std::string use;
  int obj_row = 0;
  // Spriteset byte values, NOT Yaze gfx indices (gfx = sprite sheet + $73).
  std::vector<int> sprite_sheets;
  // Optional direct Yaze graphics sheet indices referenced by this usage.
  std::vector<int> sheets;
  std::string source;
};

struct PaletteCatalogEntry {
  std::string key;
  std::string name;
  std::string group;
  int index = 0;
  std::string world;
  std::string use;
  std::string description;
  std::string provenance;
  std::string ownership;  // "rom" or "asm"; metadata, not a write permission.
  std::vector<PaletteCatalogUsage> usages;
  // Optional user/project labels keyed by 0-based subpalette/row index.
  std::map<int, std::string> subpalette_labels;
};

// Project palette metadata and user-editable palette/subpalette labels.
// No ROM, palette-manager or singleton dependency.
class PaletteCatalog {
 public:
  static absl::StatusOr<PaletteCatalog> Parse(std::string_view text);
  // Catalogs must resolve within the descriptor's directory, including symlinks.
  static absl::StatusOr<PaletteCatalog> LoadForProject(
      const std::string& project_file, const std::string& catalog_file);
  // Resolve without parsing, using the same containment rules as the loader.
  static absl::StatusOr<std::filesystem::path> ResolvePathForProject(
      const std::string& project_file, const std::string& catalog_file);
  // Resolve a writable project-contained catalog path (allows missing file).
  static absl::StatusOr<std::filesystem::path> ResolveWritablePathForProject(
      const std::string& project_file, const std::string& catalog_file);

  const std::string& game_id() const { return game_id_; }
  void set_game_id(std::string game_id) { game_id_ = std::move(game_id); }

  const std::vector<PaletteCatalogEntry>& entries() const { return entries_; }
  std::vector<const PaletteCatalogEntry*> Filter(
      std::string_view query, std::string_view world = {},
      std::string_view use = {}) const;

  // --- Const-safe lookup helpers ---
  const PaletteCatalogEntry* FindEntry(std::string_view group, int index) const;
  bool HasCustomPaletteLabel(std::string_view group, int index) const;
  bool HasCustomSubpaletteLabel(std::string_view group, int index,
                                int row) const;

  // Returns custom label from catalog if present, otherwise sensible
  // ALTTP / Oracle of Secrets default name.
  std::string GetPaletteLabel(std::string_view group, int index) const;
  std::string GetSubpaletteLabel(std::string_view group, int index,
                                 int row) const;

  // Formatted display strings combining hex index / 1-based row with label.
  std::string FormatPaletteDisplayLabel(std::string_view group,
                                        int index) const;
  std::string FormatSubpaletteDisplayLabel(std::string_view group, int index,
                                           int row) const;

  // Null-safe static helpers (safe when catalog == nullptr).
  static std::string ResolvePaletteLabel(const PaletteCatalog* catalog,
                                         std::string_view group, int index);
  static std::string ResolveSubpaletteLabel(const PaletteCatalog* catalog,
                                            std::string_view group, int index,
                                            int row);
  static std::string FormatPaletteLabel(const PaletteCatalog* catalog,
                                        std::string_view group, int index);
  static std::string FormatSubpaletteLabel(const PaletteCatalog* catalog,
                                           std::string_view group, int index,
                                           int row);

  // Built-in ALTTP / Oracle of Secrets defaults (no ROM or catalog required).
  static std::string DefaultPaletteName(std::string_view group, int index);
  static std::string DefaultSubpaletteName(std::string_view group, int index,
                                           int row);
  static int DefaultSubpaletteCount(std::string_view group);
  static std::string DefaultGroupDisplayName(std::string_view group);

  // --- Editable label mutations & persistence ---
  // Empty/whitespace-only label resets to the built-in default.
  absl::Status SetPaletteLabel(std::string_view group, int index,
                               std::string_view label);
  absl::Status ClearPaletteLabel(std::string_view group, int index);

  // Empty/whitespace-only label clears the row override so it uses default.
  absl::Status SetSubpaletteLabel(std::string_view group, int index, int row,
                                  std::string_view label);
  absl::Status ClearSubpaletteLabel(std::string_view group, int index, int row);

  std::string Serialize() const;
  absl::Status SaveToFile(const std::filesystem::path& path) const;
  absl::Status SaveForProject(const std::string& project_file,
                              const std::string& catalog_file) const;

 private:
  std::vector<PaletteCatalogEntry> entries_;
  std::string game_id_ = "yaze";
};

}  // namespace yaze::core
#endif  // YAZE_CORE_PALETTE_CATALOG_H_
