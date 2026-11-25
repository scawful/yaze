#ifndef YAZE_CORE_SHEET_ASSOCIATIONS_H
#define YAZE_CORE_SHEET_ASSOCIATIONS_H

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze {

namespace project {
struct YazeProject;
}  // namespace project

namespace core {

struct SheetPaletteRef {
  std::string group;
  int index = 0;
  int row = 0;
  std::string label;
  std::string pal_file;
  int half_offset = 0;
};

struct AssociationLink {
  int id = -1;
  std::string hex;
  std::string name;
};

struct CustomGfxAssociations {
  std::vector<AssociationLink> maps;
  std::vector<AssociationLink> rooms;
  std::vector<AssociationLink> sprites;
  std::vector<AssociationLink> sheets;
  std::vector<std::string> planning_targets;

  bool empty() const {
    return maps.empty() && rooms.empty() && sprites.empty() && sheets.empty() &&
           planning_targets.empty();
  }
};

struct SheetAssociationEntry {
  uint16_t sheet_id = 0;
  std::string label;
  std::string kind;
  std::optional<SheetPaletteRef> default_palette;
  std::vector<AssociationLink> linked_maps;
  std::vector<AssociationLink> linked_rooms;
  std::vector<AssociationLink> linked_sprites;
  std::vector<std::string> planning_targets;
  std::string source_file;
};

// Parses a non-negative ID from decimal or hex ("0xE0", "$E0") text.
absl::StatusOr<int> ParseAssociationIdString(std::string_view text,
                                             int max_value);

// Formats an integer ID as uppercase hex ("0xE0" / "0x123").
std::string FormatAssociationHexId(int id);

// Parses an association link array serialized as JSON text. Each item may be
// an integer, a hex/decimal string, or an object with id/hex/name fields.
absl::StatusOr<std::vector<AssociationLink>> ParseAssociationLinksJsonText(
    std::string_view json_text, int max_value);

// Parses a string array of planning target IDs/names serialized as JSON text.
absl::StatusOr<std::vector<std::string>> ParsePlanningTargetsJsonText(
    std::string_view json_text);

// Parses an optional associations object (maps, rooms, sprites, sheets,
// planning_targets) serialized as JSON text.
absl::StatusOr<CustomGfxAssociations> ParseCustomGfxAssociationsJsonText(
    std::string_view json_text);

// Validates that rel_path is relative and remains contained inside code_root
// (when code_root is provided).
absl::Status ValidateAssociationRelativePath(
    std::string_view rel_path, const std::filesystem::path& code_root);

// Resolves rel_path relative to code_root (or returns empty if invalid/empty).
std::filesystem::path ResolveAssociationAssetPath(
    const std::filesystem::path& code_root, std::string_view rel_path);

class SheetAssociations {
 public:
  static constexpr const char* kDefaultRelativePath =
      "Data/graphics/sheet_associations.json";

  // Checks project.graphics_sheets.sheet_associations_file first (resolved
  // relative to the project), otherwise returns
  // <code_folder>/Data/graphics/sheet_associations.json if it exists on disk.
  // Returns an empty path when no file is configured or auto-discovered.
  static absl::StatusOr<std::filesystem::path> ResolvePathForProject(
      const project::YazeProject& project);

  static absl::StatusOr<SheetAssociations> Parse(
      std::string_view json_text, const std::filesystem::path& code_root = {});

  static absl::StatusOr<SheetAssociations> Load(
      const project::YazeProject& project);

  const SheetAssociationEntry* Find(uint16_t sheet_id) const;
  const std::vector<SheetAssociationEntry>& entries() const { return entries_; }
  const std::filesystem::path& code_root() const { return code_root_; }

  std::filesystem::path ResolveAssetPath(std::string_view rel_path) const {
    return ResolveAssociationAssetPath(code_root_, rel_path);
  }

  bool empty() const { return entries_.empty(); }

 private:
  std::filesystem::path code_root_;
  std::vector<SheetAssociationEntry> entries_;
  std::unordered_map<uint16_t, size_t> index_by_sheet_;
};

}  // namespace core
}  // namespace yaze

#endif  // YAZE_CORE_SHEET_ASSOCIATIONS_H
